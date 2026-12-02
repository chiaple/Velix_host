#include "comm/mqttsource.h"

#include <QTcpSocket>
#include <QTimer>

MqttSource::MqttSource(QObject *parent)
    : DataSource(parent)
    , m_socket(new QTcpSocket(this))
    , m_ping(new QTimer(this))
{
    // TCP 连上了：先发 CONNECT，等服务器回 CONNACK
    connect(m_socket, &QTcpSocket::connected, this, [this] { m_socket->write(Mqtt::connectPacket(m_options.connect)); });
    connect(m_socket, &QTcpSocket::readyRead, this, [this] {
        m_reader.feed(m_socket->readAll());
        Mqtt::Packet packet;
        while (m_reader.next(&packet))
            handlePacket(packet);
        if (m_reader.failed())
            fail(tr("MQTT 服务器发来的数据乱了，断开"));
    });
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {
        m_ping->stop();
        if (m_open) {
            m_open = false;
            emit closed();
        }
    });
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (error == QAbstractSocket::RemoteHostClosedError && m_open)
            return;  // 正常断开，disconnected 里处理
        fail(tr("MQTT %1:%2：%3").arg(m_options.host).arg(m_options.port).arg(m_socket->errorString()));
    });
    connect(m_ping, &QTimer::timeout, this, [this] { m_socket->write(Mqtt::pingPacket()); });
    // 连上(收到 CONNACK)时发 opened，界面也会刷新；这里管 TCP 那一层的开始、失败、取消
    connect(m_socket, &QTcpSocket::stateChanged, this, &DataSource::connectingChanged);
}

bool MqttSource::isConnecting() const
{
    return !m_open && m_socket->state() != QAbstractSocket::UnconnectedState;
}

void MqttSource::open(const Options &options)
{
    close();
    m_options = options;
    m_reader = Mqtt::PacketReader();
    emit notice(tr("正在连接 MQTT 服务器 %1:%2…").arg(options.host).arg(options.port));
    m_socket->connectToHost(options.host, options.port);
}

void MqttSource::handlePacket(const Mqtt::Packet &packet)
{
    switch (packet.type) {
    case Mqtt::ConnAck: {
        const QString error = Mqtt::connAckError(packet);
        if (!error.isEmpty()) {
            fail(tr("MQTT 服务器拒绝连接：%1").arg(error));
            return;
        }
        if (!m_options.subscribeTopic.isEmpty())
            m_socket->write(Mqtt::subscribePacket(1, m_options.subscribeTopic));
        // 保活时间的一半发一次心跳，留出余量
        m_ping->start(qMax(1, int(m_options.connect.keepAliveSeconds)) * 500);
        m_open = true;
        emit opened();
        break;
    }
    case Mqtt::SubAck:
        // 最后一个字节是服务器给的 QoS，0x80 表示订阅失败(主题写错、没权限)
        if (!packet.body.isEmpty() && quint8(packet.body.back()) == 0x80)
            emit errorOccurred(tr("订阅 %1 失败(主题写错了，或者没有权限)").arg(m_options.subscribeTopic));
        else
            emit notice(tr("已订阅 %1").arg(m_options.subscribeTopic));
        break;
    case Mqtt::Publish: {
        QString topic;
        QByteArray payload;
        if (!Mqtt::parsePublish(packet, &topic, &payload))
            break;
        if (m_options.appendNewline && !payload.endsWith('\n'))
            payload.append('\n');
        emit bytesReceived(payload);
        break;
    }
    default:
        break;  // PINGRESP 之类的不用管
    }
}

void MqttSource::fail(const QString &message)
{
    emit errorOccurred(message);
    m_ping->stop();
    const bool wasOpen = m_open;
    m_open = false;
    m_socket->abort();
    if (wasOpen)
        emit closed();
}

void MqttSource::close()
{
    if (m_socket->state() == QAbstractSocket::UnconnectedState)
        return;
    if (m_open)
        m_socket->write(Mqtt::disconnectPacket());  // 礼貌地说一声再走，服务器就不会当成异常掉线
    m_socket->disconnectFromHost();
    if (m_socket->state() != QAbstractSocket::UnconnectedState && !m_open)
        m_socket->abort();  // 还没连上就点了断开：直接放弃
}

qint64 MqttSource::write(const QByteArray &data)
{
    if (!m_open)
        return -1;
    if (m_options.publishTopic.isEmpty()) {
        emit errorOccurred(tr("未填写发布主题，无法发送"));
        return -1;
    }
    m_socket->write(Mqtt::publishPacket(m_options.publishTopic, data));
    return data.size();
}

QString MqttSource::description() const
{
    QString text = tr("MQTT %1:%2").arg(m_options.host).arg(m_options.port);
    if (!m_options.subscribeTopic.isEmpty())
        text += tr(" · 收 %1").arg(m_options.subscribeTopic);
    if (!m_options.publishTopic.isEmpty())
        text += tr(" · 发 %1").arg(m_options.publishTopic);
    return text;
}
