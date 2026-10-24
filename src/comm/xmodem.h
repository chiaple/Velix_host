#pragma once

#include "comm/filetransfer.h"

// XMODEM / XMODEM-1K / YMODEM 的发送方。三种的块格式一样，区别只在块大小和 YMODEM 多出的头尾：
//
//   一块：[SOH(128) 或 STX(1024)] [块号] [255-块号] [数据，不够补 0x1A] [CRC16 高字节在前]
//   XMODEM-1K 跟 Windows 超级终端的「1K Xmodem」一样，每块都是 1024(最后一块也补满)
//
//   XMODEM：接收方反复发 'C' → 发第 1 块 → 等 ACK → 第 2 块 …… → 发 EOT → 等 ACK，完
//   YMODEM：接收方发 'C' → 发第 0 块(文件名\0大小\0) → ACK → 接收方再发 'C'
//           → 第 1 块(1K) …… → EOT → (NAK → 再发 EOT) → ACK → 接收方发 'C'
//           → 发一个空的第 0 块表示"没有下一个文件了" → ACK，完
//
// 接收方回 NAK 就重发这一块，超时也重发，同一块失败太多次就放弃。连着收到两个 CAN 表示接收方取消了。
// XMODEM 开头收到的是 NAK 而不是 'C'，说明对方要老式的累加和校验(1 字节)，就按累加和发
class XmodemTransfer : public FileTransfer
{
    Q_OBJECT

public:
    enum class Variant { Xmodem, Xmodem1K, Ymodem };

    XmodemTransfer(Variant variant, int handshakeTimeoutMs, QObject *parent = nullptr);

    void start(const QByteArray &data, const QString &fileName) override;
    qsizetype feed(QByteArrayView bytes) override;
    void cancel() override;

    // CRC16-CCITT(XMODEM 用的那种：多项式 0x1021，初值 0)
    static quint16 crc16(QByteArrayView data);

    static constexpr char SOH = 0x01;
    static constexpr char STX = 0x02;
    static constexpr char EOT = 0x04;
    static constexpr char ACK = 0x06;
    static constexpr char NAK = 0x15;
    static constexpr char CAN = 0x18;
    static constexpr char CRC_REQUEST = 'C';
    static constexpr char PAD = 0x1A;  // 最后一块不够长时补这个(CP/M 的文件结束符)

    static constexpr int kMaxRetries = 10;  // 同一块最多重发几次

    // 发出一块后等 ACK 最多等多久，默认 5 秒。测试里改短，不用真等 5 秒
    void setBlockTimeout(int ms) { m_blockTimeoutMs = ms; }

private:
    // 现在在等什么
    enum class State {
        WaitStart,      // 等接收方第一个 'C'(或 NAK)
        WaitHeaderAck,  // YMODEM：第 0 块发出去了，等 ACK
        WaitDataStart,  // YMODEM：第 0 块 ACK 了，等接收方再发 'C'
        WaitBlockAck,   // 数据块发出去了，等 ACK
        WaitEotAck,     // EOT 发出去了，等 ACK
        WaitFinalStart, // YMODEM：EOT ACK 了，等 'C' 再发空的结束块
        WaitFinalAck,   // YMODEM：结束块发出去了，等 ACK
        Done,
    };

    void handleByte(char byte);
    void sendHeaderBlock(bool last);  // YMODEM 第 0 块：有文件信息的 / 空的结束块
    void sendDataBlock();
    void sendEot();
    void resend();                    // 重发刚才那一块(或 EOT)
    void onTimeout();
    void armTimer(int ms);
    void fail(const QString &message);
    // 拼一块：不够 size 的部分用 pad 补(数据块补 0x1A，YMODEM 第 0 块补 0)
    QByteArray buildBlock(quint8 number, QByteArrayView payload, int size, char pad) const;

    Variant m_variant;
    int m_handshakeTimeoutMs;
    int m_blockTimeoutMs = 5000;
    QTimer *m_timer;
    State m_state = State::Done;
    bool m_useCrc = true;
    QByteArray m_data;
    QString m_fileName;
    qint64 m_offset = 0;      // 下一块从哪开始
    qint64 m_blockLength = 0; // 正在等 ACK 的那块装了多少文件数据
    quint8 m_blockNumber = 1;
    QByteArray m_lastSent;    // 重发用
    int m_retries = 0;
    bool m_lastWasCan = false;
};
