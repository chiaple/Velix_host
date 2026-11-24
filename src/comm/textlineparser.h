#pragma once

#include <QJsonObject>
#include <QStringList>

#include "comm/protocolparser.h"

// 说明行的写法：四种说明行各自的前缀，加上「名字=值」的等号、各项之间的逗号。
// 默认就是 #CH / #DT / #ID / #VAL、= 和 ,；自定义协议可以改成设备已经在发的格式(固件改不了的时候)，
// 比如静态通道写成 "STAT:mode=2;fault=1"。前缀空着表示不认这种说明行。
// 前缀以字母、数字结尾时(#VAL)，后面要跟空格才算("#VALUE=1" 不是 #VAL 行)；以符号结尾时(STAT:)直接接内容
struct DescriptorSyntax
{
    QString channels = QStringLiteral("#CH");
    QString interval = QStringLiteral("#DT");
    QString deviceId = QStringLiteral("#ID");
    QString statics = QStringLiteral("#VAL");
    QString assign = QStringLiteral("=");
    QString separator = QStringLiteral(",");

    enum class Kind { Channels, Interval, DeviceId, Statics };
    struct Prefix
    {
        QString text;
        Kind kind;
    };
    // 不空的前缀，长的在前(前缀互相包含时先对长的)
    QList<Prefix> prefixes() const;
    // line 是不是以 prefix 开头(按上面的规则)；是的话 rest 是后面的内容(去掉前后空白)
    static bool matches(const QString &line, const QString &prefix, QString *rest);
    QString label(Kind kind) const;  // 「协议帧」控件、命令行里显示的名字，比如 "#VAL"

    bool isDefault() const { return *this == DescriptorSyntax(); }
    bool operator==(const DescriptorSyntax &other) const
    {
        return channels == other.channels && interval == other.interval && deviceId == other.deviceId
               && statics == other.statics && assign == other.assign && separator == other.separator;
    }
    bool operator!=(const DescriptorSyntax &other) const { return !(*this == other); }
    bool validate(QString *error) const;
    QJsonObject toJson() const;
    static DescriptorSyntax fromJson(const QJsonObject &json);  // 没写的项用默认值
};

// 文字行：以 \n、\r\n 或单独 \r 结尾的一行可打印字符。take() 时再细分成三种：
//   "#CH Ia[A],Speed[rpm]"          通道描述：设备告诉上位机每个通道叫什么、什么单位
//   "#DT 100us"                     每帧间隔：设备告诉上位机多久发一帧，波形横轴就按时间显示
//   "1.5,2,3" 或 "data:1.5,2,3"     FireWater 数字行：当作一帧数据
//   其它                             普通文字：显示到命令行
class TextLineParser : public ProtocolParser
{
public:
    TextLineParser() { setSyntax({}); }
    void setSyntax(const DescriptorSyntax &syntax);
    const DescriptorSyntax &syntax() const { return m_syntax; }
    // 算好的前缀(probe 每条消息都要看，不每次重新算)：长的在前；boundary：后面要跟空格
    struct BytePrefix
    {
        QByteArray bytes;
        bool boundary = false;
    };
    const QList<DescriptorSyntax::Prefix> &prefixes() const { return m_prefixes; }
    const QList<BytePrefix> &bytePrefixes() const { return m_bytePrefixes; }

    static constexpr int kMaxLineLength = 512;
    // 「#CH」通道描述可以长一些：64 路通道各带名字和单位(中文名一个字 3 字节)很容易超过 512。
    // 只对 #CH 开头的行放宽，普通文字还是 512(设备一直发不换行的字符时不会憋太久)
    static constexpr int kMaxChannelLineLength = 4096;  // 说明行(#CH、#VAL……)都按这个算

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;

    // "#DT " 后面的部分："100us"、"0.5 ms"、"1s"、"100"(不写单位按 µs)。
    // 认出来返回 true，microseconds 是换算成的微秒；写错了(不是数、单位不认识、负数)返回 false
    static bool parseInterval(const QString &spec, double *microseconds);

private:
    DescriptorSyntax m_syntax;
    QList<DescriptorSyntax::Prefix> m_prefixes;
    QList<BytePrefix> m_bytePrefixes;
};

// 只认设备的说明行：「#CH …」「#DT …」「#ID …」「#VAL …」(静态通道)，一整行(到换行)。
// 选了「仅 JustFloat」或者自定义协议时也要认它们：设备在波形数据中间插一行 #ID / #CH / #DT 照样生效，
// 别的文字还是不认(那两种模式就是不想要文字误判)。拆出来的消息跟 TextLineParser 一样
class DescriptorLineParser : public ProtocolParser
{
public:
    void setSyntax(const DescriptorSyntax &syntax) { m_text.setSyntax(syntax); }
    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    QString displayName() const override;
    // 说明行只会从某个前缀的第一个字符开头：到下一个这种字符之前的字节肯定不是(只认 JustFloat 时跳过一大段乱码用)
    qsizetype skippableBytes(QByteArrayView data) const override;

private:
    TextLineParser m_text;
};
