// MQTT：报文打包 / 拆包；MqttSource 连一个测试里假装的服务器，走完连接、订阅、收、发、被拒绝
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

#include "comm/mqttcodec.h"
#include "comm/mqttsource.h"

class TestMqtt : public QObject
{
    Q_OBJECT

private slots:
    void connectPacketLayout();
    void lengthOverOneByte();
    void readerSplitsAndJoins();
    void sourceTalksToBroker();
    void sourceReportsRefused();
};

void TestMqtt::connectPacketLayout()
{
    Mqtt::ConnectOptions options;
    options.clientId = QStringLiteral("abc");
    const QByteArray packet = Mqtt::connectPacket(options);
    // 10 = CONNECT；剩余长度 = 协议名 6 + 级别 1 + 标志 1 + 保活 2 + 客户端 ID 5 = 15
    QCOMPARE(packet.toHex(), QByteArray("100f00044d5154540402003c0003616263"));

    options.username = QStringLiteral("u");
    options.password = QStringLiteral("p");
    QCOMPARE(quint8(Mqtt::connectPacket(options).at(9)), quint8(0xc2));  // 用户名、密码、Clean Session
}

void TestMqtt::lengthOverOneByte()
{
    // 消息长度超过 127：剩余长度要用两个字节
    const QByteArray payload(200, 'x');
    const QByteArray packet = Mqtt::publishPacket(QStringLiteral("t"), payload);
    QCOMPARE(quint8(packet.at(1)), quint8(0x80 | (203 % 128)));  // 203 = 主题长度 2 + 主题 1 + 200
    QCOMPARE(quint8(packet.at(2)), quint8(1));

    Mqtt::PacketReader reader;
    reader.feed(packet);
    Mqtt::Packet parsed;
    QVERIFY(reader.next(&parsed));
    QString topic;
    QByteArray body;
    QVERIFY(Mqtt::parsePublish(parsed, &topic, &body));
    QCOMPARE(topic, QStringLiteral("t"));
    QCOMPARE(body, payload);
}

void TestMqtt::readerSplitsAndJoins()
{
    const QByteArray two = Mqtt::publishPacket(QStringLiteral("a/b"), "1.5,2") + Mqtt::pingPacket();
    Mqtt::PacketReader reader;
    Mqtt::Packet packet;
    reader.feed(two.left(4));  // 半个报文：取不出来
    QVERIFY(!reader.next(&packet));
    reader.feed(two.mid(4));  // 剩下的连同第二个报文一起到
    QVERIFY(reader.next(&packet));
    QCOMPARE(packet.type, Mqtt::Publish);
    QVERIFY(reader.next(&packet));
    QCOMPARE(packet.type, Mqtt::PingReq);
    QVERIFY(!reader.next(&packet));
}

// 假的 MQTT 服务器：收到 CONNECT 回 CONNACK(returnCode)，收到 SUBSCRIBE 回 SUBACK 并推一条消息，
// 收到 PUBLISH 记下来
class FakeBroker : public QObject
{
public:
    explicit FakeBroker(quint8 returnCode)
        : m_returnCode(returnCode)
    {
        m_server.listen(QHostAddress::LocalHost);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            m_client = m_server.nextPendingConnection();
            connect(m_client, &QTcpSocket::readyRead, this, [this] {
                m_reader.feed(m_client->readAll());
                Mqtt::Packet packet;
                while (m_reader.next(&packet)) {
                    if (packet.type == Mqtt::Connect)
                        m_client->write(QByteArray::fromHex("2002") + QByteArray(1, 0) + QByteArray(1, char(m_returnCode)));
                    else if (packet.type == Mqtt::Subscribe) {
                        m_client->write(QByteArray::fromHex("9003") + packet.body.left(2) + QByteArray(1, 0));
                        m_client->write(Mqtt::publishPacket(QStringLiteral("dev/out"), "temp=25"));
                    } else if (packet.type == Mqtt::Publish) {
                        QString topic;
                        QByteArray payload;
                        Mqtt::parsePublish(packet, &topic, &payload);
                        published.append(topic + QLatin1Char('=') + QString::fromUtf8(payload));
                    }
                }
            });
        });
    }
    quint16 port() const { return m_server.serverPort(); }
    QStringList published;

private:
    QTcpServer m_server;
    QTcpSocket *m_client = nullptr;
    Mqtt::PacketReader m_reader;
    quint8 m_returnCode;
};

void TestMqtt::sourceTalksToBroker()
{
    FakeBroker broker(0);
    MqttSource source;
    QSignalSpy opened(&source, &DataSource::opened);
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QSignalSpy closed(&source, &DataSource::closed);

    MqttSource::Options options;
    options.host = QStringLiteral("127.0.0.1");
    options.port = broker.port();
    options.connect.clientId = QStringLiteral("test");
    options.subscribeTopic = QStringLiteral("dev/out");
    options.publishTopic = QStringLiteral("dev/in");
    source.open(options);
    QVERIFY(opened.wait(3000));
    QVERIFY(received.wait(3000));
    QCOMPARE(received.first().first().toByteArray(), QByteArray("temp=25\n"));  // 补了换行

    source.write("led on");
    QTRY_COMPARE(broker.published, QStringList{QStringLiteral("dev/in=led on")});

    source.close();
    QTRY_VERIFY(!closed.isEmpty());
}

void TestMqtt::sourceReportsRefused()
{
    FakeBroker broker(4);  // 4 = 用户名或密码不对
    MqttSource source;
    QSignalSpy error(&source, &DataSource::errorOccurred);
    QSignalSpy opened(&source, &DataSource::opened);
    MqttSource::Options options;
    options.host = QStringLiteral("127.0.0.1");
    options.port = broker.port();
    options.connect.clientId = QStringLiteral("test");
    source.open(options);
    QVERIFY(error.wait(3000));
    QVERIFY(error.first().first().toString().contains(QStringLiteral("用户名或密码")));
    QCOMPARE(opened.count(), 0);
    QVERIFY(!source.isOpen());
}

QTEST_GUILESS_MAIN(TestMqtt)
#include "tst_mqtt.moc"
