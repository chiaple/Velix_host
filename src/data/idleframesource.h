#pragma once

#include <QHash>

// 没有设备数据时也要出数的东西(现在是 function)。虚拟通道管理器负责统一的空闲时钟：
// 所有通道共用帧号，所以空闲帧只能由一个地方按一个采样率追加，各方往同一帧里填自己的值。
class IdleFrameSource
{
public:
    virtual ~IdleFrameSource() = default;
    // 想要的空闲采样率(Hz)；0 = 现在不需要空闲帧
    virtual int idleSampleRate() const = 0;
    // 算出这一帧的值，写进 values(键是 ChannelStore 里的通道编号)
    virtual void generateIdleFrame(qint64 frame, double time, double rate, QHash<int, float> &values) = 0;
};
