#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QObject>
#include <QString>

class QTimer;

// 文件怎么传。存在文件区的每个文件上(默认用哪种)，流程的「传输文件」步骤也可以自己指定
struct TransferOptions
{
    enum class Protocol {
        Raw,       // 原样发送：按块直接发出去，块与块之间可以隔一会儿。自己写的简单 Bootloader 常用
        Xmodem,    // XMODEM：每块 128 字节 + CRC(接收方开头发 NAK 时用累加和)，收到 ACK 再发下一块
        Xmodem1K,  // XMODEM-1K：每块 1024 字节，其余跟 XMODEM 一样
        Ymodem,    // YMODEM：先发一块文件名和大小，再按 1K 发数据，最后发一个空的结束块
        Stm32Isp,  // STM32 自带的串口 Bootloader(AN3155)：同步、擦除、写、校验、运行，串口要 8E1
        Programmer,  // 外部烧录工具：调 J-Link / STM32CubeProgrammer / OpenOCD / dfu-util 的命令行，不走串口
    };
    // 外部烧录工具用哪个
    enum class Tool {
        JLink,     // SEGGER J-Link Commander(JLink.exe / JLinkExe)
        StLink,    // ST-Link：STM32CubeProgrammer 的命令行 STM32_Programmer_CLI
        OpenOcd,   // OpenOCD：各种调试器(ST-Link、CMSIS-DAP、J-Link……)
        Dfu,       // USB DFU：dfu-util
        Custom,    // 自己写命令：程序 + 参数，${file}、${address} 换成实际的
    };

    Protocol protocol = Protocol::Ymodem;
    int chunkSize = 256;               // 原样发送：每块多少字节
    int intervalMs = 10;               // 原样发送：块与块之间隔多久
    int handshakeTimeoutMs = 30000;    // XMODEM / YMODEM：等接收方发第一个 'C' 最多等多久
    // STM32 串口 ISP：写到哪、先擦除、写完校验、最后运行
    quint32 address = 0x08000000;
    bool erase = true;
    bool verify = true;
    bool go = true;
    // 外部烧录工具(address、erase、verify、go 也用上面的：go = 写完复位运行)
    Tool tool = Tool::JLink;
    QString program;       // 工具的路径，空 = 在常见安装位置和 PATH 里找
    QString device;        // J-Link：芯片型号(STM32F407VG)；OpenOCD：target 配置(target/stm32f4x.cfg)；DFU：VID:PID(可空)
    QString interfaceName; // J-Link / ST-Link：SWD 或 JTAG；OpenOCD：interface 配置(interface/stlink.cfg)
    int speedKHz = 4000;
    QString arguments;     // 自己写命令时的参数
    static QString toolName(Tool tool);  // "jlink"、"stlink"、"openocd"、"dfu"、"custom"
    static bool toolFromName(const QString &name, Tool *tool);

    static QString protocolName(Protocol protocol);  // 配置里的写法："raw"、"xmodem"、"xmodem1k"、"ymodem"
    static bool protocolFromName(const QString &name, Protocol *protocol);
    QString describe() const;  // 给人看的："YMODEM"、"原样发送 · 每块 256 字节 · 间隔 10 ms"

    // {"protocol": "ymodem", "chunkSize": 256, "intervalMs": 10, "handshakeTimeoutMs": 30000}
    // STM32 串口 ISP：{"protocol": "stm32isp", "address": "0x08000000", "erase": true, "verify": true, "go": true}
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &json, TransferOptions &out, QString *error);
};

// 一次文件传输。数据源跟平时一样收发字节，传输期间主窗口把收到的字节交给它(feed)，
// 它要发的字节通过 sendRequested 交给主窗口写出去。所以协议类不碰串口，用假接收方就能测。
//
// 新协议 = FileTransfer 的子类，在 create() 里登记，跟 ProtocolParser 一个思路
class FileTransfer : public QObject
{
    Q_OBJECT

public:
    enum class Result { Success, Failed, Cancelled };
    Q_ENUM(Result)

    static FileTransfer *create(const TransferOptions &options, QObject *parent = nullptr);

    // 开始传。fileName 只有 YMODEM 用得到(第 0 块里告诉接收方文件名)
    virtual void start(const QByteArray &data, const QString &fileName) = 0;
    // 接收方回的字节(ACK、NAK、'C'……)。返回用掉了几个：传输在这一批中间结束时，
    // 后面的字节(比如设备紧接着打印的"收到文件……")不属于传输，调用方要交回给解码器
    virtual qsizetype feed(QByteArrayView bytes);
    // 取消：通知接收方(XMODEM 发两个 CAN)，按"已取消"结束
    virtual void cancel() = 0;

    bool isActive() const { return m_active; }
    // 要不要先连上设备：走串口的要；外部烧录工具自己连调试器，不要
    virtual bool needsConnection() const { return true; }

    static QString resultText(Result result);  // "成功"、"失败"、"已取消"

signals:
    void sendRequested(const QByteArray &data);
    void progress(qint64 done, qint64 total);
    void logMessage(const QString &text);
    // 收到了接收方的握手(比如 'C')。传输期间收到的字节不经过解码器，命令行靠它显示 ← C
    void received(const QString &shown);
    void finished(FileTransfer::Result result, const QString &message);

protected:
    explicit FileTransfer(QObject *parent = nullptr);
    void finish(Result result, const QString &message);  // 只结束一次

    bool m_active = false;
};

// 原样发送：按块发，块与块之间用定时器隔开。不等接收方回复，所以不知道对方收没收全
class RawTransfer : public FileTransfer
{
    Q_OBJECT

public:
    RawTransfer(int chunkSize, int intervalMs, QObject *parent = nullptr);

    void start(const QByteArray &data, const QString &fileName) override;
    void cancel() override;

private:
    void sendNext();

    int m_chunkSize;
    QTimer *m_timer;
    QByteArray m_data;
    qint64 m_offset = 0;
};
