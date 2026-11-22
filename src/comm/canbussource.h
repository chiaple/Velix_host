#pragma once

#include <QJsonObject>
#include <QPointer>
#include <QStringList>

#include <memory>

#include "comm/candecoder.h"
#include "comm/datasource.h"

class QCanBusDevice;

// CAN 卡(Qt SerialBus)：PCAN、Vector、Kvaser 驱动的 USB-CAN、Linux 的 SocketCAN、TinyCAN、
// Qt 自带的「虚拟 CAN」(本机几个程序之间互发，没有硬件时试用)……装了哪些驱动插件就能选哪些。
// 收到的报文跟 SLCAN 适配器一样交给 CanDecoder：有 .dbc 信号变通道，没有每帧一行「123#DEADBEEF」，
// 可以带 CANopen / J1939 解读；命令行、指令、按钮里写「123#DEADBEEF」发报文(CAN FD 最多 64 字节)。
// 只在找到 Qt SerialBus 模块时编进来(VELIX_HAS_SERIALBUS)
class CanBusSource : public DataSource
{
    Q_OBJECT

public:
    struct Config
    {
        QString plugin;             // 驱动插件："peakcan"、"vectorcan"、"socketcan"、"virtualcan"……
        QString interfaceName;      // 通道："usb0"、"can0"……
        int bitrateKbps = 500;
        bool canFd = false;
        int dataBitrateKbps = 2000;  // CAN FD 数据段波特率
        bool listenOnly = false;     // 只听：不发报文(上位机这边拦着；驱动支持的话也设成只听)
        QString dbcPath;
        bool showFrames = false;
        QString layer = QStringLiteral("none");

        QJsonObject toJson() const;
        static Config fromJson(const QJsonObject &json);
    };

    explicit CanBusSource(QObject *parent = nullptr);
    ~CanBusSource() override;

    static QStringList plugins();                                // 装了哪些驱动插件
    static QStringList interfaces(const QString &plugin);        // 这个驱动现在能看到的通道

    bool open(const Config &config, QString *error);
    const Config &config() const { return m_config; }

    void close() override;
    bool isOpen() const override;
    bool isConnecting() const override { return m_connecting; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void readFrames();

    Config m_config;
    QPointer<QCanBusDevice> m_device;
    std::shared_ptr<const Dbc> m_dbc;
    CanDecoder m_decoder;
    bool m_connecting = false;
};
