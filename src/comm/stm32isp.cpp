#include "comm/stm32isp.h"

#include <QTimer>

#include <initializer_list>

namespace {
QByteArray bytes(std::initializer_list<char> list)
{
    return QByteArray(list.begin(), qsizetype(list.size()));
}
} // namespace

Stm32IspTransfer::Stm32IspTransfer(const Options &options, QObject *parent)
    : FileTransfer(parent), m_options(options), m_timer(new QTimer(this)), m_syncTimer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, [this] {
        fail(tr("等「%1」的应答超时").arg(m_what));
    });
    // 芯片没回 0x7F 时隔一会儿再发一次(刚复位、波特率还没识别出来)
    m_syncTimer->setInterval(500);
    connect(m_syncTimer, &QTimer::timeout, this, [this] {
        if (m_expect == Expect::Ack && m_what == tr("同步(0x7F)"))
            send(QByteArray(1, 0x7F));
    });
}

QByteArray Stm32IspTransfer::withXor(QByteArray bytes)
{
    char x = 0;
    for (char c : std::as_const(bytes))
        x ^= c;
    bytes.append(x);
    return bytes;
}

void Stm32IspTransfer::send(const QByteArray &bytes)
{
    emit sendRequested(bytes);
}

void Stm32IspTransfer::start(const QByteArray &data, const QString &fileName)
{
    Q_UNUSED(fileName)
    m_active = true;
    m_data = data;
    // 一次写的字节数要是 4 的倍数：最后补 0xFF(擦过的 Flash 本来就是 FF)
    while (m_data.size() % 4 != 0)
        m_data.append(char(0xFF));
    m_offset = 0;
    emit logMessage(tr("STM32 串口 ISP：%1 字节写到 0x%2%3%4%5(串口要 8E1：偶校验)")
                        .arg(data.size())
                        .arg(m_options.address, 8, 16, QLatin1Char('0'))
                        .arg(m_options.erase ? tr("，先整片擦除") : QString())
                        .arg(m_options.verify ? tr("，写完校验") : QString())
                        .arg(m_options.go ? tr("，最后运行") : QString()));
    sync();
}

void Stm32IspTransfer::sync()
{
    send(QByteArray(1, 0x7F));
    expectAck([this] { afterSync(); }, tr("同步(0x7F)"), m_options.syncTimeoutMs);
    m_syncTimer->start();
}

void Stm32IspTransfer::expectAck(const std::function<void()> &then, const QString &what, int timeoutMs)
{
    m_expect = Expect::Ack;
    m_then = then;
    m_what = what;
    m_timer->start(timeoutMs > 0 ? timeoutMs : m_stepTimeoutMs);
}

void Stm32IspTransfer::command(quint8 code, const std::function<void()> &then, const QString &what)
{
    send(bytes({char(code), char(~code)}));
    expectAck(then, what);
}

void Stm32IspTransfer::sendAddress(quint32 address, const std::function<void()> &then, const QString &what)
{
    send(withXor(bytes({char(address >> 24), char(address >> 16), char(address >> 8), char(address)})));
    expectAck(then, what);
}

void Stm32IspTransfer::afterSync()
{
    m_syncTimer->stop();
    emit received(QStringLiteral("ACK"));
    // GET：看支持哪种擦除
    send(bytes({char(0x00), char(0xFF)}));
    m_expect = Expect::Ack;
    m_what = tr("GET");
    m_then = [this] {
        m_expect = Expect::GetReply;
        m_reply.clear();
        m_timer->start(m_stepTimeoutMs);
    };
    m_timer->start(m_stepTimeoutMs);
}

void Stm32IspTransfer::erase()
{
    if (!m_options.erase) {
        writeNext();
        return;
    }
    emit logMessage(tr("整片擦除…"));
    if (m_extendedErase) {
        command(0x44, [this] {
            send(bytes({char(0xFF), char(0xFF), char(0x00)}));
            expectAck([this] { writeNext(); }, tr("整片擦除"), m_eraseTimeoutMs);
        }, tr("擦除命令(0x44)"));
    } else {
        command(0x43, [this] {
            send(bytes({char(0xFF), char(0x00)}));
            expectAck([this] { writeNext(); }, tr("整片擦除"), m_eraseTimeoutMs);
        }, tr("擦除命令(0x43)"));
    }
}

void Stm32IspTransfer::writeNext()
{
    if (m_offset >= m_data.size()) {
        m_offset = 0;
        if (m_options.verify) {
            emit logMessage(tr("写完了，读回来校验…"));
            verifyNext();
        } else {
            go();
        }
        return;
    }
    const QByteArray chunk = m_data.mid(m_offset, kBlock);
    const quint32 address = m_options.address + quint32(m_offset);
    command(0x31, [this, chunk, address] {
        sendAddress(address, [this, chunk, address] {
            QByteArray packet(1, char(chunk.size() - 1));
            packet.append(chunk);
            send(withXor(packet));
            expectAck([this, chunk] {
                m_offset += chunk.size();
                emit progress(m_offset, m_data.size());
                writeNext();
            }, tr("写 0x%1").arg(address, 8, 16, QLatin1Char('0')));
        }, tr("写地址 0x%1").arg(address, 8, 16, QLatin1Char('0')));
    }, tr("写命令(0x31)"));
}

void Stm32IspTransfer::verifyNext()
{
    if (m_offset >= m_data.size()) {
        go();
        return;
    }
    const int length = int(qMin<qint64>(kBlock, m_data.size() - m_offset));
    const quint32 address = m_options.address + quint32(m_offset);
    command(0x11, [this, length, address] {
        sendAddress(address, [this, length] {
            send(bytes({char(length - 1), char(~(length - 1))}));
            expectAck([this, length] {
                m_expect = Expect::ReadData;
                m_readLength = length;
                m_reply.clear();
                m_timer->start(m_stepTimeoutMs);
            }, tr("读长度"));
        }, tr("读地址 0x%1").arg(address, 8, 16, QLatin1Char('0')));
    }, tr("读命令(0x11)"));
}

void Stm32IspTransfer::go()
{
    if (!m_options.go) {
        m_timer->stop();
        m_expect = Expect::Nothing;
        finish(Result::Success, m_options.verify ? tr("写入并校验了 %1 字节").arg(m_data.size())
                                                 : tr("写入了 %1 字节").arg(m_data.size()));
        return;
    }
    command(0x21, [this] {
        sendAddress(m_options.address, [this] {
            m_timer->stop();
            m_expect = Expect::Nothing;
            finish(Result::Success, tr("写入%1 %2 字节，已从 0x%3 开始运行")
                                        .arg(m_options.verify ? tr("并校验了") : QString())
                                        .arg(m_data.size())
                                        .arg(m_options.address, 8, 16, QLatin1Char('0')));
        }, tr("运行地址"));
    }, tr("运行命令(0x21)"));
}

qsizetype Stm32IspTransfer::feed(QByteArrayView bytes)
{
    qsizetype used = 0;
    for (char byte : bytes) {
        if (!m_active)
            break;
        ++used;
        switch (m_expect) {
        case Expect::Nothing:
            break;
        case Expect::Ack:
            if (byte == ACK) {
                m_timer->stop();
                m_expect = Expect::Nothing;
                const auto then = m_then;
                then();
            } else if (byte == NACK) {
                // 已经同步过的芯片对 0x7F 回 NACK：当成同步好了
                if (m_what == tr("同步(0x7F)")) {
                    m_timer->stop();
                    m_expect = Expect::Nothing;
                    afterSync();
                } else {
                    fail(tr("「%1」芯片回了 NACK(不支持，或者读写保护开着)").arg(m_what));
                }
            }
            break;
        case Expect::GetReply:
            // N、版本、N 个命令字节，最后 ACK
            m_reply.append(byte);
            if (m_reply.size() >= 2 && m_reply.size() == quint8(m_reply.at(0)) + 3) {
                m_timer->stop();
                m_expect = Expect::Nothing;
                if (m_reply.back() != ACK) {
                    fail(tr("GET 的回复不对"));
                    break;
                }
                const QByteArray commands = m_reply.mid(2, quint8(m_reply.at(0)));
                m_extendedErase = !commands.contains(char(0x43)) || commands.contains(char(0x44));
                emit logMessage(tr("Bootloader 版本 %1.%2").arg(quint8(m_reply.at(1)) >> 4).arg(quint8(m_reply.at(1)) & 0xF));
                erase();
            }
            break;
        case Expect::ReadData:
            m_reply.append(byte);
            if (m_reply.size() == m_readLength) {
                m_timer->stop();
                m_expect = Expect::Nothing;
                if (m_reply != m_data.mid(m_offset, m_readLength)) {
                    fail(tr("校验不对：0x%1 开始的 %2 字节读回来跟文件不一样")
                             .arg(m_options.address + quint32(m_offset), 8, 16, QLatin1Char('0'))
                             .arg(m_readLength));
                    break;
                }
                m_offset += m_readLength;
                verifyNext();
            }
            break;
        }
    }
    return used;
}

void Stm32IspTransfer::fail(const QString &message)
{
    m_timer->stop();
    m_syncTimer->stop();
    m_expect = Expect::Nothing;
    finish(Result::Failed, message);
}

void Stm32IspTransfer::cancel()
{
    if (!m_active)
        return;
    m_timer->stop();
    m_syncTimer->stop();
    m_expect = Expect::Nothing;
    finish(Result::Cancelled, tr("已取消"));
}
