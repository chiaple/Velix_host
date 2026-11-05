#include "data/timewindow.h"

#include <cmath>

#include "data/channelstore.h"

TimeWindow::TimeWindow(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
    m_transitionTimer.setInterval(16);  // 约 60 次 / 秒，跟屏幕刷新差不多
    m_transitionTimer.setTimerType(Qt::PreciseTimer);  // 默认的粗定时器误差 5%，节奏不匀会显得一顿一顿
    connect(&m_transitionTimer, &QTimer::timeout, this, &TimeWindow::onTransitionTick);
    m_zoomTimer.setInterval(16);
    connect(&m_zoomTimer, &QTimer::timeout, this, &TimeWindow::onZoomTick);
    m_scrollTimer.setInterval(16);
    m_scrollTimer.setTimerType(Qt::PreciseTimer);  // 默认的粗定时器误差 5%，节奏不匀会显得一顿一顿
    connect(&m_scrollTimer, &QTimer::timeout, this, &TimeWindow::onScrollTick);
}

double TimeWindow::slideLag() const
{
    if (!m_sliding)
        return 0.0;
    // 跟纵轴平滑、时间轴平滑滚动同一种曲线：一开始最快、然后减速(按时间现算，画的那一刻在哪就画哪)
    return m_slideFrom * std::exp(-double(m_transitionClock.elapsed()) / AxisSmoother::kShrinkMs);
}

double TimeWindow::transitionOpacity() const
{
    if (!m_fading)
        return 1.0;
    const double t = qBound(0.0, double(m_transitionClock.elapsed()) / kFadeMs, 1.0);
    return 0.25 + 0.75 * t;
}

void TimeWindow::zoomBy(double factor, double anchorRatio)
{
    if (!std::isfinite(factor) || factor <= 0.0)
        return;
    if (!m_zoomTimer.isActive())
        m_zoomCurrent = m_zoomTarget = double(m_size);
    const double most = double(qMax(kMinSize, m_store->capacity()));
    m_zoomTarget = qBound(double(kMinSize), m_zoomTarget * factor, most);
    m_zoomAnchor = qBound(0.0, anchorRatio, 1.0);
    m_zoomClock.restart();
    m_zoomTimer.start();
}

void TimeWindow::onZoomTick()
{
    // 一阶低通：每一步走剩下距离的一部分，时间常数 60 ms(约 0.2 秒到位)，屏幕刷新快慢不影响时长
    const double elapsed = double(qMax<qint64>(1, m_zoomClock.restart()));
    m_zoomCurrent += (m_zoomTarget - m_zoomCurrent) * (1.0 - std::exp(-elapsed / 60.0));
    if (std::abs(m_zoomTarget - m_zoomCurrent) < 0.5) {
        m_zoomCurrent = m_zoomTarget;
        m_zoomTimer.stop();
    }
    const qsizetype frames = qsizetype(std::llround(m_zoomCurrent));
    if (frames != m_size)
        zoomTo(frames, m_zoomAnchor);
}

void TimeWindow::zoomTo(qsizetype frames, double anchorRatio)
{
    if (!m_paused) {
        // 实时滚动：右边是「现在」，以最右边为中心，最新的数据一直看得到
        setSize(frames);
        return;
    }
    // 暂停时以鼠标为中心：缩放前后，锚点那一帧停在原来的位置。
    // 位置都按缓冲区里的帧下标算(连续值)：画面左边是 first - fraction(往右挪了零头)，右边是左边 + (count - 1)
    const double ratio = qBound(0.0, anchorRatio, 1.0);
    const Range before = currentRange();
    if (before.count < 2) {
        setSize(frames);
        return;
    }
    const double anchor = double(before.first) - before.fraction + ratio * double(before.count - 1);
    setSize(frames);  // 右边不动、左边伸缩
    const Range after = currentRange();
    const double right = double(after.first) - after.fraction + double(after.count - 1);
    const double wantedRight = anchor + (1.0 - ratio) * double(after.count - 1);
    scrollByFrames(right - wantedRight);  // 正数往更早的数据挪(两头碰到就停住)
}

void TimeWindow::onTransitionTick()
{
    const qint64 elapsed = m_transitionClock.elapsed();
    // 滑和淡入可能一起进行(离得远时)：都走完才算结束
    // 滑到离最新不到万分之一屏(一千像素宽的图上不到 0.1 像素)就算到了
    if (m_sliding && slideLag() < qMax(0.01, double(m_size) * 1e-4))
        m_sliding = false;
    if (m_fading && elapsed >= kFadeMs)
        m_fading = false;
    if (!m_sliding && !m_fading)
        m_transitionTimer.stop();
    emit transitionStep();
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
    if (paused) {
        // 滑到一半又暂停：停在现在看到的位置，不跳回最新
        const double lag = slideLag();
        m_sliding = m_fading = false;
        m_transitionTimer.stop();
        m_paused = true;
        m_pausedTotal = m_store->totalFrames();
        m_scrollBack = 0;
        m_scrollFraction = 0.0;
        scrollByFrames(lag);  // m_paused 已经是 true
        emit changed();
        return;
    }
    // 继续：先算出现在的画面离最新差多少帧，再决定滑过去还是淡入
    double distance = 0.0;
    if (m_paused) {
        const Range range = currentRange();
        distance = double(m_store->bufferedFrames() - (range.first + range.count)) + range.fraction;
    }
    m_paused = false;
    m_pausedTotal = m_store->totalFrames();
    m_scrollBack = 0;
    m_scrollFraction = 0.0;
    m_sliding = m_fading = false;
    if (distance > 0.0) {
        m_sliding = true;
        if (distance <= double(m_size) * kMaxSlideScreens) {
            m_slideFrom = distance;
        } else {
            // 离得太远：真滑过去中间只是一闪。先放到离最新 kFarStartScreens 屏的地方再滑过去，
            // 同时曲线淡入，把开头那一下挪位盖住，看起来是一路滑回最新
            m_slideFrom = double(m_size) * kFarStartScreens;
            m_fading = true;
        }
        m_transitionClock.start();
        m_transitionTimer.start();
    }
    emit changed();
}

void TimeWindow::scrollBy(qint64 frames)
{
    m_scrollTimer.stop();
    // 先按当前数据算出实际翻了多少再加，免得一直往前翻时这个数越攒越大、往回翻要翻很久才动
    setScrollBack(currentRange().scrolledBack + frames);
}

void TimeWindow::scrollByFrames(double frames)
{
    if (!m_paused || !std::isfinite(frames))
        return;
    m_scrollTimer.stop();
    if (applyScrollPosition(scrollPosition() + frames))
        emit changed();
}

double TimeWindow::scrollPosition() const
{
    const Range range = currentRange();
    return double(range.scrolledBack) + range.fraction;
}

bool TimeWindow::applyScrollPosition(double back)
{
    const double maxBack = double(maxScrollBack());
    const double target = qBound(0.0, back, maxBack);
    const double whole = std::floor(target);
    const qint64 frames = qint64(whole);
    const double fraction = frames >= maxScrollBack() ? 0.0 : target - whole;  // 翻到最老的数据就停住，不留零头
    if (frames == m_scrollBack && fraction == m_scrollFraction)
        return false;
    m_scrollBack = frames;
    m_scrollFraction = fraction;
    return true;
}

// 平滑滚动的位置按时间算(跟纵轴平滑一样在画的那一刻现算，定时器快慢不影响位置)。
// 跟纵轴平滑同一种曲线和快慢：一阶低通，一开始最快、然后减速，时间常数 AxisSmoother::kShrinkMs。
// 出发时在 x0、目标 T，过了 t 毫秒：x(t) = T + (x0 - T)·e^(-t / 时间常数)
double TimeWindow::animatedScroll() const
{
    const double t = double(m_scrollClock.elapsed());
    return m_scrollTarget + (m_scrollFrom - m_scrollTarget) * std::exp(-t / m_scrollTau);
}

void TimeWindow::scrollBackSmoothly(double frames, double timeConstantMs)
{
    if (!m_paused || !std::isfinite(frames))
        return;
    // 往暂停之后才进来的新数据翻(往回翻的帧数是负的)：把「暂停那一刻」往后挪，画面不动，再滑过去
    if (frames < 0.0)
        frames += double(movePauseLater(qint64(std::ceil(-frames))));
    // 还在滚：从此刻画面的位置出发，靠向新目标
    const bool moving = m_scrollTimer.isActive();
    m_scrollFrom = moving ? animatedScroll() : scrollPosition();
    m_scrollTarget = qBound(0.0, frames, double(maxScrollBack()));
    m_scrollTau = qMax(1.0, timeConstantMs);
    m_scrollClock.restart();
    if (!moving)
        m_scrollTimer.start();
}

qint64 TimeWindow::movePauseLater(qint64 frames)
{
    frames = qMin(frames, m_store->totalFrames() - m_pausedTotal);  // 最多挪到最新
    if (frames <= 0)
        return 0;
    // 窗口末尾往后挪 frames 帧，往回翻的也多 frames 帧：看的还是同一段，只是换了个起点
    m_pausedTotal += frames;
    m_scrollBack += frames;
    m_scrollFrom += double(frames);
    m_scrollTarget += double(frames);
    return frames;
}

void TimeWindow::setScrollPosition(double frames)
{
    if (!m_paused || !std::isfinite(frames))
        return;
    m_scrollTimer.stop();
    if (frames < 0.0)  // 往暂停之后才进来的新数据翻：把「暂停那一刻」往后挪(画面不动)
        frames += double(movePauseLater(qint64(std::ceil(-frames))));
    if (applyScrollPosition(frames))
        emit changed();
}

void TimeWindow::scrollBySmoothly(double frames)
{
    // 还在滚：在没到位的目标上接着加(连着滚几格，一格一格累上去，不会被现在的位置拖慢)
    scrollBackSmoothly((m_scrollTimer.isActive() ? m_scrollTarget : scrollPosition()) + frames);
}

void TimeWindow::onScrollTick()
{
    if (!m_paused) {
        m_scrollTimer.stop();
        return;
    }
    double position = animatedScroll();
    const bool done = std::abs(m_scrollTarget - position) < 0.01;  // 到位：离目标不到 0.01 帧
    if (done)
        position = m_scrollTarget;
    m_scrollTimer.stop();  // 先停：applyScrollPosition 存的是定下来的位置，currentRange 不再现算
    applyScrollPosition(position);
    if (!done)
        m_scrollTimer.start();
    emit changed();  // 催着重画：画的时候 currentRange 按那一刻的时间算位置
}

void TimeWindow::setScrollBack(qint64 frames)
{
    if (!m_paused)
        return;
    m_scrollTimer.stop();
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
        qint64 back = m_scrollBack;
        double fraction = m_scrollFraction;
        if (m_scrollTimer.isActive()) {  // 平滑滚动中：按此刻的时间算位置(见 animatedScroll)
            const double position = qBound(0.0, animatedScroll(), double(maxBack));
            back = qint64(std::floor(position));
            fraction = position - std::floor(position);
        }
        range.scrolledBack = qBound<qint64>(0, back, maxBack);
        if (range.scrolledBack < maxBack)  // 再往回挪零点几帧，前面得还有一帧可画
            range.fraction = fraction;
        end -= range.scrolledBack;
    } else if (m_sliding) {
        // 继续后正在滑向最新：末尾比最新还差 lag 帧(整数部分挪窗口，零头交给 fraction)
        const double lag = slideLag();
        const qint64 maxBack = qMax<qint64>(0, end - m_size);
        const qint64 whole = qint64(std::floor(lag));
        end -= qMin(whole, maxBack);
        range.fraction = whole < maxBack ? lag - std::floor(lag) : 0.0;
    }

    range.count = qMin(m_size, qsizetype(end));
    range.first = qsizetype(end) - range.count;
    if (range.first == 0)
        range.fraction = 0.0;  // 前面没有帧可补了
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
