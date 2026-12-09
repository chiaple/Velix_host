#include "data/channelsender.h"

#include <cmath>

#include "data/channelstore.h"
#include "data/commandstore.h"
#include "data/hexvalue.h"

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
        // 十六进制指令：${value:i16le} 这种按类型编成字节(见 HexValue)
        if (command->format == Command::Format::Hex) {
            if (!command->hasPlaceholder(QStringLiteral("value"))) {
                if (error) *error = QObject::tr("十六进制指令中须包含 ${value:类型}，例如 AA 55 ${value:i16le}，用于填入通道值");
                return false;
            }
            return HexValue::check(command->content, error);
        }
        if (command->format == Command::Format::Modbus) {
            if (!command->hasPlaceholder(QStringLiteral("value"))) {
                if (error) *error = QObject::tr("Modbus 指令中须包含 ${value}，例如 W06 40101 ${value}，用于填入通道值");
                return false;
            }
            return true;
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
    if (isEchoChannelName(m_config.channelName)) {
        if (error) *error = tr("「%1」记录的是已发送的值，不能再用于发送，请选择原始通道").arg(m_config.channelName);
        return -1;
    }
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

QString ChannelSender::echoChannelName() const
{
    return m_echoLabel.isEmpty() ? tr("%1 · 已发送").arg(m_config.channelName)
                                 : tr("%1 · %2 · 已发送").arg(m_config.channelName, m_echoLabel);
}

void ChannelSender::setEchoLabel(const QString &label)
{
    const QString oldName = echoChannelName();
    m_echoLabel = label;
    const QString newName = echoChannelName();
    if (oldName == newName) return;
    for (int i = 0; i < m_store->count(); ++i) {
        const auto &channel = m_store->channel(i);
        if (channel.virtualChannel && channel.name == oldName) {
            m_store->updateVirtualChannel(i, newName, channel.unit, channel.color);
            return;
        }
    }
}

void ChannelSender::removeEchoChannel()
{
    const int index = echoIndex(false);
    if (index >= 0)
        m_store->removeVirtualChannel(index);  // 控件里绑的编号跟着挪
    m_echoFilledUpTo = -1;
}

bool ChannelSender::isEchoChannelName(const QString &name)
{
    return name.endsWith(tr(" · 已发送"));
}

int ChannelSender::echoIndex(bool create)
{
    // 按名字找：换数据源时数据中心会整个清空，记编号的话会指错；通道很少，每次找一遍很快
    const QString name = echoChannelName();
    for (int i = 0; i < m_store->count(); ++i) {
        const ChannelStore::Channel &channel = m_store->channel(i);
        if (channel.virtualChannel && channel.name == name)
            return i;
    }
    if (!create)
        return -1;
    QString unit;
    QColor color;
    QString ignored;
    const int source = channelIndex(&ignored);
    if (source >= 0) {
        unit = m_store->channel(source).unit;
        color = m_store->channel(source).color.lighter(140);  // 跟原通道同色系，浅一点，放在一起分得清
    }
    return m_store->addVirtualChannel(name, unit, color);
}

void ChannelSender::writeEcho(qint64 from, qint64 to, float value)
{
    const int index = echoIndex(false);
    if (index < 0)
        return;
    for (qint64 frame = from; frame <= to; ++frame)
        m_store->setSampleAtFrame(index, frame, value);
    m_echoFilledUpTo = qMax(m_echoFilledUpTo, to);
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
    for (qint64 candidate = newest; candidate >= first; --candidate) {
        if (std::isfinite(m_store->valueAt(index, candidate))) { frame = candidate; break; }
    }
    if (requireNew) m_lastScannedFrame = newest;
    if (frame < 0) return false;
    if (!sendFrame(source, frame, error)) return false;
    // 下位机是现在(最新一帧)才收到的：从取值那帧到最新一帧都记成新值
    writeEcho(frame, newest, m_held);
    return true;
}

bool ChannelSender::sendFrame(DataSource *source, qint64 frame, QString *error)
{
    if (!source || !source->isOpen()) {
        if (error) *error = tr("当前没有可发送的连接");
        return false;
    }
    const int index = channelIndex(error);
    if (index < 0) return false;
    const float value = m_store->valueAt(index, frame);
    if (!std::isfinite(value)) return false;
    Command command;
    if (!prepareCommand(m_config, m_commands, &command, error)) return false;
    if (command.format == Command::Format::Hex) {
        if (!command.fill(QStringLiteral("value"), double(value), QString(), error)) return false;
    } else if (command.format == Command::Format::Modbus) {
        command.fill(QStringLiteral("value"), double(value), QString::number(double(value), 'g', 8));
    } else {
        command.content.replace(QStringLiteral("{value}"), QString::number(double(value), 'g', 8));
        command.content.replace(QStringLiteral("{name}"), m_config.channelName);
    }
    if (m_config.commandId.isEmpty())
        command.content.replace(QStringLiteral("\\r"), QStringLiteral("\r"))
            .replace(QStringLiteral("\\n"), QStringLiteral("\n"))
            .replace(QStringLiteral("\\t"), QStringLiteral("\t"));
    const QByteArray bytes = command.payload();
    if (source->write(bytes) != bytes.size()) {
        if (error) *error = tr("发送通道数据失败，请检查连接或发送格式");
        return false;
    }
    m_hasHeld = true;
    m_held = value;
    writeEcho(frame, frame, value);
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
    if ((m_config.mode == Config::Mode::Interval && (m_config.intervalMs < 10 || m_config.intervalMs > 60000))
        || !prepareCommand(m_config, m_commands, &command, error) || channelIndex(error) < 0) {
        if (error && error->isEmpty()) *error = tr("发送间隔或模板无效");
        return false;
    }
    stop();
    echoIndex(true);  // 「已发送」通道：开始就建好，方便先把它加到波形里
    m_source = source;
    // 两种方式都只发启动以后来的点：启动前缓冲区里的旧值不发(设备早停了的话会发一个过时的值)
    m_lastScannedFrame = m_store->totalFrames() - 1;
    m_echoFilledUpTo = m_lastScannedFrame;  // 从现在开始记，之前的帧留空
    m_running = true;
    if (m_config.mode == Config::Mode::Interval)
        m_timer.start(m_config.intervalMs);
    emit runningChanged(true);
    return true;
}

bool ChannelSender::sendOnce(DataSource *source, QString *error)
{
    echoIndex(true);
    // 只发一次：在「已发送」通道里记那一帧(到最新一帧)，之后不再往后记
    const bool ok = sendLatest(source, false, error);
    if (!m_running)
        m_hasHeld = false;
    return ok;
}

void ChannelSender::stop()
{
    const bool wasRunning = m_running;
    m_running = false;
    m_hasHeld = false;  // 停了：「已发送」通道不再往后记
    m_timer.stop();
    m_source.clear();
    if (wasRunning) emit runningChanged(false);
}

void ChannelSender::onFramesReady(qint64 firstFrame, int count)
{
    if (!m_running || count <= 0) return;
    // 清空数据后帧号会从零开始，不能拿上一次连接的帧号过滤新数据。
    if (firstFrame == 0 && m_lastScannedFrame >= 0) {
        m_lastScannedFrame = -1;
        m_echoFilledUpTo = -1;
    }
    const qint64 lastFrame = firstFrame + count - 1;
    if (m_config.mode == Config::Mode::FollowData) {
        const qint64 firstNew = qMax(firstFrame, m_lastScannedFrame + 1);
        for (qint64 frame = firstNew; frame <= lastFrame; ++frame) {
            QString error;
            const bool sentNow = sendFrame(m_source, frame, &error);
            if (!sentNow && !error.isEmpty()) {
                stop();
                emit failed(error);
                return;
            }
            if (!sentNow && m_hasHeld)  // 这一帧没值没发：下位机还保持着上一个
                writeEcho(frame, frame, m_held);
        }
        m_lastScannedFrame = lastFrame;
        return;
    }
    // 手动间隔：两次发送之间，「已发送」通道一直记着上一次发的值
    if (m_hasHeld && lastFrame > m_echoFilledUpTo)
        writeEcho(qMax(firstFrame, m_echoFilledUpTo + 1), lastFrame, m_held);
}
