#pragma once

#include <algorithm>

// 只平滑圆弧位置。读数、警戒判断始终使用真实值。
class GaugeArc
{
public:
    double position() const { return m_position; }
    void reset() { m_valid = false; }

    bool advance(double target, double elapsedMs, bool frozen)
    {
        const double previous = m_position;
        target = std::clamp(target, 0.0, 1.0);
        if (!m_valid || frozen) {
            m_valid = true;
            m_position = m_target = target;
        } else {
            if (target != m_target) {
                m_start = m_position;
                m_target = target;
                m_elapsed = 0;
            }
            if (m_position != m_target) {
                m_elapsed += std::max(0.0, elapsedMs);
                const double remaining = std::max(0.0, 1.0 - m_elapsed / 240.0);
                m_position = m_target + (m_start - m_target) * remaining * remaining;
            }
        }
        return previous != m_position;
    }

private:
    bool m_valid = false;
    double m_position = 0, m_start = 0, m_target = 0, m_elapsed = 0;
};
