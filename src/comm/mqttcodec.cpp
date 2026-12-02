#include "comm/mqttcodec.h"

#include <QCoreApplication>

namespace Mqtt {

namespace {

// 剩余长度：每字节 7 位，低位在前；最高位 1 表示后面还有一字节
QByteArray encodeLength(qsizetype length)
{
    QByteArray out;
    do {
        quint8 byte = quint8(length % 128);
        length /= 128;
        if (length > 0)
            byte |= 0x80;
        out.append(char(byte));
    } while (length > 0);
    return out;
}

// MQTT 里的字符串：2 字节长度(高位在前) + UTF-8 内容
QByteArray encodeString(const QByteArray &text)
{
    QByteArray out;
    out.append(char((text.size() >> 8) & 0xff));
    out.append(char(text.size() & 0xff));
    out.append(text);
    return out;
}

QByteArray packet(quint8 typeAndFlags, const QByteArray &body)
{
    return QByteArray(1, char(typeAndFlags)) + encodeLength(body.size()) + body;
}

quint16 readUint16(const QByteArray &data, qsizetype pos)
{
    return quint16((quint8(data.at(pos)) << 8) | quint8(data.at(pos + 1)));
}

} // namespace

QByteArray connectPacket(const ConnectOptions &options)
{
    quint8 flags = 0x02;  // Clean Session：不要服务器记着上次的订阅，每次连上都是新的
    if (!options.username.isEmpty()) {
        flags |= 0x80;
        if (!options.password.isEmpty())
            flags |= 0x40;
    }
    QByteArray body = encodeString("MQTT");
    body.append(char(4));  // 协议级别 4 = MQTT 3.1.1
    body.append(char(flags));
    body.append(char(options.keepAliveSeconds >> 8));
    body.append(char(options.keepAliveSeconds & 0xff));
    body.append(encodeString(options.clientId.toUtf8()));
    if (!options.username.isEmpty()) {
        body.append(encodeString(options.username.toUtf8()));
        if (!options.password.isEmpty())
            body.append(encodeString(options.password.toUtf8()));
    }
    return packet(Connect << 4, body);
}

QByteArray subscribePacket(quint16 packetId, const QString &topic)
{
    QByteArray body;
    body.append(char(packetId >> 8));
    body.append(char(packetId & 0xff));
    body.append(encodeString(topic.toUtf8()));
    body.append(char(0));  // 要的 QoS：0
    return packet((Subscribe << 4) | 0x02, body);  // SUBSCRIBE 的标志位规定是 0010
}

QByteArray publishPacket(const QString &topic, const QByteArray &payload)
{
    return packet(Publish << 4, encodeString(topic.toUtf8()) + payload);  // QoS 0：没有报文编号
}

QByteArray pingPacket()
{
    return packet(PingReq << 4, {});
}

QByteArray disconnectPacket()
{
    return packet(Disconnect << 4, {});
}

void PacketReader::feed(const QByteArray &data)
{
    m_buffer.append(data);
}

bool PacketReader::next(Packet *out)
{
    if (m_failed || m_buffer.size() < 2)
        return false;
    // 读剩余长度(最多 4 个字节)
    qsizetype length = 0;
    int multiplier = 1;
    qsizetype pos = 1;
    while (true) {
        if (pos >= m_buffer.size())
            return false;  // 长度还没收全
        const quint8 byte = quint8(m_buffer.at(pos++));
        length += (byte & 0x7f) * multiplier;
        if (!(byte & 0x80))
            break;
        multiplier *= 128;
        if (pos > 4) {
            m_failed = true;
            return false;
        }
    }
    if (m_buffer.size() - pos < length)
        return false;  // 内容还没收全
    const quint8 first = quint8(m_buffer.at(0));
    out->type = PacketType(first >> 4);
    out->flags = first & 0x0f;
    out->body = m_buffer.mid(pos, length);
    m_buffer.remove(0, pos + length);
    return true;
}

bool parsePublish(const Packet &packet, QString *topic, QByteArray *payload)
{
    if (packet.type != Publish || packet.body.size() < 2)
        return false;
    const quint16 topicLength = readUint16(packet.body, 0);
    qsizetype pos = 2 + topicLength;
    if (packet.body.size() < pos)
        return false;
    *topic = QString::fromUtf8(packet.body.mid(2, topicLength));
    const int qos = (packet.flags >> 1) & 0x03;
    if (qos > 0)
        pos += 2;  // QoS 1/2 有报文编号
    if (packet.body.size() < pos)
        return false;
    *payload = packet.body.mid(pos);
    return true;
}

QString connAckError(const Packet &packet)
{
    const int code = packet.body.size() >= 2 ? quint8(packet.body.at(1)) : -1;
    switch (code) {
    case 0:
        return {};
    case 1:
        return QCoreApplication::translate("Mqtt", "服务器不支持 MQTT 3.1.1");
    case 2:
        return QCoreApplication::translate("Mqtt", "客户端 ID 不被接受(请更换后重试)");
    case 3:
        return QCoreApplication::translate("Mqtt", "服务器暂时不可用");
    case 4:
        return QCoreApplication::translate("Mqtt", "用户名或密码不对");
    case 5:
        return QCoreApplication::translate("Mqtt", "没有权限连接");
    default:
        return QCoreApplication::translate("Mqtt", "服务器的回复看不懂");
    }
}

} // namespace Mqtt
