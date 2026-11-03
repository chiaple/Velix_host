#include "data/frameratemeter.h"

#include <QTimer>

#include "data/channelstore.h"

namespace {

constexpr int kSampleIntervalMs = 200;
constexpr qint64 kAverageMs = 5000;  // 用最近 5 秒算平均
constexpr qint64 kMinSpanMs = 500;   // 至少攒够 0.5 秒才给出第一个数
constexpr qint64 kStallMs = 1000;    // 超过 1 秒没有新帧，算"停了"

} // namespace

FrameRateMeter::FrameRateMeter(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
    m_clock.start();
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { addSample(m_clock.elapsed(), m_store->totalFrames()); });
    timer->start(kSampleIntervalMs);
}

void FrameRateMeter::addSample(qint64 ms, qint64 totalFrames)
{
    m_lastSampleMs = ms;
    // 帧数变少了：数据被清空，或者换了数据源，之前测的不算数
    if (totalFrames < m_lastFrames) {
        m_history.clear();
        m_rate = 0.0;
        m_lastChangeMs = -1;
        m_streamStartMs = -1;
        m_lastFrames = totalFrames;
        return;  // 清空不算收到新帧
    }

    if (totalFrames == m_lastFrames) {
        m_streamStartMs = -1;  // 这次采样没有新帧：不算连续了，下次有新帧从头算
        // 没有新帧。停太久了就把记录清掉，但帧率保持；等数据重新来了从头攒，
        // 不然停的这段时间会被算进去，帧率就偏低了
        if (!m_history.isEmpty() && ms - m_history.last().ms > kStallMs)
            m_history.clear();
        return;
    }
    m_lastFrames = totalFrames;
    if (m_streamStartMs < 0)
        m_streamStartMs = ms;  // 一段连续数据从这里开始
    m_lastChangeMs = ms;

    m_history.append({ms, totalFrames});
    // 只留最近 5 秒：去掉最老的那笔之后还够 5 秒，就去掉它
    while (m_history.size() > 2 && ms - m_history.at(1).ms >= kAverageMs)
        m_history.removeFirst();

    const Sample &oldest = m_history.first();
    const qint64 span = ms - oldest.ms;
    if (span >= kMinSpanMs)
        m_rate = double(totalFrames - oldest.frames) * 1000.0 / double(span);
}
