#pragma once

#include "comm/protocolparser.h"

// JustFloat(VOFA+ 的二进制格式)：N 个小端 float + 帧尾 00 00 80 7F。
//
// 协议本身不带通道数，按帧尾的位置推算。同一个通道数连续出现 3 次后"锁定"，
// 之后在预期位置看到帧尾就是 Strong(确定)，能压过碰巧也像文字行的情况；
// 设备换了通道数，新的通道数连续出现 3 次后会重新锁定
class JustFloatParser : public ProtocolParser
{
public:
    static constexpr int kMaxChannels = 64;

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    void reset() override;

    int lockedChannels() const { return m_locked; }

private:
    int m_locked = 0;     // 锁定的通道数，0 = 还没锁定
    int m_candidate = 0;  // 最近一帧的通道数
    int m_repeats = 0;    // m_candidate 连续出现了几次
};
