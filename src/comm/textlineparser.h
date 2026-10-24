#pragma once

#include "comm/protocolparser.h"

// 文字行：以 \n、\r\n 或单独 \r 结尾的一行可打印字符。take() 时再细分成三种：
//   "#CH Ia[A],Speed[rpm]"          通道描述：设备告诉上位机每个通道叫什么、什么单位
//   "1.5,2,3" 或 "data:1.5,2,3"     FireWater 数字行：当作一帧数据
//   其它                             普通文字：显示到命令行
class TextLineParser : public ProtocolParser
{
public:
    static constexpr int kMaxLineLength = 512;

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
};
