#include "data/timewindow.h"

#include "data/channelstore.h"

TimeWindow::TimeWindow(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
}

void TimeWindow::setSize(qsizetype frames)
{
    m_size = qMax<qsizetype>(2, frames);
    emit changed();
}

void TimeWindow::setPaused(bool paused)
{
    m_paused = paused;
    m_pausedTotal = m_store->totalFrames();
    emit changed();
}

TimeWindow::Range TimeWindow::currentRange() const
{
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();

    // 暂停之后又来了多少帧，窗口就往回退多少。
    // 暂停时点了清空，total 会比暂停时还小，按 0 算；退得比缓冲区还多，说明那段数据已经被覆盖了
    const qint64 lag = m_paused ? qMax<qint64>(0, total - m_pausedTotal) : 0;
    const auto end = qsizetype(qMax<qint64>(0, buffered - lag));

    Range range;
    range.count = qMin(m_size, end);
    range.first = end - range.count;
    range.firstFrameNumber = total - buffered + range.first;
    return range;
}
