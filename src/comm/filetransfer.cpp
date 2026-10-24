#include "comm/filetransfer.h"

#include <QTimer>

#include "comm/xmodem.h"

namespace {

struct ProtocolItem
{
    TransferOptions::Protocol protocol;
    const char *name;
};

constexpr ProtocolItem kProtocols[] = {
    {TransferOptions::Protocol::Raw, "raw"},
    {TransferOptions::Protocol::Xmodem, "xmodem"},
    {TransferOptions::Protocol::Xmodem1K, "xmodem1k"},
    {TransferOptions::Protocol::Ymodem, "ymodem"},
};

} // namespace

QString TransferOptions::protocolName(Protocol protocol)
{
    for (const ProtocolItem &item : kProtocols) {
        if (item.protocol == protocol)
            return QLatin1String(item.name);
    }
    return QString();
}

bool TransferOptions::protocolFromName(const QString &name, Protocol *protocol)
{
    for (const ProtocolItem &item : kProtocols) {
        if (name == QLatin1String(item.name)) {
            *protocol = item.protocol;
            return true;
        }
    }
    return false;
}

QString TransferOptions::describe() const
{
    switch (protocol) {
    case Protocol::Raw:
        return QObject::tr("原样发送 · 每块 %1 字节 · 间隔 %2 ms").arg(chunkSize).arg(intervalMs);
    case Protocol::Xmodem: return QStringLiteral("XMODEM");
    case Protocol::Xmodem1K: return QStringLiteral("XMODEM-1K");
    case Protocol::Ymodem: return QStringLiteral("YMODEM");
    }
    return QString();
}

QJsonObject TransferOptions::toJson() const
{
    QJsonObject json{{"protocol", protocolName(protocol)}};
    if (protocol == Protocol::Raw) {
        json.insert("chunkSize", chunkSize);
        json.insert("intervalMs", intervalMs);
    } else {
        json.insert("handshakeTimeoutMs", handshakeTimeoutMs);
    }
    return json;
}

bool TransferOptions::fromJson(const QJsonObject &json, TransferOptions &out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    TransferOptions options;
    const QString name = json.value("protocol").toString(QStringLiteral("ymodem"));
    if (!protocolFromName(name, &options.protocol))
        return fail(QObject::tr("传输方式 \"%1\" 不认识，可以用 raw、xmodem、xmodem1k、ymodem").arg(name));
    options.chunkSize = json.value("chunkSize").toInt(options.chunkSize);
    options.intervalMs = json.value("intervalMs").toInt(options.intervalMs);
    options.handshakeTimeoutMs = json.value("handshakeTimeoutMs").toInt(options.handshakeTimeoutMs);
    if (options.chunkSize < 1)
        return fail(QObject::tr("每块字节数 chunkSize 要大于 0"));
    if (options.intervalMs < 0)
        return fail(QObject::tr("间隔 intervalMs 不能是负数"));
    if (options.handshakeTimeoutMs < 1)
        return fail(QObject::tr("等待接收方的时间 handshakeTimeoutMs 要大于 0"));
    out = options;
    return true;
}

FileTransfer::FileTransfer(QObject *parent)
    : QObject(parent)
{
}

FileTransfer *FileTransfer::create(const TransferOptions &options, QObject *parent)
{
    switch (options.protocol) {
    case TransferOptions::Protocol::Raw:
        return new RawTransfer(options.chunkSize, options.intervalMs, parent);
    case TransferOptions::Protocol::Xmodem:
        return new XmodemTransfer(XmodemTransfer::Variant::Xmodem, options.handshakeTimeoutMs, parent);
    case TransferOptions::Protocol::Xmodem1K:
        return new XmodemTransfer(XmodemTransfer::Variant::Xmodem1K, options.handshakeTimeoutMs, parent);
    case TransferOptions::Protocol::Ymodem:
        return new XmodemTransfer(XmodemTransfer::Variant::Ymodem, options.handshakeTimeoutMs, parent);
    }
    return nullptr;
}

qsizetype FileTransfer::feed(QByteArrayView bytes)
{
    // 原样发送不看接收方回什么：一个都不用，设备这时打印的文字照常交给解码器、显示在命令行
    Q_UNUSED(bytes)
    return 0;
}

QString FileTransfer::resultText(Result result)
{
    switch (result) {
    case Result::Success: return tr("成功");
    case Result::Failed: return tr("失败");
    case Result::Cancelled: return tr("已取消");
    }
    return QString();
}

void FileTransfer::finish(Result result, const QString &message)
{
    if (!m_active)
        return;
    m_active = false;
    emit finished(result, message);
}

RawTransfer::RawTransfer(int chunkSize, int intervalMs, QObject *parent)
    : FileTransfer(parent)
    , m_chunkSize(qMax(1, chunkSize))
    , m_timer(new QTimer(this))
{
    m_timer->setInterval(qMax(0, intervalMs));
    connect(m_timer, &QTimer::timeout, this, &RawTransfer::sendNext);
}

void RawTransfer::start(const QByteArray &data, const QString &fileName)
{
    Q_UNUSED(fileName)
    m_data = data;
    m_offset = 0;
    m_active = true;
    emit logMessage(tr("原样发送 %1 字节，每块 %2 字节").arg(data.size()).arg(m_chunkSize));
    // 用定时器一块块发，哪怕间隔是 0：每块之间回到事件循环，界面不会卡、进度条能动
    m_timer->start();
}

void RawTransfer::sendNext()
{
    if (!m_active) {
        m_timer->stop();
        return;
    }
    const QByteArray chunk = m_data.mid(m_offset, m_chunkSize);
    m_offset += chunk.size();
    emit sendRequested(chunk);
    emit progress(m_offset, m_data.size());
    if (m_offset >= m_data.size()) {
        m_timer->stop();
        finish(Result::Success, tr("发完 %1 字节").arg(m_data.size()));
    }
}

void RawTransfer::cancel()
{
    m_timer->stop();
    finish(Result::Cancelled, tr("手动取消，已发 %1 / %2 字节").arg(m_offset).arg(m_data.size()));
}
