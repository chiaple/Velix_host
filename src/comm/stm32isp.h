#pragma once

#include <QByteArray>
#include <QList>

#include <functional>

#include "comm/filetransfer.h"

// STM32 自带的串口 Bootloader(系统存储器里的那个，BOOT0 拉高复位进去；协议见 ST 的 AN3155)。
// 芯片里不用先烧自己的 Bootloader，出厂就有。串口要设成 8 位数据、偶校验(8E1)，波特率 1200 ~ 115200 自动识别。
//
//   0x7F → ACK(自动识别波特率)
//   GET(00 FF)→ 支持哪些命令(看擦除用 0x44 扩展擦除还是 0x43 老擦除)
//   擦除：44 BB → FF FF 00(全片)；老芯片 43 BC → FF 00
//   写：31 CE → 地址 4 字节(高字节在前)+ 异或 → 长度-1、最多 256 字节数据、异或，每次都等 ACK
//   校验(可选)：11 EE → 地址 + 异或 → 长度-1 和取反 → 读回来比
//   运行(可选)：21 DE → 地址 + 异或
// 任何一步回 NACK(0x1F)或者超时都按失败结束，说清楚是哪一步
class Stm32IspTransfer : public FileTransfer
{
    Q_OBJECT

public:
    struct Options
    {
        quint32 address = 0x08000000;  // 写到哪(一般是 Flash 开头)
        bool erase = true;             // 写之前整片擦除
        bool verify = true;            // 写完读回来比
        bool go = true;                // 最后从 address 开始运行
        int syncTimeoutMs = 10000;     // 等芯片应答 0x7F 最多等多久(BOOT0 没拉高时一直不回)
    };

    explicit Stm32IspTransfer(const Options &options, QObject *parent = nullptr);

    void start(const QByteArray &data, const QString &fileName) override;
    qsizetype feed(QByteArrayView bytes) override;
    void cancel() override;

    void setStepTimeout(int ms) { m_stepTimeoutMs = ms; }    // 普通一步等多久(默认 2 秒)
    void setEraseTimeout(int ms) { m_eraseTimeoutMs = ms; }  // 全片擦除等多久(默认 60 秒)

    static constexpr char ACK = 0x79;
    static constexpr char NACK = 0x1F;
    static constexpr int kBlock = 256;

private:
    enum class Expect { Nothing, Ack, GetReply, ReadData };

    void send(const QByteArray &bytes);
    void command(quint8 code, const std::function<void()> &then, const QString &what);
    void expectAck(const std::function<void()> &then, const QString &what, int timeoutMs = 0);
    void sendAddress(quint32 address, const std::function<void()> &then, const QString &what);
    void afterSync();
    void erase();
    void writeNext();
    void verifyNext();
    void go();
    void sync();
    void fail(const QString &message);
    static QByteArray withXor(QByteArray bytes);

    Options m_options;
    QTimer *m_timer;
    QTimer *m_syncTimer;
    QByteArray m_data;
    qint64 m_offset = 0;
    Expect m_expect = Expect::Nothing;
    QString m_what;               // 现在在等哪一步(出错时说)
    std::function<void()> m_then;  // 等到 ACK 之后做什么
    QByteArray m_reply;           // GET / 读的回复攒在这里
    int m_readLength = 0;
    bool m_extendedErase = true;
    int m_stepTimeoutMs = 2000;
    int m_eraseTimeoutMs = 60000;
};
