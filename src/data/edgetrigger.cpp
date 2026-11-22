#include "data/edgetrigger.h"

#include <algorithm>
#include <cmath>

#include "data/channelstore.h"

void EdgeTrigger::feed(float value, qint64 frame)
{
    if (!std::isfinite(value)) {  // 这一帧没带这个通道：跳过，也不拿它前面那一帧去插值
        m_hasPrevious = false;
        m_riseTime = m_fallTime = -1.0;  // 断开了：脉宽量不准，从下一次穿过重新量
        return;
    }
    const double v = double(value);
    // 上升沿：先到过 电平 − 回差 以下(m_riseArmed)，再到电平或以上，算一次。下降沿反过来
    const bool rose = m_riseArmed && v >= m_level;
    const bool fell = m_fallArmed && v <= m_level;
    if (rose)
        m_riseArmed = false;
    if (fell)
        m_fallArmed = false;
    if (v < m_level - m_hysteresis)
        m_riseArmed = true;
    if (v > m_level + m_hysteresis)
        m_fallArmed = true;

    // 真正穿过电平的时刻在这一帧之前多少(0 ~ 1)：上一帧和这一帧连成直线，算电平落在两帧之间的哪里
    double fraction = 0.0;
    if ((rose || fell) && m_hasPrevious) {
        const double previous = double(m_previous);
        const double span = v - previous;
        if (span != 0.0) {
            const double f = (m_level - previous) / span;  // 0 = 在上一帧，1 = 在这一帧
            if (f > 0.0 && f <= 1.0)
                fraction = 1.0 - f;
        }
    }
    const double when = double(frame) - fraction;
    auto widthOk = [this](double width) {
        return m_condition == Longer ? width > m_width : width < m_width;
    };
    bool hit = false;
    if (m_condition == AnyWidth) {
        hit = (rose && m_edge != Falling) || (fell && m_edge != Rising);
    } else {
        // 一段脉冲结束时量它多宽：正脉冲在下降沿结束，负脉冲在上升沿结束
        if (fell && m_edge != Falling && m_riseTime >= 0.0 && widthOk(when - m_riseTime))
            hit = true;
        if (rose && m_edge != Rising && m_fallTime >= 0.0 && widthOk(when - m_fallTime))
            hit = true;
    }
    if (rose)
        m_riseTime = when;
    if (fell)
        m_fallTime = when;
    if (hit) {
        m_last.frame = frame;
        m_last.fraction = fraction;
    }
    m_previous = value;
    m_hasPrevious = true;
}

bool EdgeTrigger::Slope::active() const
{
    return condition != AnySlope && std::isfinite(frames) && frames > 0.0 && std::isfinite(otherLevel);
}

void EdgeTrigger::feedSlope(float value, qint64 frame)
{
    if (!std::isfinite(value)) {
        m_hasPrevious = false;
        m_lowUpTime = m_highDownTime = -1.0;
        return;
    }
    const double v = double(value);
    if (!m_hasPrevious) {
        m_previous = value;
        m_hasPrevious = true;
        return;
    }
    const double previous = double(m_previous);
    const double low = std::min(m_level, m_slope.otherLevel);
    const double high = std::max(m_level, m_slope.otherLevel);
    // 穿过 threshold 的时刻(帧编号带小数)和这一帧之前多少帧(给 Hit::fraction)
    auto crossing = [&](double threshold, double *fraction) {
        const double f = (threshold - previous) / (v - previous);  // 0 = 上一帧，1 = 这一帧
        *fraction = 1.0 - std::clamp(f, 0.0, 1.0);
        return double(frame) - *fraction;
    };
    auto ok = [this](double duration) {
        return m_slope.condition == Faster ? duration < m_slope.frames : duration > m_slope.frames;
    };
    double fraction = 0.0;
    // 上升：往上穿过低电平开始计时，往上穿过高电平结算；中途往下穿回低电平作废
    if (previous < low && v >= low)
        m_lowUpTime = crossing(low, &fraction);
    if (previous >= low && v < low)
        m_lowUpTime = -1.0;
    if (previous < high && v >= high) {
        const double when = crossing(high, &fraction);
        if (m_edge != Falling && m_lowUpTime >= 0.0 && ok(when - m_lowUpTime)) {
            m_last.frame = frame;
            m_last.fraction = fraction;
        }
        m_lowUpTime = -1.0;
        m_highDownTime = -1.0;
    }
    // 下降：往下穿过高电平开始计时，往下穿过低电平结算
    if (previous > high && v <= high)
        m_highDownTime = crossing(high, &fraction);
    if (previous <= high && v > high)
        m_highDownTime = -1.0;
    if (previous > low && v <= low) {
        const double when = crossing(low, &fraction);
        if (m_edge != Rising && m_highDownTime >= 0.0 && ok(when - m_highDownTime)) {
            m_last.frame = frame;
            m_last.fraction = fraction;
        }
        m_highDownTime = -1.0;
    }
    m_previous = value;
}

EdgeTrigger::Hit EdgeTrigger::latest(const ChannelStore &store, int channel, Edge edge, double level,
                                     double hysteresis, qint64 limitFrame, WidthCondition condition, double widthFrames,
                                     const Slope &slope)
{
    if (!std::isfinite(widthFrames) || widthFrames <= 0.0)
        condition = AnyWidth;
    const Slope activeSlope = slope.active() ? slope : Slope{};
    if (activeSlope.active())
        condition = AnyWidth;
    if (channel < 0 || channel >= store.count())
        return {};
    hysteresis = std::max(0.0, hysteresis);
    const qint64 total = store.totalFrames();
    const qint64 oldest = total - store.bufferedFrames();  // 缓冲区里最老那一帧的编号
    limitFrame = std::min(limitFrame, total - 1);

    const bool sameQuery = channel == m_channel && edge == m_edge && level == m_level && hysteresis == m_hysteresis
        && condition == m_condition && (condition == AnyWidth || widthFrames == m_width)
        && activeSlope.condition == m_slope.condition
        && (!activeSlope.active() || (activeSlope.otherLevel == m_slope.otherLevel && activeSlope.frames == m_slope.frames));
    // 接着上次扫：条件没变，上次扫到的地方还在缓冲区里，要找的范围也没往回退
    if (!sameQuery || m_scannedTo < oldest || limitFrame + 1 < m_scannedTo) {
        m_channel = channel;
        m_edge = edge;
        m_level = level;
        m_hysteresis = hysteresis;
        m_condition = condition;
        m_width = widthFrames;
        m_slope = activeSlope;
        m_scannedTo = oldest;
        m_riseArmed = m_fallArmed = false;
        m_riseTime = m_fallTime = -1.0;
        m_lowUpTime = m_highDownTime = -1.0;
        m_hasPrevious = false;
        m_last = {};
    }
    if (limitFrame >= m_scannedTo) {
        qint64 frame = m_scannedTo;
        store.channel(channel).samples.forEach(qsizetype(m_scannedTo - oldest), qsizetype(limitFrame + 1 - m_scannedTo),
                                               [&](float value) {
                                                   if (m_slope.active())
                                                       feedSlope(value, frame++);
                                                   else
                                                       feed(value, frame++);
                                               });
        m_scannedTo = limitFrame + 1;
    }
    if (m_last.frame < oldest)  // 找到的那一帧已经被新数据挤出缓冲区了
        return {};
    return m_last;
}
