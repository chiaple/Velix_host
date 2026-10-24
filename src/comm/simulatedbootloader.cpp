#include "comm/simulatedbootloader.h"

#include <QObject>

#include "comm/xmodem.h"
#include "data/filestore.h"

namespace {

constexpr int kIdleLimitSeconds = 10;  // 这么久没收到东西就退出接收状态

} // namespace

void SimulatedBootloader::begin()
{
    m_receiving = true;
    m_started = false;
    m_ymodem = false;
    m_buffer.clear();
    m_file.clear();
    m_fileName.clear();
    m_fileSize = -1;
    m_expected = 1;
    m_eots = 0;
    m_idleSeconds = 0;
}

QByteArray SimulatedBootloader::poll()
{
    if (!m_receiving)
        return {};
    if (++m_idleSeconds > kIdleLimitSeconds) {
        finish(QObject::tr("%1 秒没收到文件，退出升级模式").arg(kIdleLimitSeconds));
        return {};
    }
    return m_started ? QByteArray() : QByteArray(1, XmodemTransfer::CRC_REQUEST);
}

QByteArray SimulatedBootloader::feed(QByteArrayView bytes)
{
    if (!m_receiving)
        return {};
    m_idleSeconds = 0;
    m_buffer.append(bytes);
    QByteArray reply;

    while (!m_buffer.isEmpty() && m_receiving) {
        const char head = m_buffer.front();
        if (head == XmodemTransfer::CAN) {
            finish(QObject::tr("上位机取消了传输，退出升级模式"));
            break;
        }
        if (head == XmodemTransfer::EOT) {
            m_buffer.remove(0, 1);
            ++m_eots;
            if (!m_ymodem) {
                reply.append(XmodemTransfer::ACK);
                // XMODEM 没有文件大小，去掉末尾补的 0x1A
                while (m_file.endsWith(XmodemTransfer::PAD))
                    m_file.chop(1);
                finish(QString());
            } else if (m_eots == 1) {
                reply.append(XmodemTransfer::NAK);  // YMODEM 的规矩：第一个 EOT 回 NAK
            } else {
                reply.append(XmodemTransfer::ACK);
                reply.append(XmodemTransfer::CRC_REQUEST);  // 要结束块
            }
            continue;
        }
        if (head != XmodemTransfer::SOH && head != XmodemTransfer::STX) {
            m_buffer.remove(0, 1);  // 不认识的字节扔掉
            continue;
        }

        const int size = head == XmodemTransfer::SOH ? 128 : 1024;
        if (m_buffer.size() < 3 + size + 2)
            break;  // 这一块还没收全，等下一批
        const QByteArray block = m_buffer.left(3 + size + 2);
        m_buffer.remove(0, block.size());

        const quint8 number = quint8(block[1]);
        const QByteArray body = block.mid(3, size);
        const quint16 crc = XmodemTransfer::crc16(body);
        if (quint8(block[2]) != quint8(255 - number) || quint8(block[3 + size]) != quint8(crc >> 8)
            || quint8(block[4 + size]) != quint8(crc & 0xFF)) {
            reply.append(XmodemTransfer::NAK);  // 校验不对，要求重发
            continue;
        }

        m_started = true;
        if (number == 0 && m_ymodem && m_eots > 0) {
            // YMODEM 的空结束块：传完了，按文件大小去掉补的 0x1A
            reply.append(XmodemTransfer::ACK);
            if (m_fileSize >= 0)
                m_file.truncate(m_fileSize);
            finish(QString());
            continue;
        }
        if (number == 0 && m_file.isEmpty()) {
            // 第一块是第 0 块：YMODEM，里面是"文件名\0大小\0"(重发的第 0 块也走这里)
            m_ymodem = true;
            m_fileName = QString::fromUtf8(body.constData());
            m_fileSize = body.mid(body.indexOf('\0') + 1).split('\0').first().toLongLong();
            reply.append(XmodemTransfer::ACK);
            reply.append(XmodemTransfer::CRC_REQUEST);
            continue;
        }
        if (number == m_expected) {
            m_file.append(body);
            ++m_expected;
        }
        // 号码是上一块的：对方没收到 ACK 又发了一遍，回 ACK 但不重复收
        reply.append(XmodemTransfer::ACK);
    }
    return reply;
}

void SimulatedBootloader::finish(const QString &report)
{
    m_receiving = false;
    if (!report.isEmpty()) {
        m_report = report;
        return;
    }
    const QString name = m_fileName.isEmpty() ? QObject::tr("(XMODEM 不带文件名)") : m_fileName;
    m_report = QObject::tr("收到文件 %1，%2 字节，CRC32 %3，退出升级模式")
                   .arg(name)
                   .arg(m_file.size())
                   .arg(QStringLiteral("%1").arg(FileEntry::crc32(m_file), 8, 16, QLatin1Char('0')).toUpper());
}

QString SimulatedBootloader::takeReport()
{
    return std::exchange(m_report, QString());
}
