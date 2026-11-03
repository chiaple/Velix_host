#include "data/virtualchannelmanager.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>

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

void VirtualContext::setValues(const QHash<QString, float> &values)
{
    m_values.clear();
    for (auto it = values.cbegin(); it != values.cend(); ++it)
        m_values.insert(it.key(), double(it.value()));
}

VirtualChannelManager::VirtualChannelManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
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
    entry->engine = std::make_unique<QJSEngine>();
    entry->context = new VirtualContext();
    QJSEngine::setObjectOwnership(entry->context, QJSEngine::JavaScriptOwnership);
    QJSValue contextObject = entry->engine->newQObject(entry->context);
    entry->engine->globalObject().setProperty(QStringLiteral("ctx"), contextObject);
    const QJSValue result = entry->engine->evaluate(code);
    if (result.isError() || entry->engine->hasError()) {
        if (error)
            *error = result.toString();
        return false;
    }
    const QJSValue function = entry->engine->globalObject().property(QStringLiteral("tick"));
    if (!function.isCallable()) {
        if (error)
            *error = tr("代码里必须定义 function tick(ctx)");
        return false;
    }

    // 代码里写 tick.sampleRate = 2000; 可以改虚拟定时器的采样率(Hz)
    const QJSValue rateValue = function.property(QStringLiteral("sampleRate"));
    const bool rateOk = rateValue.isNumber();
    entry->sampleRate = rateOk ? qBound(kMinVirtualRate, rateValue.toInt(), kMaxVirtualRate)
                               : int(kDefaultRate);

    Definition definition;
    definition.name = entry->name;
    definition.unit = unit.trimmed();
    definition.code = code;
    definition.color = color;
    m_definitions.push_back(definition);
    entry->definitionIndex = int(m_definitions.size()) - 1;

    entry->storeIndex = m_store->addVirtualChannel(entry->name, unit, color);
    m_definitions.back().storeIndex = entry->storeIndex;
    entry->function = function;
    entry->contextObject = contextObject;
    entry->code = code;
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
        entry->engine = std::make_unique<QJSEngine>();
        entry->context = new VirtualContext();
        QJSEngine::setObjectOwnership(entry->context, QJSEngine::JavaScriptOwnership);
        QJSValue contextObject = entry->engine->newQObject(entry->context);
        entry->engine->globalObject().setProperty(QStringLiteral("ctx"), contextObject);
        const QJSValue result = entry->engine->evaluate(def.code);
        if (result.isError() || entry->engine->hasError())
            continue;
        const QJSValue function = entry->engine->globalObject().property(QStringLiteral("tick"));
        if (!function.isCallable())
            continue;
        const QJSValue rateValue = function.property(QStringLiteral("sampleRate"));
        entry->sampleRate = rateValue.isNumber()
                                ? qBound(kMinVirtualRate, rateValue.toInt(), kMaxVirtualRate)
                                : int(kDefaultRate);
        entry->function = function;
        entry->contextObject = contextObject;
        entry->code = def.code;
        // 先补齐这个虚拟通道之前的实际槽位，再恢复它；不需要硬件已连接。
        const int slot = def.storeIndex < 0 ? -1
            : qMax(def.storeIndex, m_entries.empty() ? 0 : m_entries.back()->storeIndex + 1);
        if (slot > m_store->count() && slot - m_store->count() <= ChannelStore::kMaxChannels)
            m_store->ensureActualChannels(m_store->actualChannelCount() + slot - m_store->count());
        entry->storeIndex = m_store->addVirtualChannel(def.name, def.unit, def.color, slot);
        actualCount = qMax(actualCount, def.actualChannelCount);
        m_entries.push_back(std::move(entry));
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
    auto engine = std::make_unique<QJSEngine>();
    auto *context = new VirtualContext();
    QJSEngine::setObjectOwnership(context, QJSEngine::JavaScriptOwnership);
    QJSValue contextObject = engine->newQObject(context);
    engine->globalObject().setProperty(QStringLiteral("ctx"), contextObject);
    const QJSValue result = engine->evaluate(code);
    if (result.isError() || engine->hasError()) {
        if (error)
            *error = result.toString();
        return false;
    }
    const QJSValue function = engine->globalObject().property(QStringLiteral("tick"));
    if (!function.isCallable()) {
        if (error)
            *error = tr("代码里必须定义 function tick(ctx)");
        return false;
    }

    const QJSValue rateValue = function.property(QStringLiteral("sampleRate"));
    const bool rateOk = rateValue.isNumber();
    entry->engine = std::move(engine);
    entry->context = context;
    entry->contextObject = contextObject;
    entry->function = function;
    entry->code = code;
    entry->name = name.trimmed();
    entry->sampleRate = rateOk ? qBound(kMinVirtualRate, rateValue.toInt(), kMaxVirtualRate)
                               : int(kDefaultRate);
    if (entry->definitionIndex >= 0 && entry->definitionIndex < int(m_definitions.size())) {
        Definition &def = m_definitions[size_t(entry->definitionIndex)];
        def.name = name.trimmed();
        def.unit = unit.trimmed();
        def.code = code;
        def.color = color;
    }
    m_store->updateVirtualChannel(storeIndex, name, unit, color);
    updateIdleInterval();
    return true;
}

double VirtualChannelManager::evaluateValue(Entry &entry, qint64 frame, double time,
                                            const QHash<QString, float> &values, double rate)
{
    entry.context->setFrame(frame);
    entry.context->setTime(time);
    entry.context->setRate(rate);
    entry.context->setValues(values);
    const QJSValue result = entry.function.call({entry.contextObject});
    entry.context->clearValues();
    if (result.isError())
        return kNaN;
    return result.toNumber();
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
