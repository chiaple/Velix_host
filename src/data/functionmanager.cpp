#include "data/functionmanager.h"
#include "data/perfmonitor.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSet>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "data/functionscript.h"

struct FunctionManager::Runtime
{
    FunctionDefinition definition;
    QList<int> outputIndices;  // 每个输出在 ChannelStore 里的编号，跟 definition.outputs 一一对应；-1 = 没有通道
    quint64 id = 0;            // 后台线程按这个找到自己那份脚本；改一次就换一个，旧的结果对不上就不用
    std::unique_ptr<FunctionScript> script;  // 当场算(最长延时 0)时脚本在这里；后台算时在后台线程
    QString error;      // 非空：出过错，暂停执行，避免每帧都报一遍
    int sampleRate = 1000;  // 没有设备数据时的生成采样率：tick.sampleRate，没写就用定义里的
    bool legacySlotless = false;  // 老布局没存位置、恢复时没有设备通道：收到设备数据时挪到后面
    bool needsOutputs = false;    // 输出已经拿掉，等这一批设备通道建好后再追加
    qint64 busyNs = 0;  // 攒着的脚本耗时，一批帧算完交给 PerfMonitor(每次调用都交太碎)
};

// 后台线程(设了「function 最长延时」时)：脚本都在这个线程里编译、执行、删除，主线程只发任务、收结果。
// state 只在后台线程里碰
struct FunctionManager::WorkerState
{
    QHash<quint64, std::shared_ptr<FunctionScript>> scripts;
    QHash<quint64, int> outputCounts;
    QSet<quint64> failed;  // 出过错的：不再跑，等主线程换新的
    std::atomic<bool> noSkip{false};  // 主线程在等后台算完(导出、停止录制)：排队再久也不跳帧
};

struct FunctionManager::Worker
{
    QThread thread;
    QObject *object = nullptr;  // 住在后台线程里，往它身上排任务
    std::shared_ptr<WorkerState> state = std::make_shared<WorkerState>();
};

// 交给后台线程的一批活
struct FunctionManager::Job
{
    quint64 generation = 0;
    bool idle = false;         // 没有设备数据时补的帧(只算持续生成的)
    qint64 firstFrame = 0;     // 设备帧：第一帧的帧号；补帧：预计的帧号
    QList<QList<float>> frames;  // 设备帧(补帧时空的)
    QList<double> times;       // 每一帧的时间
    double rate = 0.0;
    QList<quint64> ids;        // 要算的 function，按顺序
    QHash<QString, int> columns;
    FunctionVariables variables;
    int maxDelayMs = 0;
    QElapsedTimer posted;      // 什么时候交过去的：等太久的就不算了
};

// 后台线程算完交回来的
struct FunctionManager::Result
{
    quint64 generation = 0;
    bool idle = false;
    qint64 firstFrame = 0;
    int count = 0;             // 帧数(补帧算到一半超时时比交过去的少)
    int jobFrames = 0;         // 交过去的帧数(进度用)
    int skipped = 0;           // 等太久没算的帧数
    qint64 skippedFrom = -1;   // 没算的第一帧的帧号(补帧是 -1)
    int waitedMs = 0;          // 排队等了多久(跳过时)
    QList<quint64> ids;        // 这批要算的 function(跳过时写进日志)
    QHash<quint64, QList<float>> values;  // 每个 function：count × 输出数，没值是 NaN
    QHash<quint64, QString> errors;
    QHash<quint64, qint64> busyNs;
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
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
} // namespace

FunctionManager::FunctionManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
    m_clock.start();
    // 定时器只负责唤醒；按经过的时间补齐样本，10 kHz 也不需要每 0.1 ms 唤醒一次
    m_idleTimer.setTimerType(Qt::PreciseTimer);
    m_idleTimer.setInterval(kIdleIntervalMs);
    connect(&m_idleTimer, &QTimer::timeout, this, &FunctionManager::onIdle);
    m_idleTimer.start();

    // 通道名 / 地址 / 数量变化时让名字→列号映射缓存失效
    connect(store, &ChannelStore::channelsChanged, this, [this] { m_columnsDirty = true; });

    // 重连保留已有采样，但旧连接未完成的后台任务不能继续回写。
    const auto restartInput = [this] {
        ++m_generation;
        m_readyFrames = m_store->totalFrames();
        m_inFlight = 0;
        m_idleInFlight = false;
        m_lastActualTime = -1.0;
        resetIdle();
    };
    connect(store, &ChannelStore::dataCleared, this, restartInput);
    connect(store, &ChannelStore::liveSessionStarted, this, restartInput);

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

FunctionManager::~FunctionManager()
{
    stopWorker();
}

void FunctionManager::startWorker()
{
    if (m_worker)
        return;
    m_worker = std::make_unique<Worker>();
    m_worker->object = new QObject;
    m_worker->object->moveToThread(&m_worker->thread);
    m_worker->thread.setObjectName(QStringLiteral("function"));
    m_worker->thread.start();
}

void FunctionManager::stopWorker()
{
    if (!m_worker)
        return;
    // 编译好的 function 在建它的线程里删
    const auto state = m_worker->state;
    QMetaObject::invokeMethod(m_worker->object, [state] { state->scripts.clear(); }, Qt::BlockingQueuedConnection);
    m_worker->thread.quit();
    m_worker->thread.wait();
    delete m_worker->object;
    m_worker.reset();
}

int FunctionManager::maxDelayMs() const
{
    return m_maxDelayMs;
}

void FunctionManager::setMaxDelayMs(int ms)
{
#ifdef Q_OS_WASM
    ms = 0;  // 单线程 WebAssembly 不支持后台工作线程，强制同步计算
#endif
    ms = qBound(0, ms, kMaxDelayLimitMs);
    if (ms == m_maxDelayMs)
        return;
    const bool wasAsync = m_maxDelayMs > 0;
    m_maxDelayMs = ms;
    if (wasAsync == (ms > 0))
        return;  // 只是改了延时：后台线程照旧
    // 当场算 ↔ 后台算：脚本换个线程重新编译(ctx.state 从头开始)，还在路上的结果不要了
    ++m_generation;
    m_inFlight = 0;
    m_idleInFlight = false;
    // 先放掉旧的脚本(后台的在关线程前删掉)，再在新的地方编译
    for (const auto &runtime : m_functions)
        releaseScript(*runtime);
    if (ms > 0)
        startWorker();
    else
        stopWorker();
    for (int i = 0; i < int(m_functions.size()); ++i) {
        Runtime &runtime = *m_functions[size_t(i)];
        QString error;
        if (!compileScript(runtime.definition, runtime, &error) && runtime.error.isEmpty()) {
            runtime.error = error;
            emit functionStateChanged(i, error);
        }
    }
}

void FunctionManager::releaseScript(Runtime &runtime)
{
    runtime.script.reset();
    if (m_worker && runtime.id) {
        const auto state = m_worker->state;
        const quint64 id = runtime.id;
        QMetaObject::invokeMethod(m_worker->object, [state, id] {
            state->scripts.remove(id);
            state->outputCounts.remove(id);
            state->failed.remove(id);
        }, Qt::QueuedConnection);
    }
    runtime.id = 0;
}

// 编译脚本：当场算时在主线程编译；后台算时交给后台线程编译，等它编完(编译只在改 function、读布局时发生)
bool FunctionManager::compileScript(const FunctionDefinition &definition, Runtime &runtime, QString *error)
{
    runtime.definition = definition;
    runtime.id = ++m_nextId;
    if (definition.outputs.isEmpty()) {
        if (error)
            *error = tr("function 至少要有一个输出");
        return false;
    }
    if (!m_worker) {
        runtime.script = std::make_unique<FunctionScript>();
        const bool ok = runtime.script->compile(definition, error);
        runtime.sampleRate = runtime.script->sampleRate();
        if (!ok)
            runtime.script.reset();
        return ok;
    }
    bool ok = false;
    QString message;
    int sampleRate = definition.sampleRate;
    const auto state = m_worker->state;
    const quint64 id = runtime.id;
    QMetaObject::invokeMethod(m_worker->object, [&, state, id] {
        auto script = std::make_shared<FunctionScript>();
        ok = script->compile(definition, &message);
        sampleRate = script->sampleRate();
        if (ok) {
            state->scripts.insert(id, script);
            state->outputCounts.insert(id, int(definition.outputs.size()));
        }
    }, Qt::BlockingQueuedConnection);
    runtime.sampleRate = sampleRate;
    if (!ok && error)
        *error = message;
    return ok;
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
    if (!compileScript(definition, *runtime, error)) {
        releaseScript(*runtime);
        return false;  // 脚本有错：不建通道，什么都不留下
    }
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
    if (!compileScript(definition, *fresh, error)) {
        releaseScript(*fresh);
        return false;
    }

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
    releaseScript(old);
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

void FunctionManager::setFunctionEnabled(int functionIndex, bool enabled)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return;
    Runtime &runtime = *m_functions[size_t(functionIndex)];
    if (runtime.definition.enabled == enabled)
        return;
    runtime.definition.enabled = enabled;
    resetIdle();  // 重新启用的持续生成 function 从现在开始补帧，不补停用期间的
    emit definitionsChanged();
}

bool FunctionManager::functionEnabled(int functionIndex) const
{
    return functionIndex >= 0 && functionIndex < int(m_functions.size())
        && m_functions[size_t(functionIndex)]->definition.enabled;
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
    releaseScript(*m_functions[size_t(functionIndex)]);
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
    for (const auto &runtime : m_functions)
        releaseScript(*runtime);
    m_functions.clear();
    ++m_generation;  // 数据中心重来了：还在后台算的旧帧不要了(帧号从 0 重数，写回去会写错地方)
    m_readyFrames = 0;
    m_inFlight = 0;
    m_idleInFlight = false;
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
    ++m_generation;  // 整套换了：还在后台算的结果不要了
    m_inFlight = 0;
    m_idleInFlight = false;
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
        if (!compileScript(definition, *runtime, &error))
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

void FunctionManager::setIdleGenerationEnabled(bool enabled)
{
    if (!enabled) {
        m_idleTimer.stop();
    } else if (!m_idleTimer.isActive()) {
        resetIdle();
        m_idleTimer.start();
    }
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
    // 后台还在算上一批补帧：先不往前走，时间攒着下次一起补(最多一秒)，免得一批批排着队越积越多
    if (m_worker && m_idleInFlight)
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
    if (count <= 0)
        return;

    if (m_worker) {
        // 后台算：算好了再一帧帧加进数据中心(见 applyResult)。跟随输入的 function 在空闲帧里不算。
        // 一次最多交一个定时器间隔(20 ms)的量：脚本慢、欠了很多时，多的直接跳过，只补最新的这一段，
        // 结果一小块一小块地回来，画面是连着往前走的，不会攒半天再一下跳一大段
        const int perJob = qMax(1, int(std::ceil(rate * kIdleIntervalMs / 1000.0)));
        const int take = qMin(count, perJob);
        if (count > take) {
            QStringList names;
            for (const auto &runtime : m_functions) {
                if (runtime->definition.enabled && runtime->error.isEmpty()
                    && runtime->definition.runMode == FunctionDefinition::RunMode::Generate)
                    names << runtime->definition.name;
            }
            emit framesSkipped(-1, count - take, 0, names);
        }
        Job job;
        job.idle = true;
        job.firstFrame = m_store->totalFrames();
        job.rate = rate;
        for (int i = count - take; i < count; ++i)
            job.times.append(seconds - (m_idleRemainder + count - 1 - i) / rate);
        for (const auto &runtime : m_functions) {
            if (runtime->definition.enabled && runtime->error.isEmpty()
                && runtime->definition.runMode == FunctionDefinition::RunMode::Generate)
                job.ids.append(runtime->id);
        }
        m_idleInFlight = true;
        post(std::move(job));
        return;
    }

    // 补帧最多花 idleBudgetMs()：脚本慢的时候(比如一次 4 ms)，补一秒的帧要算好几秒，
    // 算的这段时间又欠下更多要补的，程序就一直卡死在这里。超时就把剩下的跳过(这几帧没有输出)，
    // 界面照常响应，状态栏的卡顿提示会说是哪个 function 太慢
    refreshVariables();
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
        markReady(frame, 1);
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
    if (!runtime.definition.enabled || !runtime.error.isEmpty() || !runtime.script)
        return;
    QElapsedTimer clock;
    clock.start();
    const bool ok = runtime.script->run(frame, time, rate, columns, row, &m_variables,
                                        [&runtime, &write](int output, float value) {
        if (output < runtime.outputIndices.size() && runtime.outputIndices.at(output) >= 0)
            write(runtime.outputIndices.at(output), value);
    });
    runtime.busyNs += clock.nsecsElapsed();
    if (!ok) {
        runtime.error = tr("function 未能编译");
        emit functionStateChanged(functionIndex, runtime.error);  // 暂停，等用户改好(updateFunction 会恢复)
    }
}

// 发 framesReady，顺便记下输出写到哪一帧了(见 readyFrames)
void FunctionManager::markReady(qint64 firstFrame, int count)
{
    m_readyFrames = qMax(m_readyFrames, firstFrame + count);
    emit framesReady(firstFrame, count);
}

void FunctionManager::processFlatFrames(const float *data, int frameCount, int channels)
{
    if (!data || frameCount <= 0 || channels <= 0)
        return;
    if (m_functions.empty() && m_inFlight == 0) {
        if (m_relocating) {
            m_relocating = false;
            emit definitionsReplaced();
        }
        m_lastActualTime = currentTime();
        resetIdle();
        const qint64 firstFrame = m_store->totalFrames() - frameCount;
        markReady(firstFrame, frameCount);
        return;
    }
    QList<QList<float>> frames;
    frames.reserve(frameCount);
    for (int f = 0; f < frameCount; ++f) {
        QList<float> row(channels);
        const float *src = data + f * channels;
        for (int c = 0; c < channels; ++c)
            row[c] = src[c];
        frames.append(std::move(row));
    }
    processFramesAt(frames, currentTime());
}

void FunctionManager::refreshVariables()
{
    if (m_variableSource)
        m_variables = m_variableSource();
}

void FunctionManager::rebuildColumnsCache(int staticWidth)
{
    m_columnsCache.clear();
    // 帧里的第 i 路不一定是数据中心的第 i 个通道(function 的输出可能排在前面)，按实际通道的编号找。
    // ctx.value() 按地址(Modbus 40001)、设备给的名字、显示的名字都能取；重名时显示的名字优先(最后写)
    for (int i = 0; i < m_store->actualChannelCount(); ++i) {
        const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
        if (!channel.address.isEmpty())
            m_columnsCache.insert(channel.address, i);
        m_columnsCache.insert(channel.deviceName, i);
        m_columnsCache.insert(channel.name, i);
    }
    if (staticWidth >= 0) {
        int staticOffset = 0;
        for (int c = 0; c < m_store->count(); ++c) {
            const ChannelStore::Channel &channel = m_store->channel(c);
            if (!channel.staticChannel)
                continue;
            m_columnsCache.insert(channel.deviceName, staticWidth + staticOffset);
            m_columnsCache.insert(channel.name, staticWidth + staticOffset);
            ++staticOffset;
        }
    }
    m_cachedStaticWidth = staticWidth;
    m_columnsDirty = false;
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
        if (m_inFlight == 0) {
            markReady(firstFrame, int(frames.size()));
            return;
        }
        // 前面还有在后台算的：排在它们后面，framesReady 按帧的先后发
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

    // 静态通道(#VAL)不在设备帧里：把它们记住的值接在每一帧后面，ctx.value("模式") 照样取得到
    QList<QList<float>> withStatic;
    int staticWidth = -1;
    if (m_store->staticChannelCount() > 0) {
        int width = m_store->actualChannelCount();
        for (const QList<float> &row : frames)
            width = qMax(width, int(row.size()));
        staticWidth = width;
        QList<float> held;
        for (int c = 0; c < m_store->count(); ++c) {
            const ChannelStore::Channel &channel = m_store->channel(c);
            if (!channel.staticChannel)
                continue;
            held.append(channel.heldValue);
        }
        withStatic.reserve(frames.size());
        for (QList<float> row : frames) {
            row.resize(width, std::numeric_limits<float>::quiet_NaN());
            row += held;
            withStatic.append(std::move(row));
        }
    }
    // 名字 → 帧里第几路：只在 channelsChanged 或静态通道起始偏移变了时重建，平时直接复用缓存(QHash 隐式共享)
    if (m_columnsDirty || m_cachedStaticWidth != staticWidth)
        rebuildColumnsCache(staticWidth);
    const QList<QList<float>> &rows = withStatic.isEmpty() ? frames : withStatic;

    if (m_worker) {
        // 后台算：界面不等，算好了写回数据中心再发 framesReady(见 applyResult)
        Job job;
        job.firstFrame = firstFrame;
        job.frames = rows;
        job.rate = rate;
        for (qsizetype fi = 0; fi < frames.size(); ++fi)
            job.times.append(rate > 0 ? start + double(fi + 1) / rate : seconds);
        for (const auto &runtime : m_functions) {
            if (runtime->definition.enabled && runtime->error.isEmpty())
                job.ids.append(runtime->id);
        }
        job.columns = m_columnsCache;
        // 按文件时间算的(打开 CSV、回放录制)：要一帧不落地算完、马上能用，等后台算好再往下走
        post(std::move(job), m_inputTimestamp >= 0);
        return;
    }

    refreshVariables();
    for (qsizetype fi = 0; fi < rows.size(); ++fi) {
        const QList<float> &row = rows.at(fi);
        const qint64 frame = firstFrame + fi;
        const double time = rate > 0 ? start + double(fi + 1) / rate : seconds;
        for (int fn = 0; fn < int(m_functions.size()); ++fn) {
            run(fn, frame, time, rate, &m_columnsCache, &row,
                [this, frame](int index, float value) { m_store->setSampleAtFrame(index, frame, value); });
        }
    }
    reportBusyTime();
    markReady(firstFrame, int(frames.size()));
}

// 交给后台线程算，算完把结果排回主线程(applyResult)。wait：在这里等它算完(不跳帧)
void FunctionManager::post(Job job, bool wait)
{
    job.generation = m_generation;
    job.maxDelayMs = wait ? INT_MAX : m_maxDelayMs;  // 要等结果的不跳帧
    refreshVariables();
    job.variables = m_variables;
    job.posted.start();
    ++m_inFlight;
    ++m_postedJobs;
    m_postedFrames += job.times.size();
    const auto state = m_worker->state;
    QPointer<FunctionManager> self(this);
    if (wait) {
        // 在后台算，这边等着。前面还没交回来的结果先按顺序用掉(它们排在主线程的事件队列里)，再用这一批的
        Result result;
        QMetaObject::invokeMethod(m_worker->object, [&] { result = compute(*state, job); },
                                  Qt::BlockingQueuedConnection);
        QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
        applyResult(result);
        return;
    }
    QMetaObject::invokeMethod(m_worker->object, [state, self, job = std::move(job)] {
        Result result = compute(*state, job);
        // 主线程已经没了(程序退出中)就算了
        QMetaObject::invokeMethod(self, [self, result = std::move(result)] {
            if (self)
                self->applyResult(result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

// 在后台线程里算一批：按顺序跑每个 function，等得比「最长延时」还久的整批跳过；补帧算到超过最长延时也停下
FunctionManager::Result FunctionManager::compute(WorkerState &state, const Job &job)
{
    {
        Result result;
        result.generation = job.generation;
        result.idle = job.idle;
        result.firstFrame = job.firstFrame;
        result.ids = job.ids;
        result.jobFrames = int(job.times.size());
        const int frames = int(job.times.size());
        const bool mayskip = !state.noSkip.load();
        if (mayskip && job.posted.elapsed() > job.maxDelayMs && !job.ids.isEmpty()) {
            // 排队太久(后台算不过来)：这一批不算了，输出留空，好让后面的赶上来
            result.count = job.idle ? 0 : frames;
            result.skipped = frames;
            result.skippedFrom = job.idle ? -1 : job.firstFrame;
            result.waitedMs = int(job.posted.elapsed());
        } else {
            QElapsedTimer budget;
            budget.start();
            int done = 0;
            for (int fi = 0; fi < frames; ++fi) {
                if (mayskip && job.idle && fi > 0 && job.posted.elapsed() > job.maxDelayMs) {
                    result.skipped = frames - fi;  // 补帧来不及：后面的不补了
                    result.waitedMs = int(job.posted.elapsed());
                    break;
                }
                const QList<float> *row = job.idle ? nullptr : &job.frames.at(fi);
                for (const quint64 id : job.ids) {
                    const auto script = state.scripts.value(id);
                    if (!script || state.failed.contains(id))
                        continue;
                    const int outputs = state.outputCounts.value(id);
                    QList<float> &values = result.values[id];
                    if (values.isEmpty())
                        values = QList<float>(qsizetype(frames) * outputs, kNaN);
                    QElapsedTimer clock;
                    clock.start();
                    const bool ok = script->run(job.firstFrame + fi, job.times.at(fi), job.rate,
                                                job.idle ? nullptr : &job.columns, row, &job.variables,
                                                [&values, fi, outputs](int output, float value) {
                        values[qsizetype(fi) * outputs + output] = value;
                    });
                    result.busyNs[id] += clock.nsecsElapsed();
                    if (!ok) {
                        state.failed.insert(id);
                        result.errors.insert(id, QCoreApplication::translate("FunctionManager", "function 未能编译"));
                    }
                }
                done = fi + 1;
            }
            result.count = job.idle ? done : frames;
        }
        return result;
    }
}

void FunctionManager::finishPending()
{
    if (!m_worker || m_inFlight == 0)
        return;
    // 在后台排一个空任务等它跑完：前面排着的都算完了(这期间排队再久也不跳)。
    // 它们的结果排在主线程的事件队列里，当场用掉，写回数据中心
    setFinishing(true);
    QMetaObject::invokeMethod(m_worker->object, [] {}, Qt::BlockingQueuedConnection);
    setFinishing(false);
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

void FunctionManager::setFinishing(bool on)
{
    if (m_worker)
        m_worker->state->noSkip.store(on);
}

void FunctionManager::applyResult(const Result &result)
{
    // 进度：不管这一批还用不用，都算交回来了(结果按交过去的顺序回来)
    ++m_appliedJobs;
    m_appliedFrames += result.jobFrames;
    const auto progress = qScopeGuard([this] { emit resultApplied(); });
    if (result.generation != m_generation)
        return;  // 中间清过数据 / 换过整套定义 / 换过当场算还是后台算：这一批作废
    --m_inFlight;
    if (result.idle)
        m_idleInFlight = false;
    if (result.skipped > 0) {
        QStringList names;
        for (const quint64 id : result.ids) {
            for (const auto &runtime : m_functions) {
                if (runtime->id == id)
                    names << runtime->definition.name;
            }
        }
        emit framesSkipped(result.skippedFrom, result.skipped, result.waitedMs, names);
    }

    // 出错的：暂停，跟当场算一样提示
    for (auto it = result.errors.cbegin(); it != result.errors.cend(); ++it) {
        for (int i = 0; i < int(m_functions.size()); ++i) {
            Runtime &runtime = *m_functions[size_t(i)];
            if (runtime.id == it.key() && runtime.error.isEmpty()) {
                runtime.error = it.value();
                emit functionStateChanged(i, runtime.error);
            }
        }
    }
    // 后台花的时间不占界面，不进卡顿提示(PerfMonitor 只统计主线程)

    // 结果按 function 的编号找回现在的输出通道(中间删了、改了的找不到就跳过)
    auto writeFrame = [this, &result](int fi, const std::function<void(int, float)> &write) {
        for (const auto &runtime : m_functions) {
            const auto values = result.values.constFind(runtime->id);
            if (values == result.values.cend())
                continue;
            const int outputs = int(runtime->definition.outputs.size());
            for (int oi = 0; oi < outputs && oi < runtime->outputIndices.size(); ++oi) {
                const float value = values->value(qsizetype(fi) * outputs + oi, kNaN);
                if (!std::isnan(value) && runtime->outputIndices.at(oi) >= 0)
                    write(runtime->outputIndices.at(oi), value);
            }
        }
    };
    if (result.idle) {
        if (!m_idleTimer.isActive())
            return;
        for (int fi = 0; fi < result.count; ++fi) {
            const qint64 frame = m_store->totalFrames();
            QHash<int, float> values;
            writeFrame(fi, [&values](int index, float value) { values.insert(index, value); });
            m_store->appendVirtualFrame(values);
            markReady(frame, 1);
        }
        return;
    }
    for (int fi = 0; fi < result.count; ++fi) {
        const qint64 frame = result.firstFrame + fi;
        writeFrame(fi, [this, frame](int index, float value) { m_store->setSampleAtFrame(index, frame, value); });
    }
    if (!result.values.isEmpty())
        m_store->noteRewrite();  // 晚到的输出：画图的要重画这一段
    markReady(result.firstFrame, result.count);
}
