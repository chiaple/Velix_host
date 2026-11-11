#pragma once

#include <limits>
#include <vector>

// 波形的自动测量：一段数据的最大、最小、峰峰值、平均值、有效值、周期、占空比，
// 跟示波器的 Measure 一样。纯计算，不碰界面
namespace Measure {

struct Result
{
    int count = 0;  // 用了多少个有效点(NaN 不算)，0 = 没数据，下面的都没意义
    double min = 0.0;
    double max = 0.0;
    double mean = 0.0;
    double rms = 0.0;  // 有效值(均方根)，含直流分量
    double peakToPeak() const { return max - min; }

    // 周期：多少帧一个周期(带小数)。0 = 量不出来(不到两个完整周期起点，或者是一条直线)。
    // 换成频率：1 / (周期 × 每帧间隔)
    double periodFrames = 0.0;
    // 占空比(0 ~ 1)：一个周期里信号在中间值以上的时间占多少。量不出周期时是 NaN
    double duty = std::numeric_limits<double>::quiet_NaN();
    bool hasPeriod() const { return periodFrames > 0.0; }
};

// 周期怎么量：以最大、最小的中间值为界，信号从下往上穿过它算一个周期的起点(前后两点直线插值)，
// 第一个起点到最后一个起点的距离除以周期数。信号要先到过 中间值 ± 峰峰值的 10% 以外才算真的翻过去了，
// 中间值附近的噪声不会被数成很多个周期
Result compute(const std::vector<float> &samples);

} // namespace Measure
