#include "data/edgetrigger.h"

#include <algorithm>
#include <cmath>

#include "data/channelstore.h"

void EdgeTrigger::feed(float value, qint64 frame)
{
    if (!std::isfinite(value)) {  // 这一帧没带这个通道：跳过，也不拿它前面那一帧去插值
        m_hasPrevious = false;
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

    if ((rose && m_edge != Falling) || (fell && m_edge != Rising)) {
        m_last.frame = frame;
        m_last.fraction = 0.0;
        // 上一帧和这一帧连成直线，算电平落在两帧之间的哪里
        if (m_hasPrevious) {
            const double previous = double(m_previous);
            const double span = v - previous;
            if (span != 0.0) {
                const double f = (m_level - previous) / span;  // 0 = 在上一帧，1 = 在这一帧
                if (f > 0.0 && f <= 1.0)
                    m_last.fraction = 1.0 - f;
            }
        }
    }
    m_previous = value;
    m_hasPrevious = true;
}

EdgeTrigger::Hit EdgeTrigger::latest(const ChannelStore &store, int channel, Edge edge, double level,
                                     double hysteresis, qint64 limitFrame)
{
    if (channel < 0 || channel >= store.count())
        return {};
    hysteresis = std::max(0.0, hysteresis);
    const qint64 total = store.totalFrames();
    const qint64 oldest = total - store.bufferedFrames();  // 缓冲区里最老那一帧的编号
    limitFrame = std::min(limitFrame, total - 1);

    const bool sameQuery = channel == m_channel && edge == m_edge && level == m_level && hysteresis == m_hysteresis;
    // 接着上次扫：条件没变，上次扫到的地方还在缓冲区里，要找的范围也没往回退
    if (!sameQuery || m_scannedTo < oldest || limitFrame + 1 < m_scannedTo) {
        m_channel = channel;
        m_edge = edge;
        m_level = level;
        m_hysteresis = hysteresis;
        m_scannedTo = oldest;
        m_riseArmed = m_fallArmed = false;
        m_hasPrevious = false;
        m_last = {};
    }
    if (limitFrame >= m_scannedTo) {
        qint64 frame = m_scannedTo;
        store.channel(channel).samples.forEach(qsizetype(m_scannedTo - oldest), qsizetype(limitFrame + 1 - m_scannedTo),
                                               [&](float value) { feed(value, frame++); });
        m_scannedTo = limitFrame + 1;
    }
    if (m_last.frame < oldest)  // 找到的那一帧已经被新数据挤出缓冲区了
        return {};
    return m_last;
}
