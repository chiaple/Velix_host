#include "analysis/axissmoother.h"

#include <algorithm>
#include <cmath>

void AxisSmoother::setCurrent(double low, double high)
{
    m_low = low;
    m_high = high;
    m_valid = true;
}

bool AxisSmoother::step(double targetLow, double targetHigh, double elapsedMs)
{
    if (!m_valid || !m_enabled || !std::isfinite(m_low) || !std::isfinite(m_high)) {
        setCurrent(targetLow, targetHigh);
        return false;
    }

    // 一条边往外扩(上边往上、下边往下)用快的时间常数，往里收用慢的
    auto approach = [elapsedMs](double current, double target, bool growing) {
        const double tau = growing ? kGrowMs : kShrinkMs;
        const double k = 1.0 - std::exp(-std::max(0.0, elapsedMs) / tau);
        return current + (target - current) * k;
    };
    m_high = approach(m_high, targetHigh, targetHigh > m_high);
    m_low = approach(m_low, targetLow, targetLow < m_low);

    // 离目标不到整个范围的千分之一：画出来差不到一个像素，直接到位，不再一直重画
    const double close = std::max(targetHigh - targetLow, 1e-12) * 1e-3;
    const bool lowDone = std::abs(m_low - targetLow) < close;
    const bool highDone = std::abs(m_high - targetHigh) < close;
    if (lowDone)
        m_low = targetLow;
    if (highDone)
        m_high = targetHigh;
    return !(lowDone && highDone);
}
