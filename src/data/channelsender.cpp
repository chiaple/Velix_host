#include "data/channelsender.h"

#include <cmath>

#include "data/channelstore.h"

ChannelSender::ChannelSender(ChannelStore *store, QObject *parent)
    : QObject(parent), m_store(store)
{
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        QString error;
        if (!sendLatest(m_source, true, &error) && !error.isEmpty()) {
            stop();
            emit failed(error);
        }
    });
}

int ChannelSender::channelIndex(QString *error) const
{
    int found = -1;
    for (int i = 0; i < m_store->count(); ++i) {
        if (m_store->channel(i).name != m_config.channelName) continue;
        if (found >= 0) {
            if (error) *error = tr("有多个名为「%1」的通道，请先改成不同的名字").arg(m_config.channelName);
            return -1;
        }
        found = i;
    }
    if (found < 0 && error) *error = tr("找不到通道「%1」").arg(m_config.channelName);
    return found;
}

bool ChannelSender::sendLatest(DataSource *source, bool requireNew, QString *error)
{
    if (!source || !source->isOpen()) {
        if (error) *error = tr("当前没有可发送的连接");
        return false;
    }
    const int index = channelIndex(error);
    if (index < 0) return false;
    const qint64 newest = m_store->totalFrames() - 1;
    const qint64 oldest = m_store->totalFrames() - m_store->bufferedFrames();
    const qint64 first = requireNew ? qMax(oldest, m_lastScannedFrame + 1) : oldest;
    qint64 frame = -1;
    float value = 0;
    for (qint64 candidate = newest; candidate >= first; --candidate) {
        value = m_store->valueAt(index, candidate);
        if (std::isfinite(value)) { frame = candidate; break; }
    }
    if (requireNew) m_lastScannedFrame = newest;
    if (frame < 0) return false;
    if (!m_config.format.contains(QStringLiteral("{value}"))) {
        if (error) *error = tr("发送模板必须包含 {value}");
        return false;
    }
    QString output = m_config.format;
    output.replace(QStringLiteral("{value}"), QString::number(double(value), 'g', 8));
    output.replace(QStringLiteral("{name}"), m_config.channelName);
    output.replace(QStringLiteral("\\r"), QStringLiteral("\r"));
    output.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
    output.replace(QStringLiteral("\\t"), QStringLiteral("\t"));
    const QByteArray bytes = output.toUtf8();
    if (source->write(bytes) != bytes.size()) {
        if (error) *error = tr("发送通道数据失败，请检查连接或发送格式");
        return false;
    }
    emit sent(bytes);
    return true;
}

bool ChannelSender::start(DataSource *source, QString *error)
{
    if (!source || !source->isOpen()) {
        if (error) *error = tr("请先连接下位机");
        return false;
    }
    if (m_config.intervalMs < 10 || m_config.intervalMs > 60000
        || !m_config.format.contains(QStringLiteral("{value}")) || channelIndex(error) < 0) {
        if (error && error->isEmpty()) *error = tr("发送间隔或模板无效");
        return false;
    }
    stop();
    m_source = source;
    m_lastScannedFrame = -1;
    m_timer.start(m_config.intervalMs);
    emit runningChanged(true);
    return true;
}

bool ChannelSender::sendOnce(DataSource *source, QString *error)
{
    return sendLatest(source, false, error);
}

void ChannelSender::stop()
{
    const bool wasRunning = m_timer.isActive();
    m_timer.stop();
    m_source.clear();
    if (wasRunning) emit runningChanged(false);
}
