#include "data/functionmanager.h"
#include "data/perfmonitor.h"

#include <QElapsedTimer>

#include <QJSEngine>
#include <QJSValue>
#include <QJsonObject>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>

#include "data/channelstore.h"
#include "data/scriptwatchdog.h"

struct FunctionManager::Runtime
{
    FunctionDefinition definition;
    QList<int> outputIndices;  // 每个输出在 ChannelStore 里的编号，跟 definition.outputs 一一对应；-1 = 没有通道
    std::unique_ptr<QJSEngine> engine;
    FunctionContext *context = nullptr;  // 由 QJSEngine 接管(JavaScriptOwnership)，不能再删一次
    QJSValue contextObject;
    QJSValue function;  // 包了一层 try/catch 的 tick，见 compile
    QString error;      // 非空：出过错，暂停执行，避免每帧都报一遍
    int sampleRate = 1000;  // 没有设备数据时的生成采样率：tick.sampleRate，没写就用定义里的
    bool legacySlotless = false;  // 老布局没存位置、恢复时没有设备通道：收到设备数据时挪到后面
    bool needsOutputs = false;    // 输出已经拿掉，等这一批设备通道建好后再追加
    qint64 busyNs = 0;  // 攒着的脚本耗时，一批帧算完交给 PerfMonitor(每次调用都交太碎)
};

namespace {
constexpr int kIdleIntervalMs = 20;
// 每次补帧(每 20 ms 一次)最多花这么久，脚本再慢也至少留一半时间给界面
std::atomic<int> g_idleBudgetMs{FunctionManager::kDefaultIdleBudgetMs};
constexpr double kActualIdleSeconds = 0.15;  // 设备停了这么久才开始补帧
constexpr int kMinIdleRate = 1;
constexpr int kMaxIdleRate = 10000;
const QString kStoreIndex = QStringLiteral("storeIndex");
const QString kActualChannelCount = QStringLiteral("actualChannelCount");
} // namespace

QJSValue FunctionContext::var(const QString &name) const
{
    const std::optional<QString> text = m_variableReader && *m_variableReader ? (*m_variableReader)(name) : std::nullopt;
    if (!text)
        return QJSValue(QJSValue::UndefinedValue);
    bool ok = false;
    const double number = text->trimmed().toDouble(&ok);
    if (ok && !text->trimmed().isEmpty())
        return QJSValue(number);
    return QJSValue(*text);
}

FunctionManager::FunctionManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_watchdog(std::make_unique<ScriptWatchdog>())
{
    m_clock.start();
    // 定时器只负责唤醒；按经过的时间补齐样本，10 kHz 也不需要每 0.1 ms 唤醒一次
    m_idleTimer.setTimerType(Qt::PreciseTimer);
    m_idleTimer.setInterval(kIdleIntervalMs);
    connect(&m_idleTimer, &QTimer::timeout, this, &FunctionManager::onIdle);
    m_idleTimer.start();

    // 数据中心删了一个(虚拟)通道：它后面的通道编号都往前挪了一位，这边记着的输出编号跟着减一
    connect(store, &ChannelStore::virtualChannelRemoved, this, [this](int index) {
        for (const auto &runtime : m_functions) {
            for (int &output : runtime->outputIndices) {
                if (output > index)
                    --output;
                else if (output == index)
                    output = -1;  // 自己的输出被删了(不是从这里删的)：不再往那里写
            }
        }
    });
    // 在中间插了一个通道(恢复布局时放回原位)：后面的编号往后挪
    connect(store, &ChannelStore::virtualChannelInserted, this, [this](int index) {
        for (const auto &runtime : m_functions) {
            for (int &output : runtime->outputIndices) {
                if (output >= index)
                    ++output;
            }
        }
    });
    // 很老的布局没保存输出位置：按旧版「设备通道在前」的规则，第一次收到设备数据时把输出挪到后面，
    // 原来保存的图表绑定才对得上
    connect(store, &ChannelStore::actualInputStarting, this, [this] {
        if (!m_legacyPending)
            return;
        m_legacyPending = false;
        // 挪位置跟整套换定义一样：控件记着的是挪完以后的编号，中间的删 / 加不用跟着挪
        emit definitionsReplacing();
        m_relocating = true;
        for (const auto &runtime : m_functions) {
            if (!runtime->legacySlotless)
                continue;
            runtime->legacySlotless = false;
            removeOutputs(*runtime);
            runtime->needsOutputs = true;
        }
    });
}

FunctionManager::~FunctionManager() = default;

// 编译脚本：建一个独立的 JS 引擎，执行代码，找到 tick，再包一层 try/catch。
// 全程在看门狗下面：代码最外层就写了死循环也能打断
bool FunctionManager::compile(const FunctionDefinition &definition, Runtime &runtime, QString *error)
{
    runtime.definition = definition;
    if (definition.outputs.isEmpty()) {
        if (error)
            *error = tr("function 至少要有一个输出");
        return false;
    }
    runtime.engine = std::make_unique<QJSEngine>();
    runtime.context = new FunctionContext();
    runtime.context->setVariableReader(&m_variableReader);
    QJSEngine::setObjectOwnership(runtime.context, QJSEngine::JavaScriptOwnership);
    runtime.context->setState(runtime.engine->newObject());  // ctx.state：跨帧保存的东西
    runtime.contextObject = runtime.engine->newQObject(runtime.context);
    runtime.engine->globalObject().setProperty(QStringLiteral("ctx"), runtime.contextObject);

    QString message;
    m_watchdog->execute(runtime.engine.get(), [&] {
        QStringList stack;
        const QJSValue result = runtime.engine->evaluate(definition.code, QStringLiteral("function.js"), 1, &stack);
        if (result.isError() || runtime.engine->hasError() || !stack.isEmpty()) {
            // 语法错误时 evaluate 返回的就是错误对象，toString 是 "SyntaxError: …"，带行号
            message = scriptErrorText(runtime.engine->hasError() ? runtime.engine->catchError() : result);
            return;
        }
        const QJSValue tick = runtime.engine->globalObject().property(QStringLiteral("tick"));
        if (!tick.isCallable()) {
            message = tr("代码里必须定义 function tick(ctx)");
            return;
        }
        // getter 也可能执行用户脚本，所以也放在看门狗下面
        const QJSValue rate = tick.property(QStringLiteral("sampleRate"));
        runtime.sampleRate = rate.isNumber() ? qBound(kMinIdleRate, rate.toInt(), kMaxIdleRate)
                                             : qBound(kMinIdleRate, definition.sampleRate, kMaxIdleRate);
        if (runtime.engine->hasError()) {
            message = scriptErrorText(runtime.engine->catchError());
            return;
        }
        // 包一层：区分正常返回和抛异常(throw 字符串、数字时 call 拿到的不是 Error，分不出来)；
        // 返回值在 JS 里就换成数字，getter 之类的用户代码也在看门狗保护范围内跑完。
        //   返回对象 {a: 1, b: 2} → {ok, values: {a, b}}  多个输出
        //   返回别的(数、布尔…)    → {ok, single: +r}       一路输出，跟以前的虚拟通道一样转成数
        // 只有一路输出时，返回的对象里没有这个输出的 key 也当成一个数(+r，跟以前的虚拟通道一样)
        const QJSValue wrap = runtime.engine->evaluate(QStringLiteral(R"JS(
            (function(fn, singleKey) {
                return function(ctx) {
                    try {
                        var r = fn(ctx);
                        if (r === null || typeof r !== 'object' || (singleKey !== null && !(singleKey in r)))
                            return {ok: true, single: +r};
                        var values = {};
                        for (var key in r) values[key] = +r[key];
                        return {ok: true, values: values};
                    } catch (e) {
                        try { return {ok: false, message: '' + e, line: +(e && e.lineNumber) || 0}; }
                        catch (_) { return {ok: false, message: '脚本抛出无法读取的异常', line: 0}; }
                    }
                };
            })
        )JS"));
        runtime.function = wrap.call({tick, definition.outputs.size() == 1 ? QJSValue(definition.outputs.first().key)
                                                                            : QJSValue(QJSValue::NullValue)});
    }, message);
    if (!message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    return true;
}

void FunctionManager::appendOutputs(Runtime &runtime)
{
    runtime.outputIndices.clear();
    for (const FunctionOutput &output : runtime.definition.outputs) {
        runtime.outputIndices.append(
            m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name, output.unit, output.color));
    }
}

bool FunctionManager::addFunction(const FunctionDefinition &definition, QString *error)
{
    auto runtime = std::make_unique<Runtime>();
    if (!compile(definition, *runtime, error))
        return false;  // 脚本有错：不建通道，什么都不留下
    m_functions.push_back(std::move(runtime));
    appendOutputs(*m_functions.back());
    resetIdle();
    emit definitionsChanged();
    return true;
}

bool FunctionManager::updateFunction(int functionIndex, const FunctionDefinition &definition, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    // 先在一边编译新的：写错了直接返回，原来那个照常运行
    auto fresh = std::make_unique<Runtime>();
    if (!compile(definition, *fresh, error))
        return false;

    // 输出通道尽量沿用(编号不变，工作台上绑了这个通道的图不受影响)：
    // 少了的删掉，前面几个改名字、单位、颜色，新的多出来的往后加
    Runtime &old = *m_functions[size_t(functionIndex)];
    const qsizetype keep = qMin(old.outputIndices.size(), definition.outputs.size());
    // 多出来的旧输出从后往前删。old 还在 m_functions 里，删的时候 virtualChannelRemoved 会顺便调整它记着的编号
    for (qsizetype i = old.outputIndices.size() - 1; i >= keep; --i) {
        if (old.outputIndices.at(i) >= 0)
            m_store->removeVirtualChannel(old.outputIndices.at(i));
    }
    fresh->outputIndices = old.outputIndices.mid(0, keep);  // 调整过的编号直接抄
    fresh->legacySlotless = old.legacySlotless;
    fresh->needsOutputs = old.needsOutputs;
    for (qsizetype i = 0; i < keep; ++i) {
        const FunctionOutput &output = definition.outputs.at(i);
        if (fresh->outputIndices.at(i) >= 0)
            m_store->updateVirtualChannel(fresh->outputIndices.at(i), output.name.isEmpty() ? output.key : output.name,
                                          output.unit, output.color);
    }
    if (!fresh->needsOutputs) {
        for (qsizetype i = keep; i < definition.outputs.size(); ++i) {
            const FunctionOutput &output = definition.outputs.at(i);
            fresh->outputIndices.append(
                m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name, output.unit, output.color));
        }
    }
    m_functions[size_t(functionIndex)] = std::move(fresh);
    resetIdle();
    emit functionStateChanged(functionIndex, QString());  // 改好了：之前要是出错暂停，现在恢复
    emit definitionsChanged();
    return true;
}

bool FunctionManager::restartFunction(int functionIndex, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    return updateFunction(functionIndex, m_functions[size_t(functionIndex)]->definition, error);
}

void FunctionManager::removeOutputs(Runtime &runtime)
{
    // 从后往前删：同一个 function 的输出编号是递增的，先删后面的，前面的编号不受影响。
    // 删的过程中 virtualChannelRemoved 会调整所有 function(包括这个)记着的编号
    for (qsizetype i = runtime.outputIndices.size() - 1; i >= 0; --i) {
        const int index = runtime.outputIndices.at(i);
        if (index >= 0)
            m_store->removeVirtualChannel(index);
    }
    runtime.outputIndices.clear();
}

bool FunctionManager::removeFunction(int functionIndex, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    removeOutputs(*m_functions[size_t(functionIndex)]);
    m_functions.erase(m_functions.begin() + functionIndex);
    emit definitionsChanged();
    return true;
}

FunctionDefinition FunctionManager::definition(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return {};
    return m_functions[size_t(functionIndex)]->definition;
}

QString FunctionManager::functionError(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return {};
    return m_functions[size_t(functionIndex)]->error;
}

int FunctionManager::functionForOutputChannel(int storeIndex) const
{
    for (int i = 0; i < int(m_functions.size()); ++i) {
        if (storeIndex >= 0 && m_functions[size_t(i)]->outputIndices.contains(storeIndex))
            return i;
    }
    return -1;
}

void FunctionManager::clear()
{
    if (m_relocating) {
        m_relocating = false;
        emit definitionsReplaced();
    }
    m_functions.clear();
    m_lastActualTime = -1.0;
    m_inputTimestamp = -1.0;
    m_legacyPending = false;
    m_clock.restart();
    resetIdle();
}

QJsonArray FunctionManager::functions() const
{
    QJsonArray array;
    for (const auto &runtime : m_functions) {
        FunctionDefinition definition = runtime->definition;
        // 用户在通道列表里改了名字 / 单位 / 颜色时，以数据中心里的为准
        for (int oi = 0; oi < definition.outputs.size() && oi < runtime->outputIndices.size(); ++oi) {
            const int index = runtime->outputIndices.at(oi);
            if (index < 0 || index >= m_store->count())
                continue;
            const ChannelStore::Channel &channel = m_store->channel(index);
            definition.outputs[oi].name = channel.name;
            definition.outputs[oi].unit = channel.unit;
            definition.outputs[oi].color = channel.color;
        }
        QJsonObject object = definition.toJson();
        // 记下每个输出在数据中心的位置，恢复时放回原位(还在等设备数据挪位置的，不记临时位置)
        QJsonArray outputs = object.value(QStringLiteral("outputs")).toArray();
        for (int oi = 0; oi < outputs.size(); ++oi) {
            QJsonObject output = outputs.at(oi).toObject();
            const bool known = !runtime->legacySlotless && !runtime->needsOutputs && oi < runtime->outputIndices.size();
            output.insert(kStoreIndex, known ? runtime->outputIndices.at(oi) : -1);
            outputs.replace(oi, output);
        }
        object.insert(QStringLiteral("outputs"), outputs);
        object.insert(kActualChannelCount, m_store->actualChannelCount());
        array.append(object);
    }
    return array;
}

void FunctionManager::setDefinitions(const QJsonArray &functions, const QJsonArray &legacyVirtualChannels)
{
    emit definitionsReplacing();
    // 先删掉现在的输出通道：不然读一次布局 / 回放一次就多出一套同名通道
    while (!m_functions.empty())
        removeFunction(int(m_functions.size()) - 1);
    m_lastActualTime = -1.0;
    m_legacyPending = false;

    QJsonArray all = functions;
    for (const QJsonValue &value : FunctionDefinition::migrateLegacyVirtualChannels(legacyVirtualChannels))
        all.append(value);

    // 设备还没连上时先补齐保存时的实际通道数，输出才能放回原来的位置
    const bool hadDeviceChannels = m_store->actualChannelCount() > 0;
    int actualCount = 0;
    for (const QJsonValue &value : std::as_const(all))
        actualCount = qMax(actualCount, value.toObject().value(kActualChannelCount).toInt());
    m_store->ensureActualChannels(qMin(actualCount, int(ChannelStore::kMaxChannels)));

    // 先把所有 function 建好(坏脚本也留着：用户能直接点开改，后面的通道不错位)，输出先不放
    struct Placement
    {
        size_t function;
        int output;
        int slot;
    };
    std::vector<Placement> placements;
    for (const QJsonValue &value : std::as_const(all)) {
        const QJsonObject object = value.toObject();
        FunctionDefinition definition;
        QString error;
        if (!FunctionDefinition::fromJson(object, &definition, &error) || definition.outputs.isEmpty())
            continue;
        QHash<QString, int> savedSlots;
        for (const QJsonValue &output : object.value(QStringLiteral("outputs")).toArray()) {
            const QJsonObject outputObject = output.toObject();
            savedSlots.insert(outputObject.value(QStringLiteral("key")).toString().trimmed(),
                              outputObject.value(kStoreIndex).toInt(-1));
        }
        auto runtime = std::make_unique<Runtime>();
        if (!compile(definition, *runtime, &error))
            runtime->error = error.isEmpty() ? tr("脚本编译失败") : error;
        runtime->outputIndices = QList<int>(definition.outputs.size(), -1);
        bool anySlot = false;
        for (int oi = 0; oi < definition.outputs.size(); ++oi) {
            const int slot = savedSlots.value(definition.outputs.at(oi).key, -1);
            anySlot = anySlot || slot >= 0;
            placements.push_back({m_functions.size(), oi, slot});
        }
        if (!anySlot && !hadDeviceChannels && actualCount == 0) {
            runtime->legacySlotless = true;
            m_legacyPending = true;
        }
        m_functions.push_back(std::move(runtime));
    }

    // 按保存的位置从小到大插回去(没存位置的放最后)。从小到大插，前面的不会被后插的挤错位；
    // 已经放好的输出由 virtualChannelInserted 往后挪
    std::stable_sort(placements.begin(), placements.end(), [](const Placement &a, const Placement &b) {
        return (a.slot < 0 ? INT_MAX : a.slot) < (b.slot < 0 ? INT_MAX : b.slot);
    });
    for (const Placement &placement : placements) {
        Runtime &runtime = *m_functions[placement.function];
        const FunctionOutput &output = runtime.definition.outputs.at(placement.output);
        const int index = m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name,
                                                     output.unit, output.color, placement.slot);
        runtime.outputIndices[placement.output] = index;
    }
    for (int i = 0; i < int(m_functions.size()); ++i) {
        if (!m_functions[size_t(i)]->error.isEmpty())
            emit functionStateChanged(i, m_functions[size_t(i)]->error);
    }
    resetIdle();
    emit definitionsReplaced();
}

double FunctionManager::currentTime() const
{
    return m_inputTimestamp >= 0 ? m_inputTimestamp : double(m_clock.nsecsElapsed()) / 1e9;
}

void FunctionManager::processFrames(const QList<QList<float>> &frames)
{
    processFramesAt(frames, currentTime());
}

int FunctionManager::idleSampleRate() const
{
    int rate = 0;
    // 只有「持续生成」的 function 要空闲帧；全是「跟随输入」时设备一停，时间轴也停
    for (const auto &runtime : m_functions) {
        if (runtime->definition.enabled && runtime->error.isEmpty()
            && runtime->definition.runMode == FunctionDefinition::RunMode::Generate)
            rate = qMax(rate, runtime->sampleRate);
    }
    return rate;
}

void FunctionManager::resetIdle()
{
    m_lastIdleTime = currentTime();
    m_idleRemainder = 0.0;
}

void FunctionManager::onIdle()
{
    if (m_inputTimestamp >= 0)
        return;  // 回放：时间跟着录制走，不能用墙上时间补帧
    advanceIdleTo(double(m_clock.nsecsElapsed()) / 1e9);
}

void FunctionManager::advanceIdleTo(double seconds)
{
    if (!std::isfinite(seconds) || seconds < m_lastIdleTime)
        return;
    const double previous = m_lastIdleTime;
    m_lastIdleTime = seconds;
    // 所有通道共享帧号，所以空闲帧用各 function 要的采样率里最高的那个作为共同的时间网格
    const int rate = idleSampleRate();
    if (rate <= 0)
        return;
    // 设备数据还在来：function 已经在 processFrames 里跟每一帧算过了，不再补帧
    if (m_lastActualTime >= 0 && seconds - m_lastActualTime < kActualIdleSeconds)
        return;
    const double from = m_lastActualTime >= 0 ? qMax(previous, m_lastActualTime + kActualIdleSeconds) : previous;
    const double pending = qMax(0.0, seconds - from) * rate + m_idleRemainder;
    // 界面长时间卡住后最多补一秒，避免一次生成几百万帧让界面继续卡
    const int count = int(qMin(std::floor(pending + 1e-9), double(rate)));
    m_idleRemainder = pending - std::floor(pending + 1e-9);
    // 补帧最多花 idleBudgetMs()：脚本慢的时候(比如一次 4 ms)，补一秒的帧要算好几秒，
    // 算的这段时间又欠下更多要补的，程序就一直卡死在这里。超时就把剩下的跳过(这几帧没有输出)，
    // 界面照常响应，状态栏的卡顿提示会说是哪个 function 太慢
    QElapsedTimer budget;
    budget.start();
    for (int i = 0; i < count; ++i) {
        if (budget.elapsed() >= g_idleBudgetMs.load()) {
            m_idleRemainder = 0.0;
            break;
        }
        const double time = seconds - (m_idleRemainder + count - 1 - i) / rate;
        const qint64 frame = m_store->totalFrames();
        QHash<int, float> values;
        for (int fn = 0; fn < int(m_functions.size()); ++fn) {
            // 跟随输入的 function 在空闲帧里不算，输出留空(NaN)
            if (m_functions[size_t(fn)]->definition.runMode != FunctionDefinition::RunMode::Generate)
                continue;
            // 没有设备数据：ctx.value 取到的都是 0
            run(fn, frame, time, rate, nullptr, nullptr, [&values](int index, float value) { values.insert(index, value); });
        }
        m_store->appendVirtualFrame(values);
        emit framesReady(frame, 1);
    }
    reportBusyTime();
}

int FunctionManager::idleBudgetMs()
{
    return g_idleBudgetMs.load();
}

void FunctionManager::setIdleBudgetMs(int ms)
{
    g_idleBudgetMs.store(qMax(1, ms));
}

void FunctionManager::reportBusyTime()
{
    for (const auto &runtime : m_functions) {
        PerfMonitor::add(PerfMonitor::Kind::Function, runtime->definition.name, runtime->busyNs);
        runtime->busyNs = 0;
    }
}

void FunctionManager::run(int functionIndex, qint64 frame, double time, double rate,
                          const QHash<QString, int> *columns, const QList<float> *row,
                          const std::function<void(int, float)> &write)
{
    Runtime &runtime = *m_functions[size_t(functionIndex)];
    if (!runtime.definition.enabled || !runtime.error.isEmpty())
        return;
    runtime.context->setFrame(frame);
    runtime.context->setTime(time);
    runtime.context->setRate(rate);
    runtime.context->setValues(columns, row);
    QJSValue result;
    QElapsedTimer clock;
    clock.start();
    const bool ok = m_watchdog->execute(runtime.engine.get(), [&] {
        result = runtime.function.call({runtime.contextObject});
        if (result.isError())
            runtime.error = scriptErrorText(result);
        else if (!result.property(QStringLiteral("ok")).toBool()) {
            const QString message = result.property(QStringLiteral("message")).toString();
            const int line = result.property(QStringLiteral("line")).toInt();
            runtime.error = line > 0 ? tr("第 %1 行：%2").arg(line).arg(message) : message;
            if (runtime.error.isEmpty())
                runtime.error = tr("脚本抛出空异常");
        }
        if (runtime.engine->hasError())
            runtime.error = scriptErrorText(runtime.engine->catchError());
    }, runtime.error);
    runtime.context->clearValues();
    runtime.busyNs += clock.nsecsElapsed();
    if (!ok || !runtime.error.isEmpty()) {
        emit functionStateChanged(functionIndex, runtime.error);  // 暂停，等用户改好代码(updateFunction 会恢复)
        return;
    }
    // 返回一个数：写进第一个输出；返回对象：按每个输出的 key 取
    const QJSValue single = result.property(QStringLiteral("single"));
    const QJSValue outputs = result.property(QStringLiteral("values"));
    for (int oi = 0; oi < runtime.definition.outputs.size() && oi < runtime.outputIndices.size(); ++oi) {
        const QJSValue value = oi == 0 && single.isNumber()
                                   ? single
                                   : outputs.property(runtime.definition.outputs.at(oi).key);
        if (value.isNumber() && runtime.outputIndices.at(oi) >= 0)
            write(runtime.outputIndices.at(oi), float(value.toNumber()));
    }
}

void FunctionManager::processFramesAt(const QList<QList<float>> &frames, double seconds, qint64 firstFrame)
{
    if (frames.isEmpty() || !std::isfinite(seconds) || seconds < 0)
        return;

    // 这一批帧均匀分布在上一批到这一批之间，ctx.rate 按收到的帧数估算(第一批没有间隔可测，是 0)
    const double span = m_lastActualTime >= 0 ? seconds - m_lastActualTime : 0.0;
    const double rate = span > 0 ? double(frames.size()) / span : 0.0;
    const double start = span > 0 ? m_lastActualTime : seconds;
    m_lastActualTime = seconds;
    m_lastIdleTime = seconds;
    m_idleRemainder = 0.0;
    if (firstFrame < 0) firstFrame = m_store->totalFrames() - frames.size();
    if (m_functions.empty()) {
        if (m_relocating) {  // 挪位置的 function 中途被删光了：也要说一声挪完了
            m_relocating = false;
            emit definitionsReplaced();
        }
        emit framesReady(firstFrame, int(frames.size()));
        return;
    }

    // 老布局的输出等设备通道建好了再放到后面(见 actualInputStarting)
    for (const auto &runtime : m_functions) {
        if (runtime->needsOutputs) {
            runtime->needsOutputs = false;
            appendOutputs(*runtime);
        }
    }
    if (m_relocating) {
        m_relocating = false;
        emit definitionsReplaced();
    }

    // 名字 → 帧里第几路，这一批帧共用一张表(以前每帧建一张、每个 function 再拷一份，5000 帧/秒时比脚本本身还费时间)。
    // 帧里的第 i 路不一定是数据中心的第 i 个通道(function 的输出可能排在前面)，按实际通道的编号找。
    // ctx.value() 按地址(Modbus 40001)、设备给的名字、显示的名字都能取；重名时显示的名字优先(最后写)
    QHash<QString, int> columns;
    for (int i = 0; i < m_store->actualChannelCount(); ++i) {
        const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
        if (!channel.address.isEmpty())
            columns.insert(channel.address, i);
        columns.insert(channel.deviceName, i);
        columns.insert(channel.name, i);
    }
    for (qsizetype fi = 0; fi < frames.size(); ++fi) {
        const QList<float> &row = frames.at(fi);
        const qint64 frame = firstFrame + fi;
        const double time = rate > 0 ? start + double(fi + 1) / rate : seconds;
        for (int fn = 0; fn < int(m_functions.size()); ++fn) {
            run(fn, frame, time, rate, &columns, &row,
                [this, frame](int index, float value) { m_store->setSampleAtFrame(index, frame, value); });
        }
    }
    reportBusyTime();
    emit framesReady(firstFrame, int(frames.size()));
}
