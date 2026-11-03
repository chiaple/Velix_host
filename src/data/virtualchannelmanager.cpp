#include "data/virtualchannelmanager.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>
#include <QDeadlineTimer>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>
#include <functional>

#include <cmath>
#include <limits>
#include <algorithm>

#include "data/channelstore.h"

namespace {
constexpr double kDefaultRate = 1000.0;
constexpr int kDefaultIdleMs = 20;
constexpr double kActualIdleSeconds = 0.15;
constexpr int kMinVirtualRate = 1;
constexpr int kMaxVirtualRate = 10000;
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
} // namespace

// 类似单片机的看门狗：独立线程计时，主线程即使困在 JS 死循环里也能被打断。
// 只有 setInterrupted 可跨线程调用；引擎、脚本和通道数据仍只在原线程访问。
class ScriptWatchdog : private QThread
{
public:
    ~ScriptWatchdog() override
    {
        { QMutexLocker lock(&m_mutex); m_stopping = true; m_changed.wakeAll(); }
        wait();
    }

    bool execute(QJSEngine *engine, const std::function<void()> &operation, QString &error)
    {
#ifdef Q_OS_WASM
        // 单线程网页版没有独立看门狗，不能假装具有超时保护。
        Q_UNUSED(engine);
        Q_UNUSED(operation);
        error = QObject::tr("网页版暂不支持受保护的虚拟通道脚本，请使用桌面版");
        return false;
#else
        {
            QMutexLocker lock(&m_mutex);
            if (!isRunning())
                start();
            engine->setInterrupted(false);
            m_engine = engine;
            m_deadline = QDeadlineTimer(100);
            ++m_generation;
            m_changed.wakeAll();
        }
        operation();
        QMutexLocker lock(&m_mutex);
        // 持锁撤销监控后引擎才可以销毁，防止看门狗碰到已经释放的指针。
        m_engine = nullptr;
        ++m_generation;
        m_changed.wakeAll();
        if (engine->isInterrupted())
            error = QObject::tr("脚本执行超过 100 ms，已暂停；请检查死循环或减少计算量");
        return error.isEmpty();
#endif
    }

private:
    void run() override
    {
        QMutexLocker lock(&m_mutex);
        while (!m_stopping) {
            if (!m_engine) {
                m_changed.wait(&m_mutex);
                continue;
            }
            const quint64 generation = m_generation;
            if (!m_changed.wait(&m_mutex, m_deadline) && m_engine && generation == m_generation) {
                m_engine->setInterrupted(true);
                m_engine = nullptr;
            }
        }
    }
    QMutex m_mutex;
    QWaitCondition m_changed;
    QDeadlineTimer m_deadline;
    QJSEngine *m_engine = nullptr;
    quint64 m_generation = 0;
    bool m_stopping = false;
};

namespace {
QString scriptError(const QJSValue &value)
{
    const int line = value.property(QStringLiteral("lineNumber")).toInt();
    QString message = value.toString();
    if (message.isEmpty())
        message = QObject::tr("脚本抛出空异常");
    return line > 0 ? QObject::tr("第 %1 行：%2").arg(line).arg(message) : message;
}
}

bool VirtualChannelManager::initialize(Entry &entry, const QString &code, QString &error)
{
    entry.code = code;
    entry.engine = std::make_unique<QJSEngine>();
    entry.context = new VirtualContext();
    QJSEngine::setObjectOwnership(entry.context, QJSEngine::JavaScriptOwnership);
    // 跨帧状态：脚本里 ctx.state.xxx = ...，下一次 tick 还能读到
    entry.context->setState(entry.engine->newObject());
    entry.contextObject = entry.engine->newQObject(entry.context);
    entry.engine->globalObject().setProperty(QStringLiteral("ctx"), entry.contextObject);
    return m_watchdog->execute(entry.engine.get(), [&] {
        QStringList stack;
        const QJSValue result = entry.engine->evaluate(code, QStringLiteral("virtual-channel.js"), 1, &stack);
        if (result.isError() || entry.engine->hasError() || !stack.isEmpty()) {
            error = scriptError(result);
            return;
        }
        entry.function = entry.engine->globalObject().property(QStringLiteral("tick"));
        if (!entry.function.isCallable()) {
            error = tr("代码里必须定义 function tick(ctx)");
            return;
        }
        // getter 也可能执行用户脚本，必须放在看门狗的保护范围内。
        const QJSValue rate = entry.function.property(QStringLiteral("sampleRate"));
        entry.sampleRate = rate.isNumber() ? qBound(kMinVirtualRate, rate.toInt(), kMaxVirtualRate)
                                           : int(kDefaultRate);
        if (entry.engine->hasError())
            error = scriptError(entry.engine->catchError());
        if (!error.isEmpty())
            return;
        // QJSValue::call 把 throw 的值也当作返回值；throw 字符串/数字不能靠 isError 识别。
        // 用一层 try/catch 明确区分成功和异常，数值转换也在里面，行号仍来自原脚本。
        const auto wrap = entry.engine->evaluate(QStringLiteral(R"JS(
            (function(fn) {
                return function(ctx) {
                    try { return {ok: true, value: +fn(ctx)}; }
                    catch (e) {
                        try { return {ok: false, message: '' + e, line: +(e && e.lineNumber) || 0}; }
                        catch (_) { return {ok: false, message: '脚本抛出无法读取的异常', line: 0}; }
                    }
                };
            })
        )JS"));
        entry.function = wrap.call({entry.function});
    }, error);
}

void VirtualContext::setValues(const QHash<QString, float> &values)
{
    m_values.clear();
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        m_values.insert(it.key(), double(it.value()));
}

VirtualChannelManager::VirtualChannelManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_watchdog(std::make_unique<ScriptWatchdog>())
{
    m_idleTimer.setTimerType(Qt::PreciseTimer);
    m_idleTimer.setInterval(kDefaultIdleMs);
    connect(&m_idleTimer, &QTimer::timeout, this, &VirtualChannelManager::onIdle);
    m_idleTimer.start();
    m_clock.start();
    // 老布局没有保存虚拟通道槽位。第一次收到设备数据时，按旧版的
    // “实际通道在前”规则重新建立，保留原来保存的图表绑定。
    connect(store, &ChannelStore::actualInputStarting, this, [this] {
        if (m_legacyPending) {
            m_legacyPending = false;
            clearLiveChannels();
        }
    });
}

VirtualChannelManager::~VirtualChannelManager() = default;

bool VirtualChannelManager::addVirtualChannel(const QString &name, const QString &unit,
                                              const QColor &color, const QString &code,
                                              QString *error)
{
    if (name.trimmed().isEmpty()) {
        if (error)
            *error = tr("通道名不能为空");
        return false;
    }

    auto entry = std::make_unique<Entry>();
    entry->name = name.trimmed();
    QString failure;
    if (!initialize(*entry, code, failure)) {
        if (error)
            *error = failure;
        return false;
    }

    Definition definition;
    definition.name = entry->name;
    definition.unit = unit.trimmed();
    definition.code = code;
    definition.color = color;
    m_definitions.push_back(definition);
    entry->definitionIndex = int(m_definitions.size()) - 1;

    entry->storeIndex = m_store->addVirtualChannel(entry->name, unit, color);
    m_definitions.back().storeIndex = entry->storeIndex;
    m_entries.push_back(std::move(entry));
    updateIdleInterval();
    return true;
}

void VirtualChannelManager::clear()
{
    m_entries.clear();
    m_lastActualTime = -1.0;
    m_time = 0.0;
    m_clock.restart();
    m_inputTimestamp = -1.0;
    updateIdleInterval();
}

void VirtualChannelManager::clearLiveChannels()
{
    for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
        if ((*it)->storeIndex >= 0)
            m_store->removeVirtualChannel((*it)->storeIndex);
    }
    m_entries.clear();
    updateIdleInterval();
}

QJsonArray VirtualChannelManager::definitions() const
{
    // 用户在通道列表里改了名字 / 单位时，以 ChannelStore 里的为准
    std::vector<Definition> defs = m_definitions;
    for (const auto &entry : m_entries) {
        if (entry->definitionIndex < 0 || entry->definitionIndex >= int(defs.size()))
            continue;
        if (entry->storeIndex < 0 || entry->storeIndex >= m_store->count())
            continue;
        const ChannelStore::Channel &channel = m_store->channel(entry->storeIndex);
        defs[size_t(entry->definitionIndex)].name = channel.name;
        defs[size_t(entry->definitionIndex)].unit = channel.unit;
        defs[size_t(entry->definitionIndex)].color = channel.color;
        defs[size_t(entry->definitionIndex)].storeIndex = entry->storeIndex;
    }

    QJsonArray array;
    for (const Definition &def : defs) {
        array.append(QJsonObject{{QStringLiteral("name"), def.name},
                                 {QStringLiteral("unit"), def.unit},
                                 {QStringLiteral("color"), def.color.name()},
                                 {QStringLiteral("code"), def.code},
                                 {QStringLiteral("storeIndex"), m_legacyPending ? -1 : def.storeIndex},
                                 {QStringLiteral("actualChannelCount"), m_store->actualChannelCount()}});
    }
    return array;
}

void VirtualChannelManager::setDefinitions(const QJsonArray &definitions)
{
    clearLiveChannels();
    m_definitions.clear();
    m_legacyPending = false;
    for (const QJsonValue &value : definitions) {
        const QJsonObject object = value.toObject();
        Definition def;
        def.name = object.value(QStringLiteral("name")).toString().trimmed();
        def.unit = object.value(QStringLiteral("unit")).toString();
        def.code = object.value(QStringLiteral("code")).toString();
        def.color = QColor(object.value(QStringLiteral("color")).toString());
        def.storeIndex = object.value(QStringLiteral("storeIndex")).toInt(-1);
        def.actualChannelCount = qBound(0, object.value(QStringLiteral("actualChannelCount")).toInt(),
                                        ChannelStore::kMaxChannels);
        if (def.storeIndex < 0 && m_store->actualChannelCount() == 0)
            m_legacyPending = true;
        if (!def.name.isEmpty() && !def.code.isEmpty())
            m_definitions.push_back(def);
    }
    std::stable_sort(m_definitions.begin(), m_definitions.end(), [](const Definition &a, const Definition &b) {
        return a.storeIndex < b.storeIndex;
    });
    materialize();
}

void VirtualChannelManager::materialize()
{
    if (!m_entries.empty() || m_definitions.empty())
        return;
    int actualCount = 0;
    for (size_t di = 0; di < m_definitions.size(); ++di) {
        const Definition &def = m_definitions[di];
        auto entry = std::make_unique<Entry>();
        entry->definitionIndex = int(di);
        entry->name = def.name;
        // 坏脚本也保留通道槽位和代码，用户可以直接编辑修复，不让后面的绑定错位。
        initialize(*entry, def.code, entry->error);
        // 先补齐这个虚拟通道之前的实际槽位，再恢复它；不需要硬件已连接。
        const int slot = def.storeIndex < 0 ? -1
            : qMax(def.storeIndex, m_entries.empty() ? 0 : m_entries.back()->storeIndex + 1);
        if (slot > m_store->count() && slot - m_store->count() <= ChannelStore::kMaxChannels)
            m_store->ensureActualChannels(m_store->actualChannelCount() + slot - m_store->count());
        entry->storeIndex = m_store->addVirtualChannel(def.name, def.unit, def.color, slot);
        actualCount = qMax(actualCount, def.actualChannelCount);
        m_entries.push_back(std::move(entry));
        if (!m_entries.back()->error.isEmpty())
            emit channelStateChanged(m_entries.back()->storeIndex, m_entries.back()->error);
    }
    m_store->ensureActualChannels(actualCount);
    updateIdleInterval();
}

void VirtualChannelManager::updateIdleInterval()
{
    // 定时器只负责唤醒；按经过的时间补齐样本，10kHz 不需要每 0.1ms 唤醒 UI。
    m_idleTimer.setInterval(kDefaultIdleMs);
    m_lastIdleTime = double(m_clock.nsecsElapsed()) / 1e9;
    m_idleRemainder = 0.0;
}

QString VirtualChannelManager::code(int storeIndex) const
{
    for (const auto &entry : m_entries) {
        if (entry->storeIndex == storeIndex)
            return entry->code;
    }
    return {};
}

QString VirtualChannelManager::channelError(int storeIndex) const
{
    for (const auto &entry : m_entries) {
        if (entry->storeIndex == storeIndex)
            return entry->error;
    }
    return {};
}

bool VirtualChannelManager::restartChannel(int storeIndex, QString *error)
{
    if (storeIndex < 0 || storeIndex >= m_store->count())
        return false;
    const auto &channel = m_store->channel(storeIndex);
    return updateVirtualChannel(storeIndex, channel.name, channel.unit, channel.color, code(storeIndex), error);
}

bool VirtualChannelManager::removeVirtualChannel(int storeIndex, QString *error)
{
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if ((*it)->storeIndex != storeIndex)
            continue;
        const int definitionIndex = (*it)->definitionIndex;
        m_store->removeVirtualChannel(storeIndex);
        m_entries.erase(it);
        if (definitionIndex >= 0 && definitionIndex < int(m_definitions.size()))
            m_definitions.erase(m_definitions.begin() + definitionIndex);
        for (auto &entry : m_entries) {
            if (entry->definitionIndex > definitionIndex)
                --entry->definitionIndex;
            if (entry->storeIndex > storeIndex)
                --entry->storeIndex;
        }
        updateIdleInterval();
        return true;
    }

    // 还没恢复成真实通道(没有实际设备)时，也可以删定义
    for (auto it = m_definitions.begin(); it != m_definitions.end(); ++it) {
        if (it->storeIndex == storeIndex) {
            m_definitions.erase(it);
            updateIdleInterval();
            return true;
        }
    }
    if (error)
        *error = tr("这个虚拟通道已经不存在");
    return false;
}

bool VirtualChannelManager::updateVirtualChannel(int storeIndex, const QString &name,
                                                 const QString &unit, const QColor &color,
                                                 const QString &code, QString *error)
{
    if (name.trimmed().isEmpty()) {
        if (error)
            *error = tr("通道名不能为空");
        return false;
    }
    Entry *entry = nullptr;
    for (const auto &candidate : m_entries) {
        if (candidate->storeIndex == storeIndex) {
            entry = candidate.get();
            break;
        }
    }
    if (!entry) {
        if (error)
            *error = tr("这个虚拟通道已经不存在");
        return false;
    }

    // 先在新引擎里编译，成功才覆盖旧代码；写错了保留原来的
    Entry replacement;
    QString failure;
    if (!initialize(replacement, code, failure)) {
        if (error)
            *error = failure;
        return false;
    }
    entry->function = QJSValue();
    entry->contextObject = QJSValue();
    entry->engine = std::move(replacement.engine);
    entry->context = replacement.context;
    entry->contextObject = replacement.contextObject;
    entry->function = replacement.function;
    entry->code = code;
    entry->name = name.trimmed();
    entry->sampleRate = replacement.sampleRate;
    entry->error.clear();
    if (entry->definitionIndex >= 0 && entry->definitionIndex < int(m_definitions.size())) {
        Definition &def = m_definitions[size_t(entry->definitionIndex)];
        def.name = name.trimmed();
        def.unit = unit.trimmed();
        def.code = code;
        def.color = color;
    }
    m_store->updateVirtualChannel(storeIndex, name, unit, color);
    emit channelStateChanged(storeIndex, {});
    updateIdleInterval();
    return true;
}

double VirtualChannelManager::evaluateValue(Entry &entry, qint64 frame, double time,
                                            const QHash<QString, float> &values, double rate)
{
    if (!entry.error.isEmpty())
        return kNaN;
    entry.context->setFrame(frame);
    entry.context->setTime(time);
    entry.context->setRate(rate);
    entry.context->setValues(values);
    double value = kNaN;
    const bool ok = m_watchdog->execute(entry.engine.get(), [&] {
        const QJSValue result = entry.function.call({entry.contextObject});
        if (result.isError())
            entry.error = scriptError(result);
        else if (!result.property(QStringLiteral("ok")).toBool()) {
            const QString message = result.property(QStringLiteral("message")).toString();
            const int line = result.property(QStringLiteral("line")).toInt();
            entry.error = line > 0 ? tr("第 %1 行：%2").arg(line).arg(message) : message;
            if (entry.error.isEmpty())
                entry.error = tr("脚本抛出空异常");
        } else
            value = result.property(QStringLiteral("value")).toNumber();
        if (entry.engine->hasError())
            entry.error = scriptError(entry.engine->catchError());
    }, entry.error);
    entry.context->clearValues();
    if (!ok) {
        emit channelStateChanged(entry.storeIndex, entry.error);
        return kNaN;
    }
    return value;
}

void VirtualChannelManager::evaluate(Entry &entry, qint64 frame, double time,
                                     const QHash<QString, float> &values, double rate)
{
    m_store->setSampleAtFrame(entry.storeIndex, frame,
                              float(evaluateValue(entry, frame, time, values, rate)));
}

double VirtualChannelManager::currentTime() const
{
    return m_inputTimestamp >= 0 ? m_inputTimestamp : double(m_clock.nsecsElapsed()) / 1e9;
}

void VirtualChannelManager::processFrames(const QList<QList<float>> &frames)
{
    processFramesAt(frames, currentTime());
}

void VirtualChannelManager::processFramesAt(const QList<QList<float>> &frames, double seconds)
{
    if (frames.isEmpty() || !std::isfinite(seconds) || seconds < 0)
        return;
    if (m_entries.empty())
        materialize();
    if (m_entries.empty())
        return;

    const double span = m_lastActualTime >= 0 ? seconds - m_lastActualTime : 0.0;
    // 首批数据没有时间间隔可测，rate=0 表示未知，不能假装是 1000Hz。
    const double rate = span > 0 ? double(frames.size()) / span : 0.0;
    const double start = span > 0 ? m_lastActualTime : seconds;
    m_lastActualTime = seconds;
    m_lastIdleTime = seconds;
    m_idleRemainder = 0.0;
    const qint64 firstFrame = m_store->totalFrames() - frames.size();

    for (qsizetype fi = 0; fi < frames.size(); ++fi) {
        const QList<float> &row = frames.at(fi);
        QHash<QString, float> values;
        for (int i = 0; i < row.size() && i < m_store->actualChannelCount(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
            values.insert(channel.name, row.at(i));
            values.insert(channel.deviceName, row.at(i));
        }

        const qint64 frame = firstFrame + fi;
        const double time = rate > 0 ? start + double(fi + 1) / rate : seconds;
        m_time = time;
        for (const auto &entry : m_entries)
            evaluate(*entry, frame, time, values, rate);
    }
}

void VirtualChannelManager::onIdle()
{
    if (m_inputTimestamp >= 0)
        return;
    advanceIdleTo(double(m_clock.nsecsElapsed()) / 1e9);
}

void VirtualChannelManager::advanceIdleTo(double seconds)
{
    if (!std::isfinite(seconds) || seconds < m_lastIdleTime)
        return;
    const double previous = m_lastIdleTime;
    m_lastIdleTime = seconds;
    if (m_entries.empty())
        return;
    // 实际数据还在来：虚拟通道已经在 processFrames 里跟每一帧算过了，不再补虚拟帧
    if (m_lastActualTime >= 0 && seconds - m_lastActualTime < kActualIdleSeconds)
        return;
    // 所有通道共享帧号，因此虚拟信号使用各请求采样率中的最大值作为共同时间网格。
    int rate = kMinVirtualRate;
    for (const auto &entry : m_entries)
        rate = qMax(rate, entry->sampleRate);
    const double from = m_lastActualTime >= 0
                            ? qMax(previous, m_lastActualTime + kActualIdleSeconds) : previous;
    const double pending = qMax(0.0, seconds - from) * rate + m_idleRemainder;
    // UI 长时间挂起后最多补一秒，避免一次生成数百万帧让界面继续失去响应。
    const int count = int(qMin(std::floor(pending + 1e-9), double(rate)));
    m_idleRemainder = pending - std::floor(pending + 1e-9);
    const QHash<QString, float> empty;
    for (int i = 0; i < count; ++i) {
        m_time = seconds - (m_idleRemainder + count - 1 - i) / rate;
        const qint64 frame = m_store->totalFrames();
        QHash<int, float> values;
        for (const auto &entry : m_entries) {
            const double value = evaluateValue(*entry, frame, m_time, empty, rate);
            values.insert(entry->storeIndex, float(value));
        }
        m_store->appendVirtualFrame(values);
    }
}
