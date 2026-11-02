#include "data/virtualchannelmanager.h"

#include <QJSEngine>

#include <cmath>
#include <limits>

#include "data/channelstore.h"

namespace {
constexpr double kDefaultRate = 1000.0;
constexpr int kIdleIntervalMs = 20;
constexpr int kActualIdleMs = 150;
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
    m_idleTimer.setInterval(kIdleIntervalMs);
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
    entry->context = std::make_unique<VirtualContext>();

    QJSValue contextObject = entry->engine->newQObject(entry->context.get());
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

    entry->storeIndex = m_store->addVirtualChannel(entry->name, unit, color);
    entry->function = function;
    entry->contextObject = contextObject;
    m_entries.push_back(std::move(entry));
    return true;
}

void VirtualChannelManager::clear()
{
    m_entries.clear();
}

double VirtualChannelManager::evaluateValue(Entry &entry, qint64 frame, double time,
                                            const QHash<QString, float> &values)
{
    entry.context->setFrame(frame);
    entry.context->setTime(time);
    entry.context->setRate(kDefaultRate);
    entry.context->setValues(values);
    const QJSValue result = entry.function.call({entry.contextObject});
    entry.context->clearValues();
    if (result.isError())
        return kNaN;
    return result.toNumber();
}

void VirtualChannelManager::evaluate(Entry &entry, qint64 frame, double time,
                                     const QHash<QString, float> &values)
{
    m_store->setSampleAtFrame(entry.storeIndex, frame,
                              float(evaluateValue(entry, frame, time, values)));
}

void VirtualChannelManager::processFrames(const QList<QList<float>> &frames)
{
    if (frames.isEmpty() || m_entries.empty())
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
            evaluate(*entry, frame, time, values);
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
        const double value = evaluateValue(*entry, frame, m_time, empty);
        values.insert(entry->storeIndex, float(value));
    }
    m_store->appendVirtualFrame(values);
}
