#include "data/timewindow.h"

#include "data/channelstore.h"

TimeWindow::TimeWindow(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
}

void TimeWindow::setSize(qsizetype frames)
{
    const qsizetype size = qBound(kMinSize, frames, qMax(kMinSize, m_store->capacity()));
    if (size == m_size)
        return;  // 没变就不发信号，免得下拉框和滚轮互相触发
    m_size = size;
    emit changed();
}

void TimeWindow::setPaused(bool paused)
{
    m_paused = paused;
    m_pausedTotal = m_store->totalFrames();
    m_scrollBack = 0;
    emit changed();
}

void TimeWindow::scrollBy(qint64 frames)
{
    if (!m_paused)
        return;
    // 先按当前数据算出实际翻了多少再存，免得一直往前翻时这个数越攒越大、往回翻要翻很久才动
    m_scrollBack = qMax<qint64>(0, currentRange().scrolledBack + frames);
    emit changed();
}

TimeWindow::Range TimeWindow::currentRange() const
{
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();

    // 暂停之后又来了多少帧，窗口就往回退多少。
    // 暂停时点了清空，total 会比暂停时还小，按 0 算；退得比缓冲区还多，说明那段数据已经被覆盖了
    const qint64 lag = m_paused ? qMax<qint64>(0, total - m_pausedTotal) : 0;
    qint64 end = qMax<qint64>(0, buffered - lag);

    // 往回翻：窗口整体往前挪，最多挪到窗口左边碰到最老的数据
    Range range;
    if (m_paused) {
        range.scrolledBack = qBound<qint64>(0, m_scrollBack, qMax<qint64>(0, end - m_size));
        end -= range.scrolledBack;
    }

    range.count = qMin(m_size, qsizetype(end));
    range.first = qsizetype(end) - range.count;
    range.firstFrameNumber = total - buffered + range.first;
    return range;
}
