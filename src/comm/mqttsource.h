#pragma once

#include "comm/datasource.h"
#include "comm/mqttcodec.h"

class QTcpSocket;
class QTimer;

// MQTT 客户端：连到 MQTT 服务器(mosquitto、EMQX、阿里云 IoT……)，订阅一个主题收数据，往另一个主题发命令。
// 设备那边往"订阅主题"发消息，上位机就收到；上位机发的东西发到"发布主题"，设备订阅它就能收到。
// 服务器回了"连接成功"(CONNACK)才算打开
class MqttSource : public DataSource
{
    Q_OBJECT

public:
    struct Options
    {
        QString host;
        quint16 port = 1883;
        Mqtt::ConnectOptions connect;
        QString subscribeTopic;   // 收：可以用通配符，比如 velix/#
        QString publishTopic;     // 发
        bool appendNewline = true;  // 每条消息后面没有换行就补一个：命令行里一条消息一行
    };

    explicit MqttSource(QObject *parent = nullptr);

    void open(const Options &options);

    void close() override;
    bool isOpen() const override { return m_open; }
    // TCP 在连，或者 TCP 连上了、还在等服务器回 CONNACK
    bool isConnecting() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void handlePacket(const Mqtt::Packet &packet);
    void fail(const QString &message);

    QTcpSocket *m_socket;
    QTimer *m_ping;  // 保活：隔一会儿发一次 PINGREQ，不然服务器会以为断了
    Mqtt::PacketReader m_reader;
    Options m_options;
    bool m_open = false;
};
