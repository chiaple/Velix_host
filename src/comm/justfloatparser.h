#pragma once

#include "comm/protocolparser.h"

// JustFloat(VOFA+ 的二进制格式)：N 个小端 float + 帧尾 00 00 80 7F。
//
// 协议本身不带通道数，按帧尾的位置推算。同一个通道数连续出现 3 次后"锁定"，
// 之后在预期位置看到帧尾就是 Strong(确定)，能压过碰巧也像文字行的情况。
//
// 锁定以后，通道数对不上的帧先不交出去(Discarded)：串口上的干扰、夹在中间的半截文字，
// 跟后面的正常帧拼起来也能凑出一个"帧"，交出去的话通道列表会平白多出几个、波形里冒出怪值。
// 同一个新通道数连续出现 3 次，才当成设备真的换了通道数，重新锁定(换的那一下最多丢 2 帧)
class JustFloatParser : public ProtocolParser
{
public:
    static constexpr int kMaxChannels = 64;

    Match probe(QByteArrayView data) const override;
    qsizetype skippableBytes(QByteArrayView data) const override;
    QString displayName() const override { return QStringLiteral("JustFloat"); }
    Message take(QByteArrayView data, qsizetype length) override;
    void reset() override;

    int lockedChannels() const { return m_locked; }
    void noteLockedFrames(int count)
    {
        if (m_locked <= 0 || count <= 0)
            return;
        if (m_candidate == m_locked)
            m_repeats = qMin(m_repeats + count, 3);
        else {
            m_candidate = m_locked;
            m_repeats = qMin(count, 3);
        }
    }

private:
    int m_locked = 0;     // 锁定的通道数，0 = 还没锁定
    int m_candidate = 0;  // 最近一帧的通道数
    int m_repeats = 0;    // m_candidate 连续出现了几次
};
