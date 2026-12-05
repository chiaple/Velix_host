#pragma once

#include <QtGlobal>

#include <deque>
#include <random>
#include <utility>
#include <vector>

#include "analysis/spectrum.h"

// function 的内置运算里有状态的那些(滤波、窗口统计、频谱、噪声)：每个用到的地方一份，跨帧保留。
// 没有值(NaN)的帧不进状态，输出沿用上一次的结果
class SignalState
{
public:
    enum Kind {
        LowPass,       // 一阶低通，参数：截止频率 Hz
        HighPass,      // 一阶高通，参数：截止频率 Hz
        Smooth,        // 按系数平滑 y += a(x - y)，参数 a：0～1，越小越平滑
        SmoothHigh,    // 按系数高通 y = a(y + x - 上一个 x)
        Average,       // 最近 N 点平均
        Rms,           // 最近 N 点均方根
        WindowMax,     // 最近 N 点最大
        WindowMin,     // 最近 N 点最小
        Delay,         // 延迟 N 点
        Derivative,    // 对时间求导(每秒变化量)
        Integral,      // 对时间积分(梯形)
        Accumulate,    // 逐点累加
        Kalman,        // 一维卡尔曼，参数 q(过程噪声)、r(测量噪声)
        PeakFrequency, // 最近 N 点的主频 Hz
        FftAmplitude,  // 最近 N 点在频率 f 处的幅值
        Noise,         // 均匀噪声，参数：幅值
    };
    static constexpr int kMaxWindow = 1 << 20;  // 窗口点数上限(约一百万点)
    static constexpr int kMaxFftWindow = 65536;

    // window：窗口类的点数(其他的不用)
    explicit SignalState(Kind kind, int window = 0);

    Kind kind() const { return m_kind; }
    static bool usesWindow(Kind kind);
    void reset();
    // x：输入；p1 / p2：参数(见各 Kind)；dt：距上一帧的秒数；sampleRate：采样率(频谱用)
    double step(double x, double p1, double p2, double dt, double sampleRate);

private:
    void push(double x);
    double current() const;

    Kind m_kind;
    int m_n = 0;
    std::vector<double> m_buffer;
    int m_pos = 0;
    int m_count = 0;
    int m_sinceExact = 0;
    double m_sum = 0.0;
    double m_y = 0.0;
    double m_prev = 0.0;
    double m_p = 1.0;
    bool m_started = false;
    qint64 m_index = 0;
    std::deque<std::pair<qint64, double>> m_extreme;
    std::mt19937 m_rng{12345u};
    int m_sinceFft = 0;
    Spectrum::Result m_spectrum;
    std::vector<float> m_samples;  // 算频谱时按时间顺序排好的窗口
    double m_peak;
};
