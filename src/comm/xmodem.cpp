#include "comm/xmodem.h"

#include <QTimer>

XmodemTransfer::XmodemTransfer(Variant variant, int handshakeTimeoutMs, QObject *parent)
    : FileTransfer(parent)
    , m_variant(variant)
    , m_handshakeTimeoutMs(qMax(1, handshakeTimeoutMs))
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, &XmodemTransfer::onTimeout);
}

quint16 XmodemTransfer::crc16(QByteArrayView data)
{
    // 逐位算：每个字节移进来 8 次，最高位是 1 就异或多项式。跟单片机里常见的写法一样
    quint16 crc = 0;
    for (char c : data) {
        crc ^= quint16(quint8(c)) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? quint16((crc << 1) ^ 0x1021) : quint16(crc << 1);
    }
    return crc;
}

void XmodemTransfer::start(const QByteArray &data, const QString &fileName)
{
    m_data = data;
    m_fileName = fileName;
    m_offset = 0;
    m_blockNumber = 1;
    m_retries = 0;
    m_useCrc = true;
    m_lastWasCan = false;
    m_state = State::WaitStart;
    m_active = true;
    emit logMessage(tr("等接收方发 'C'(最多等 %1 秒)").arg(m_handshakeTimeoutMs / 1000.0, 0, 'g', 3));
    armTimer(m_handshakeTimeoutMs);
}

qsizetype XmodemTransfer::feed(QByteArrayView bytes)
{
    // 一次可能来好几个字节(比如 ACK 和 'C' 一起到)，一个个处理。
    // 处理完某个字节传输就结束了(最后的 ACK)，后面的字节不归传输管，返回用掉的个数
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        if (!m_active)
            return i;
        handleByte(bytes[i]);
    }
    return bytes.size();
}

void XmodemTransfer::handleByte(char byte)
{
    // 连着两个 CAN：接收方取消了。只来一个可能是线上的干扰，先记着
    if (byte == CAN) {
        if (m_lastWasCan) {
            m_timer->stop();
            m_state = State::Done;
            finish(Result::Failed, tr("接收方取消了传输"));
            return;
        }
        m_lastWasCan = true;
        return;
    }
    m_lastWasCan = false;

    switch (m_state) {
    case State::WaitStart:
        if (byte == CRC_REQUEST || (byte == NAK && m_variant == Variant::Xmodem)) {
            m_useCrc = byte == CRC_REQUEST;
            // 握手的 'C' 交给了传输协议，不会经过解码器，在这里报一下，命令行照样显示成 ← C
            emit received(m_useCrc ? QStringLiteral("C") : QStringLiteral("NAK"));
            if (!m_useCrc)
                emit logMessage(tr("接收方要累加和校验"));
            if (m_variant == Variant::Ymodem)
                sendHeaderBlock(false);
            else
                sendDataBlock();
        }
        break;  // 别的字节(比如 Bootloader 的提示文字)不管
    case State::WaitHeaderAck:
        if (byte == ACK) {
            m_state = State::WaitDataStart;
            armTimer(m_blockTimeoutMs);
        } else if (byte == NAK) {
            resend();
        }
        break;
    case State::WaitDataStart:
        if (byte == CRC_REQUEST) {
            m_blockNumber = 1;
            if (m_data.isEmpty())
                sendEot();
            else
                sendDataBlock();
        }
        break;
    case State::WaitBlockAck:
        // 这里收到的 'C' 是发第一块之前接收方多发的，排着队才到，不用管
        if (byte == ACK) {
            m_offset += m_blockLength;
            emit progress(m_offset, m_data.size());
            ++m_blockNumber;  // quint8：255 之后自动回到 0，正好是协议要的
            if (m_offset >= m_data.size())
                sendEot();
            else
                sendDataBlock();
        } else if (byte == NAK) {
            resend();
        }
        break;
    case State::WaitEotAck:
        if (byte == ACK) {
            if (m_variant == Variant::Ymodem) {
                m_state = State::WaitFinalStart;
                armTimer(m_blockTimeoutMs);
            } else {
                m_timer->stop();
                m_state = State::Done;
                finish(Result::Success, tr("传完 %1 字节").arg(m_data.size()));
            }
        } else if (byte == NAK) {
            resend();  // YMODEM 的接收方第一个 EOT 一般回 NAK，要再发一次
        }
        break;
    case State::WaitFinalStart:
        if (byte == CRC_REQUEST)
            sendHeaderBlock(true);
        break;
    case State::WaitFinalAck:
        if (byte == ACK) {
            m_timer->stop();
            m_state = State::Done;
            finish(Result::Success, tr("传完 %1 字节").arg(m_data.size()));
        } else if (byte == NAK) {
            resend();
        }
        break;
    case State::Done:
        break;
    }
}

QByteArray XmodemTransfer::buildBlock(quint8 number, QByteArrayView payload, int size, char pad) const
{
    QByteArray body = payload.toByteArray();
    body.append(size - body.size(), pad);

    QByteArray block;
    block.reserve(size + 5);
    block.append(size == 128 ? SOH : STX);
    block.append(char(number));
    block.append(char(255 - number));
    block.append(body);
    if (m_useCrc) {
        const quint16 crc = crc16(body);
        block.append(char(crc >> 8));  // 高字节在前
        block.append(char(crc & 0xFF));
    } else {
        quint8 sum = 0;
        for (char c : std::as_const(body))
            sum += quint8(c);
        block.append(char(sum));
    }
    return block;
}

void XmodemTransfer::sendHeaderBlock(bool last)
{
    // 第 0 块："文件名\0大小(十进制)\0"，最后那个空块表示没有下一个文件了
    QByteArray info;
    if (!last) {
        info = m_fileName.toUtf8();
        info.append('\0');
        info.append(QByteArray::number(m_data.size()));
        info.append('\0');
        emit logMessage(tr("发送文件信息：%1，%2 字节").arg(m_fileName).arg(m_data.size()));
    }
    m_state = last ? State::WaitFinalAck : State::WaitHeaderAck;
    m_retries = 0;
    m_lastSent = buildBlock(0, info, info.size() > 128 ? 1024 : 128, '\0');
    emit sendRequested(m_lastSent);
    armTimer(m_blockTimeoutMs);
}

void XmodemTransfer::sendDataBlock()
{
    // XMODEM 每块 128；XMODEM-1K 每块都是 1024，最后不够也补满(跟 Windows 超级终端一样，
    // 有的 Bootloader 只认 1024 的块)；YMODEM 每块 1024，最后剩不到 128 字节时用 128 的小块，少发点填充
    const qint64 remaining = m_data.size() - m_offset;
    int size = m_variant == Variant::Xmodem ? 128 : 1024;
    if (m_variant == Variant::Ymodem && remaining <= 128)
        size = 128;
    const QByteArrayView payload = QByteArrayView(m_data).sliced(m_offset, qMin<qint64>(size, remaining));
    m_blockLength = payload.size();
    m_state = State::WaitBlockAck;
    m_retries = 0;
    m_lastSent = buildBlock(m_blockNumber, payload, size, PAD);
    emit sendRequested(m_lastSent);
    armTimer(m_blockTimeoutMs);
}

void XmodemTransfer::sendEot()
{
    m_state = State::WaitEotAck;
    m_retries = 0;
    m_lastSent = QByteArray(1, EOT);
    emit sendRequested(m_lastSent);
    armTimer(m_blockTimeoutMs);
}

void XmodemTransfer::resend()
{
    if (++m_retries > kMaxRetries) {
        fail(tr("同一数据块重发 %1 次均未成功(已确认 %2 / %3 字节)").arg(kMaxRetries).arg(m_offset).arg(m_data.size()));
        return;
    }
    emit sendRequested(m_lastSent);
    armTimer(m_blockTimeoutMs);
}

void XmodemTransfer::onTimeout()
{
    switch (m_state) {
    case State::WaitStart:
        fail(tr("等待 %1 秒后接收方仍未发送 'C'。请确认设备已进入接收状态(例如已先发送 f)")
                 .arg(m_handshakeTimeoutMs / 1000.0, 0, 'g', 3));
        break;
    case State::WaitDataStart:
        // 有的接收方 ACK 了第 0 块就直接等数据，不再发 'C'：不等了，直接发第 1 块
        m_blockNumber = 1;
        if (m_data.isEmpty())
            sendEot();
        else
            sendDataBlock();
        break;
    case State::WaitFinalStart:
    case State::WaitFinalAck:
        // 数据都确认收到了，只是结束块没对上。不算失败，记一笔
        m_state = State::Done;
        finish(Result::Success, tr("传完 %1 字节(接收方没回应结束块)").arg(m_data.size()));
        break;
    case State::WaitHeaderAck:
    case State::WaitBlockAck:
    case State::WaitEotAck:
        resend();
        break;
    case State::Done:
        break;
    }
}

void XmodemTransfer::armTimer(int ms)
{
    m_timer->start(ms);
}

void XmodemTransfer::fail(const QString &message)
{
    m_timer->stop();
    m_state = State::Done;
    emit sendRequested(QByteArray(2, CAN));  // 告诉接收方别等了
    finish(Result::Failed, message);
}

void XmodemTransfer::cancel()
{
    if (!m_active)
        return;
    m_timer->stop();
    m_state = State::Done;
    emit sendRequested(QByteArray(2, CAN));
    finish(Result::Cancelled, tr("手动取消，已确认 %1 / %2 字节").arg(m_offset).arg(m_data.size()));
}
