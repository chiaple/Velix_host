#pragma once

#include <QString>

#include <memory>

#include "comm/candecoder.h"
#include "comm/datasource.h"

class SerialSource;

// CAN(SLCAN 串口适配器)：USB-CAN 适配器在电脑上是一个虚拟串口(CANable、USBtin、很多国产的)，
// 打开串口后发「C\r S6\r O\r」(关通道、设 CAN 波特率、打开；只听不发用 L)，收到的 SLCAN 行交给 CanDecoder：
// 有 .dbc 时信号变成通道，没有时每帧一行「123#DEADBEEF」进命令行。
// 发：命令行、指令、按钮里写「123#DEADBEEF」，一行一帧，换成 SLCAN 发给适配器
class SlcanSource : public DataSource
{
    Q_OBJECT

public:
    struct Config
    {
        QString port;
        qint32 serialBaud = 115200;  // 适配器串口的波特率(CANable 这类 USB 虚拟串口不看它)
        int bitrateKbps = 500;       // CAN 总线波特率
        bool listenOnly = false;     // 只听不发：不应答 ACK，不影响总线
        QString dbcPath;             // 空 = 不解析，只显示原始报文
        bool showFrames = false;     // 有 .dbc 时也在命令行里列出每帧
        QString layer = QStringLiteral("none");  // 上层协议解读：none / canopen / j1939(CanProtocols)
    };

    explicit SlcanSource(QObject *parent = nullptr);
    ~SlcanSource() override;

    // 打开：.dbc 读不了、串口打不开返回 false，原因写进 error
    bool open(const Config &config, QString *error);
    const Config &config() const { return m_config; }
    std::shared_ptr<const Dbc> database() const { return m_dbc; }

    void close() override;
    bool isOpen() const override;
    // 写的是「123#DEADBEEF」(一行一帧)，换成 SLCAN 发出去；写错的行发 errorOccurred
    qint64 write(const QByteArray &data) override;
    QString description() const override;

    // 测试用：把「123#…」几行换成要发给适配器的 SLCAN 字节，写错的原因放进 errors
    static QByteArray encodeLines(const QByteArray &text, QStringList *errors);

private:
    SerialSource *m_serial;
    CanDecoder m_decoder;
    Config m_config;
    std::shared_ptr<const Dbc> m_dbc;
};
