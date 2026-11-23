#pragma once

#include "comm/protocolparser.h"

// 文字行：以 \n、\r\n 或单独 \r 结尾的一行可打印字符。take() 时再细分成三种：
//   "#CH Ia[A],Speed[rpm]"          通道描述：设备告诉上位机每个通道叫什么、什么单位
//   "#DT 100us"                     每帧间隔：设备告诉上位机多久发一帧，波形横轴就按时间显示
//   "1.5,2,3" 或 "data:1.5,2,3"     FireWater 数字行：当作一帧数据
//   其它                             普通文字：显示到命令行
class TextLineParser : public ProtocolParser
{
public:
    static constexpr int kMaxLineLength = 512;
    // 「#CH」通道描述可以长一些：64 路通道各带名字和单位(中文名一个字 3 字节)很容易超过 512。
    // 只对 #CH 开头的行放宽，普通文字还是 512(设备一直发不换行的字符时不会憋太久)
    static constexpr int kMaxChannelLineLength = 4096;

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;

    // "#DT " 后面的部分："100us"、"0.5 ms"、"1s"、"100"(不写单位按 µs)。
    // 认出来返回 true，microseconds 是换算成的微秒；写错了(不是数、单位不认识、负数)返回 false
    static bool parseInterval(const QString &spec, double *microseconds);
};

// 只认设备的说明行：「#CH …」「#DT …」「#ID …」「#VAL …」(静态通道)，一整行(到换行)。
// 选了「仅 JustFloat」或者自定义协议时也要认它们：设备在波形数据中间插一行 #ID / #CH / #DT 照样生效，
// 别的文字还是不认(那两种模式就是不想要文字误判)。拆出来的消息跟 TextLineParser 一样
class DescriptorLineParser : public ProtocolParser
{
public:
    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    QString displayName() const override { return QStringLiteral("#CH / #DT / #ID"); }
    // 说明行只会从 # 开头：到下一个 # 之前的字节肯定不是(只认 JustFloat 时跳过一大段乱码用)
    qsizetype skippableBytes(QByteArrayView data) const override;

private:
    TextLineParser m_text;
};
