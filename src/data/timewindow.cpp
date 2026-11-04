#include "data/timewindow.h"

#include <cmath>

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

void TimeWindow::setFrameIntervalUs(double microseconds)
{
    // NaN、负数都当成没设；std::isfinite 挡住 inf
    const double value = std::isfinite(microseconds) ? qBound(0.0, microseconds, kMaxFrameIntervalUs) : 0.0;
    if (value == m_frameIntervalUs)
        return;
    m_frameIntervalUs = value;
    emit changed();
}

void TimeWindow::setPaused(bool paused)
{
    m_paused = paused;
    m_pausedTotal = m_store->totalFrames();
    m_scrollBack = 0;
    m_scrollFraction = 0.0;
    emit changed();
}

void TimeWindow::scrollBy(qint64 frames)
{
    // 先按当前数据算出实际翻了多少再加，免得一直往前翻时这个数越攒越大、往回翻要翻很久才动
    setScrollBack(currentRange().scrolledBack + frames);
}

void TimeWindow::scrollByFrames(double frames)
{
    if (!m_paused || !std::isfinite(frames))
        return;
    const Range range = currentRange();
    const double maxBack = double(maxScrollBack());
    const double target = qBound(0.0, double(range.scrolledBack) + range.fraction + frames, maxBack);
    const double whole = std::floor(target);
    const qint64 back = qint64(whole);
    const double fraction = back >= maxScrollBack() ? 0.0 : target - whole;  // 翻到最老的数据就停住，不留零头
    if (back == m_scrollBack && fraction == m_scrollFraction)
        return;
    m_scrollBack = back;
    m_scrollFraction = fraction;
    emit changed();
}

void TimeWindow::setScrollBack(qint64 frames)
{
    if (!m_paused)
        return;
    m_scrollBack = qBound<qint64>(0, frames, maxScrollBack());
    m_scrollFraction = 0.0;
    emit changed();
}

namespace {

// 窗口的末尾在缓冲区里的位置(还没算往回翻)。
// 暂停之后又来了多少帧，末尾就往回退多少；暂停时点了清空，total 会比暂停时还小，按 0 算
qint64 windowEnd(qint64 total, qsizetype buffered, bool paused, qint64 pausedTotal)
{
    const qint64 lag = paused ? qMax<qint64>(0, total - pausedTotal) : 0;
    return qMax<qint64>(0, buffered - lag);
}

} // namespace

qint64 TimeWindow::maxScrollBack() const
{
    const qint64 end = windowEnd(m_store->totalFrames(), m_store->bufferedFrames(), m_paused, m_pausedTotal);
    return qMax<qint64>(0, end - m_size);
}

TimeWindow::Range TimeWindow::currentRange() const
{
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();
    qint64 end = windowEnd(total, buffered, m_paused, m_pausedTotal);

    // 往回翻：窗口整体往前挪，最多挪到窗口左边碰到最老的数据
    Range range;
    if (m_paused) {
        const qint64 maxBack = maxScrollBack();
        range.scrolledBack = qBound<qint64>(0, m_scrollBack, maxBack);
        if (range.scrolledBack < maxBack)  // 再往回挪零点几帧，前面得还有一帧可画
            range.fraction = m_scrollFraction;
        end -= range.scrolledBack;
    }

    range.count = qMin(m_size, qsizetype(end));
    range.first = qsizetype(end) - range.count;
    range.firstFrameNumber = total - buffered + range.first;
    return range;
}

void TimeWindow::setCursorsShown(bool shown)
{
    if (shown == m_cursorsShown)
        return;
    if (shown) {
        if (!m_paused)
            setPaused(true);
        const Range range = currentRange();
        m_cursorFrame[CursorA] = range.firstFrameNumber + range.count / 3;
        m_cursorFrame[CursorB] = range.firstFrameNumber + range.count * 2 / 3;
    }
    m_cursorsShown = shown;
    emit changed();
}

void TimeWindow::setCursorFrame(Cursor cursor, qint64 frame)
{
    // 不能放到第 0 帧之前，也不能放到还没收到的帧上
    frame = qBound<qint64>(0, frame, qMax<qint64>(0, m_store->totalFrames() - 1));
    if (frame == m_cursorFrame[cursor])
        return;
    m_cursorFrame[cursor] = frame;
    emit changed();
}
