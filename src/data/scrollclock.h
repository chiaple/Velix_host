#pragma once

#include <QtGlobal>
#include <deque>

// 回放的显示时钟：接收位置可以成批跳变，显示位置连续推进。
// 只返回缓冲区中的帧位置，不修改采样值或录制时间。nowMs 为单调墙钟，dataMs 为录制时间。
class ScrollClock
{
public:
    static constexpr double kBufferMs = 100.0;
    void reset(qint64 frames, double nowMs);
    void observe(qint64 frames, double nowMs, double dataMs, double speed);
    double position(double nowMs) const;

private:
    struct Sample { double ms; qint64 frames; };
    std::deque<Sample> m_samples;
    qint64 m_latest = 0;
    double m_anchorFrame = 0, m_anchorMs = 0;
    double m_velocity = 0;
    double m_lastUpdate = 0, m_lastDataMs = 0;
    double m_lastRawDataMs = 0, m_dataOffset = 0;
    bool m_ready = false;
};

// 实时设备没有录制时间。按相邻两批数据的到达间隔，把显示位置移到已收到的最后一帧。
class LiveScrollClock
{
public:
    void observe(qint64 frames, double nowMs);
    double position(double nowMs) const;
    bool tracks(qint64 frames) const { return m_duration > 0 && m_latest == frames; }

private:
    qint64 m_latest = 0;
    double m_from = 0;
    double m_start = 0;
    double m_duration = 0;
};

// 远程实时显示：只在渲染时读取单调时钟，数据包提供帧上限和采样间隔。
class RemoteScrollClock
{
public:
    void observe(qint64 frames, double nowMs, double intervalUs, qsizetype buffered);
    double position(double nowMs) const;
    bool tracks(qint64 frames) const { return m_latest > 0 && m_latest == frames; }

private:
    qint64 m_latest = 0, m_rateFrame = 0;
    double m_rateMs = 0, m_lastMs = 0;
    double m_anchor = 0, m_startMs = 0;
    double m_stepMs = 0, m_speed = 1;
    double m_extraMs = 0;
};
