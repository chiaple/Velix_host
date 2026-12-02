#include "comm/filetransfer.h"

#include <QFileInfo>
#include <QTimer>

#include "comm/programmer.h"
#include "comm/stm32isp.h"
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
    {TransferOptions::Protocol::Stm32Isp, "stm32isp"},
    {TransferOptions::Protocol::Programmer, "programmer"},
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
    case Protocol::Stm32Isp:
        return QObject::tr("STM32 串口 ISP · 0x%1%2%3%4")
            .arg(address, 8, 16, QLatin1Char('0'))
            .arg(erase ? QObject::tr(" · 擦除") : QString())
            .arg(verify ? QObject::tr(" · 校验") : QString())
            .arg(go ? QObject::tr(" · 运行") : QString());
    case Protocol::Programmer: {
        static const char *const names[] = {"J-Link", "ST-Link", "OpenOCD", "USB DFU"};
        if (tool == Tool::Custom)
            return QObject::tr("外部烧录工具 · %1").arg(QFileInfo(program).fileName());
        return QObject::tr("外部烧录工具 · %1%2").arg(QLatin1String(names[int(tool)]),
                                                     device.isEmpty() ? QString() : QStringLiteral(" · ") + device);
    }
    }
    return QString();
}

QJsonObject TransferOptions::toJson() const
{
    QJsonObject json{{"protocol", protocolName(protocol)}};
    if (protocol == Protocol::Raw) {
        json.insert("chunkSize", chunkSize);
        json.insert("intervalMs", intervalMs);
    } else if (protocol == Protocol::Programmer) {
        json.insert("tool", toolName(tool));
        if (!program.isEmpty()) json.insert("program", program);
        if (!device.isEmpty()) json.insert("device", device);
        if (!interfaceName.isEmpty()) json.insert("interface", interfaceName);
        json.insert("speedKHz", speedKHz);
        if (!arguments.isEmpty()) json.insert("arguments", arguments);
        json.insert("address", QStringLiteral("0x%1").arg(address, 8, 16, QLatin1Char('0')));
        json.insert("erase", erase);
        json.insert("verify", verify);
        json.insert("go", go);
    } else if (protocol == Protocol::Stm32Isp) {
        json.insert("address", QStringLiteral("0x%1").arg(address, 8, 16, QLatin1Char('0')));
        json.insert("erase", erase);
        json.insert("verify", verify);
        json.insert("go", go);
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
        return fail(QObject::tr("传输方式 \"%1\" 不认识，可以用 raw、xmodem、xmodem1k、ymodem、stm32isp、programmer").arg(name));
    options.chunkSize = json.value("chunkSize").toInt(options.chunkSize);
    options.intervalMs = json.value("intervalMs").toInt(options.intervalMs);
    options.handshakeTimeoutMs = json.value("handshakeTimeoutMs").toInt(options.handshakeTimeoutMs);
    if (json.contains("address")) {
        // 地址写成 "0x08000000" 或者数字
        const QJsonValue value = json.value("address");
        bool ok = value.isDouble();
        qulonglong address = ok ? qulonglong(value.toDouble()) : 0;
        if (!ok) {
            QString text = value.toString().trimmed();
            address = text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? text.mid(2).toULongLong(&ok, 16)
                                                                                 : text.toULongLong(&ok, 10);
        }
        if (!ok || address > 0xFFFFFFFFull)
            return fail(QObject::tr("地址 address 应采用 \"0x08000000\" 格式"));
        options.address = quint32(address);
    }
    options.erase = json.value("erase").toBool(options.erase);
    options.verify = json.value("verify").toBool(options.verify);
    options.go = json.value("go").toBool(options.go);
    if (json.contains("tool") && !toolFromName(json.value("tool").toString(), &options.tool))
        return fail(QObject::tr("烧录工具 tool 只能是 jlink、stlink、openocd、dfu、custom"));
    options.program = json.value("program").toString();
    options.device = json.value("device").toString();
    options.interfaceName = json.value("interface").toString();
    options.speedKHz = qBound(1, json.value("speedKHz").toInt(options.speedKHz), 100000);
    options.arguments = json.value("arguments").toString();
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
    case TransferOptions::Protocol::Stm32Isp: {
        Stm32IspTransfer::Options isp;
        isp.address = options.address;
        isp.erase = options.erase;
        isp.verify = options.verify;
        isp.go = options.go;
        isp.syncTimeoutMs = options.handshakeTimeoutMs;
        return new Stm32IspTransfer(isp, parent);
    }
    case TransferOptions::Protocol::Programmer:
        return new ProgrammerTransfer(options, parent);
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
