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
    // 重连时累计帧数可能继续增长，不能拿上一次连接的速率校准新数据。
    const auto reset = [this] {
        m_history.clear();
        m_lastFrames = m_store->sampledFrames();
        m_lastChangeMs = -1;
        m_rate = 0.0;
    };
    connect(store, &ChannelStore::liveSessionStarted, this, reset);
    connect(store, &ChannelStore::dataCleared, this, reset);
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { addSample(m_clock.elapsed(), m_store->sampledFrames()); });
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
        m_lastFrames = totalFrames;
        return;  // 清空不算收到新帧
    }

    if (totalFrames == m_lastFrames) {
        // 没有新帧。停太久了就把记录清掉，但帧率保持；等数据重新来了从头攒，
        // 不然停的这段时间会被算进去，帧率就偏低了
        if (!m_history.isEmpty() && ms - m_history.last().ms > kStallMs)
            m_history.clear();
        return;
    }
    m_lastFrames = totalFrames;
    m_lastChangeMs = ms;

    m_history.append({ms, totalFrames});
    // 只留最近 5 秒：去掉最老的那笔之后还够 5 秒，就去掉它
    while (m_history.size() > 2 && ms - m_history.at(1).ms >= kAverageMs)
        m_history.removeFirst();

    const Sample &oldest = m_history.first();
    const qint64 span = ms - oldest.ms;
    if (span >= kMinSpanMs) {
        const bool first = m_rate == 0.0;
        m_rate = double(totalFrames - oldest.frames) * 1000.0 / double(span);
        if (first)
            emit firstRateAvailable(m_rate);
    }
}
