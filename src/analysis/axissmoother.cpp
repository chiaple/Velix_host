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

void AutoRangeTarget::update(double dataLow, double dataHigh)
{
    const double span = std::max(dataHigh - dataLow, 0.0);
    auto setTarget = [&](double padding) {
        m_low = dataLow - span * padding;
        m_high = dataHigh + span * padding;
        m_valid = true;
    };
    if (!m_valid || !m_hysteresis || !std::isfinite(m_low) || !std::isfinite(m_high)) {
        setTarget(kPadding);
        return;
    }
    if (dataLow < m_low || dataHigh > m_high) {
        setTarget(kGrowPadding);
        return;
    }
    if (span < (m_high - m_low) * kShrinkRatio)
        setTarget(kPadding);
}

bool ZoomSmoother::zoom(double low, double high, double center, double factor)
{
    const double fromLow = m_active ? m_targetLow : low;
    const double fromHigh = m_active ? m_targetHigh : high;
    const double newLow = center - (center - fromLow) * factor;
    const double newHigh = center + (fromHigh - center) * factor;
    // 范围太小(放大过头)或者不合法就不改。!(a > b) 的写法也能挡住 NaN
    if (!(newHigh - newLow > 1e-9 * std::max({1.0, std::abs(newLow), std::abs(newHigh)})) || !std::isfinite(newLow)
        || !std::isfinite(newHigh))
        return false;
    m_targetLow = newLow;
    m_targetHigh = newHigh;
    m_active = true;
    return true;
}

bool ZoomSmoother::step(double &low, double &high, double elapsedMs)
{
    if (!m_active)
        return false;
    const double k = 1.0 - std::exp(-std::max(0.0, elapsedMs) / kZoomMs);
    low += (m_targetLow - low) * k;
    high += (m_targetHigh - high) * k;
    // 离目标不到范围的万分之一：画出来差不到一个像素，直接到位
    const double close = (m_targetHigh - m_targetLow) * 1e-4;
    if (std::abs(m_targetLow - low) < close && std::abs(m_targetHigh - high) < close) {
        low = m_targetLow;
        high = m_targetHigh;
        m_active = false;
    }
    return m_active;
}
