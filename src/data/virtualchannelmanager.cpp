#include "data/virtualchannelmanager.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>

#include <cmath>
#include <limits>

#include "data/channelstore.h"

namespace {
constexpr double kDefaultRate = 1000.0;
constexpr int kDefaultIdleMs = 20;
constexpr int kActualIdleMs = 150;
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
    m_idleClock.start();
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
    updateIdleInterval();
}

bool VirtualChannelManager::hasActualChannels() const
{
    for (int i = 0; i < m_store->count(); ++i) {
        if (!m_store->channel(i).virtualChannel)
            return true;
    }
    return false;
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
    }

    QJsonArray array;
    for (const Definition &def : defs) {
        array.append(QJsonObject{{QStringLiteral("name"), def.name},
                                 {QStringLiteral("unit"), def.unit},
                                 {QStringLiteral("color"), def.color.name()},
                                 {QStringLiteral("code"), def.code}});
    }
    return array;
}

void VirtualChannelManager::setDefinitions(const QJsonArray &definitions)
{
    clearLiveChannels();
    m_definitions.clear();
    for (const QJsonValue &value : definitions) {
        const QJsonObject object = value.toObject();
        Definition def;
        def.name = object.value(QStringLiteral("name")).toString().trimmed();
        def.unit = object.value(QStringLiteral("unit")).toString();
        def.code = object.value(QStringLiteral("code")).toString();
        def.color = QColor(object.value(QStringLiteral("color")).toString());
        if (!def.name.isEmpty() && !def.code.isEmpty())
            m_definitions.push_back(def);
    }
    if (hasActualChannels())
        materialize();
}

void VirtualChannelManager::materialize()
{
    if (!m_entries.empty() || m_definitions.empty() || !hasActualChannels())
        return;
    for (size_t di = 0; di < m_definitions.size(); ++di) {
        const Definition &def = m_definitions[di];
        auto entry = std::make_unique<Entry>();
        entry->definitionIndex = int(di);
        entry->name = def.name;
        entry->engine = std::make_unique<QJSEngine>();
        entry->context = new VirtualContext();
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
        entry->storeIndex = m_store->addVirtualChannel(def.name, def.unit, def.color);
        m_entries.push_back(std::move(entry));
    }
    updateIdleInterval();
}

void VirtualChannelManager::updateIdleInterval()
{
    int maxRate = 0;
    for (const auto &entry : m_entries)
        maxRate = qMax(maxRate, entry->sampleRate);
    if (maxRate <= 0) {
        m_idleTimer.setInterval(kDefaultIdleMs);
        return;
    }
    m_idleTimer.setInterval(qMax(1, 1000 / maxRate));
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

void VirtualChannelManager::processFrames(const QList<QList<float>> &frames)
{
    if (frames.isEmpty())
        return;
    if (m_entries.empty())
        materialize();
    if (m_entries.empty())
        return;

    m_lastActual.restart();
    const qint64 firstFrame = m_store->totalFrames() - frames.size();

    for (qsizetype fi = 0; fi < frames.size(); ++fi) {
        const QList<float> &row = frames.at(fi);
        QHash<QString, float> values;
        for (int i = 0; i < row.size() && i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (channel.virtualChannel)
                continue;
            values.insert(channel.name, row.at(i));
            values.insert(channel.deviceName, row.at(i));
        }

        const qint64 frame = firstFrame + fi;
        const double time = double(frame) / kDefaultRate;
        m_time = time;
        for (const auto &entry : m_entries)
            evaluate(*entry, frame, time, values, kDefaultRate);
    }
}

void VirtualChannelManager::onIdle()
{
    if (m_entries.empty())
        return;
    // 实际数据还在来：虚拟通道已经在 processFrames 里跟每一帧算过了，不再补虚拟帧
    if (m_lastActual.isValid() && m_lastActual.elapsed() < kActualIdleMs)
        return;

    const qint64 elapsed = m_idleClock.restart();
    m_time += double(elapsed) / 1000.0;
    const qint64 frame = m_store->totalFrames();

    QHash<int, float> values;
    const QHash<QString, float> empty;
    for (const auto &entry : m_entries) {
        const double value = evaluateValue(*entry, frame, m_time, empty, entry->sampleRate);
        values.insert(entry->storeIndex, float(value));
    }
    m_store->appendVirtualFrame(values);
}
