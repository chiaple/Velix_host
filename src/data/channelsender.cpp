#include "data/channelsender.h"

#include <cmath>

#include "data/channelstore.h"
#include "data/commandstore.h"

namespace {
bool prepareCommand(const ChannelSender::Config &config, const CommandStore *commands,
                    Command *command, QString *error)
{
    if (config.commandId.isEmpty()) {
        command->content = config.format;
        command->format = Command::Format::Text;
        command->lineEnding.clear();
    } else {
        const int index = commands ? commands->indexOf(config.commandId) : -1;
        if (index < 0) {
            if (error) *error = QObject::tr("找不到绑定的预设指令，请重新选择");
            return false;
        }
        *command = commands->at(index);
        if (command->format != Command::Format::Text) {
            if (error) *error = QObject::tr("通道值发送目前只支持文本预设指令");
            return false;
        }
    }
    if (!command->content.contains(QStringLiteral("{value}"))) {
        if (error) *error = QObject::tr("发送内容必须包含 {value}，用来填入通道值");
        return false;
    }
    return true;
}
}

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
    Command command;
    if (!prepareCommand(m_config, m_commands, &command, error)) return false;
    command.content.replace(QStringLiteral("{value}"), QString::number(double(value), 'g', 8));
    command.content.replace(QStringLiteral("{name}"), m_config.channelName);
    if (m_config.commandId.isEmpty())
        command.content.replace(QStringLiteral("\\r"), QStringLiteral("\r"))
            .replace(QStringLiteral("\\n"), QStringLiteral("\n"))
            .replace(QStringLiteral("\\t"), QStringLiteral("\t"));
    const QByteArray bytes = command.payload();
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
    Command command;
    if (m_config.intervalMs < 10 || m_config.intervalMs > 60000
        || !prepareCommand(m_config, m_commands, &command, error) || channelIndex(error) < 0) {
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
