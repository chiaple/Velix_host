#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

// MQTT 3.1.1 的报文打包和拆包(只做 QoS 0：发了就算，不等对方确认，调试看数据够用)。
// 跟网络收发分开：这里只管字节怎么排，单元测试不用连服务器。
//
// 每个报文：1 字节类型和标志 + 剩余长度(变长，每字节低 7 位是数，最高位 1 表示后面还有) + 内容。
// 跟自己在单片机上解析带长度的帧是一个思路
namespace Mqtt {

enum PacketType : quint8 {
    Connect = 1,
    ConnAck = 2,
    Publish = 3,
    Subscribe = 8,
    SubAck = 9,
    PingReq = 12,
    PingResp = 13,
    Disconnect = 14,
};

struct ConnectOptions
{
    QString clientId;
    QString username;  // 空 = 不带用户名
    QString password;
    quint16 keepAliveSeconds = 60;
};

QByteArray connectPacket(const ConnectOptions &options);
QByteArray subscribePacket(quint16 packetId, const QString &topic);
QByteArray publishPacket(const QString &topic, const QByteArray &payload);
QByteArray pingPacket();
QByteArray disconnectPacket();

struct Packet
{
    PacketType type;
    quint8 flags;     // 第一个字节的低 4 位
    QByteArray body;  // 剩余长度之后的内容
};

// 收到的字节一段段喂进来，凑够一个完整报文就取出来(TCP 收到的可能是半个，也可能是好几个连在一起)
class PacketReader
{
public:
    void feed(const QByteArray &data);
    bool next(Packet *packet);  // 有完整的报文就取一个，返回 true
    bool failed() const { return m_failed; }  // 剩余长度超过 4 字节：数据乱了

private:
    QByteArray m_buffer;
    bool m_failed = false;
};

// PUBLISH 报文的内容拆成主题和消息(只处理 QoS 0；QoS 1/2 多了 2 字节报文编号，也一并跳过)
bool parsePublish(const Packet &packet, QString *topic, QByteArray *payload);

// CONNACK 的返回码：0 是成功，其他的翻成一句中文
QString connAckError(const Packet &packet);

} // namespace Mqtt
