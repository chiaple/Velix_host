#include "data/timewindow.h"

#include <algorithm>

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
    m_triggerTimer.setInterval(16);
    connect(&m_triggerTimer, &QTimer::timeout, this, &TimeWindow::pollSingleTrigger);

    // 仅在实时连接打开期间补空白，文件回放、暂停查看和断开均不依赖墙钟推进视图。
    m_gapTimer.setInterval(20);
    connect(&m_gapTimer, &QTimer::timeout, this, &TimeWindow::advanceGap);
    connect(store, &ChannelStore::liveSessionStarted, this, [this] {
        // 保留历史分段的原有间隔，新连接单独测量帧率。
        m_measuredUs = 0.0;
        const qint64 start = m_store->totalFrames();
        if (start > 0 && !m_segments.isEmpty() && m_segments.lastKey() < start) {
            const double step = m_segments.last().step;
            const double origin = segmentTime(start - 1) + step;
            const double nextStep = m_timestampChannel.isEmpty() && m_frameIntervalUs > 0
                ? m_frameIntervalUs * 1e-6 : step;
            m_segments.insert(start, {origin, nextStep});
            while (m_segments.size() > 1 && std::next(m_segments.cbegin()).key() <= start - m_store->bufferedFrames())
                m_segments.erase(m_segments.begin());
        }
        resetGapClock();
        m_gapTimer.start();
    });

    // 缓冲区改小了：显示的点数不能比它多。改大了「显示多少」下拉框里能选的也变多，发 changed 让它重新列
    connect(m_store, &ChannelStore::capacityChanged, this, [this] {
        m_size = qBound(kMinSize, m_size, qMax(kMinSize, m_store->capacity()));
        emit changed();
    });
    // 接收帧号重新从零开始：旧暂停锚点与单次触发的等待起点不能沿用。
    // 保持用户的暂停状态；新数据照常接收，点「继续」后才能重新显示和触发。
    connect(m_store, &ChannelStore::dataCleared, this, [this] {
        m_segments.clear();
        m_measuredUs = 0.0;
        m_receipts.clear();
        m_lastStepUs = 0;
        resetGapClock();
        m_presentationTimeCached = false;
        m_liveScroll = {};
        m_remoteScroll = {};
        m_scrollPresentation.reset(m_store->totalFrames(), m_presentationClock.isValid()
            ? m_presentationClock.nsecsElapsed() / 1e6 : 0.0);
        m_scrollTimer.stop();
        m_zoomTimer.stop();
        m_transitionTimer.stop();
        m_sliding = m_fading = m_captureAnimating = false;
        m_pausedTotal = m_store->totalFrames();
        m_scrollBack = 0;
        m_scrollFraction = 0.0;
        m_scrollFrom = m_scrollTarget = 0.0;
        m_armFrame = m_store->totalFrames();
        m_singleFired = false;
        m_triggerMarker = std::numeric_limits<double>::quiet_NaN();
        m_triggerState = !m_trigger.enabled ? TriggerState::Off
                         : m_trigger.mode == Trigger::Auto ? TriggerState::Rolling : TriggerState::Waiting;
        m_triggerScanner.reset();
        updateTriggerTimer();
        emit changed();
    });
    // 数据清空、换了数据源：帧号从头数，以前找到的触发作废
    connect(m_store, &ChannelStore::channelsChanged, this, [this] { m_triggerScanner.reset(); });
    // 删了 / 插了一个 function 通道，后面的通道编号都挪了一位：触发看的通道跟着挪，被删的就是它时关掉触发
    connect(m_store, &ChannelStore::virtualChannelRemoved, this, [this](int index) {
        if (m_trigger.channel == index) {
            Trigger t = m_trigger;
            t.enabled = false;
            t.channel = -1;
            setTrigger(t);
        } else if (m_trigger.channel > index) {
            --m_trigger.channel;
        }
    });
    connect(m_store, &ChannelStore::virtualChannelInserted, this, [this](int index) {
        if (m_trigger.channel >= index)
            ++m_trigger.channel;
    });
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
    // 离目标不到千分之二(或半个点)就直接到位：最后那一截每次只差一两个点，画面上看不出在动，
    // 可是点数一变每个波形图都要整张重画，拖着几百毫秒，缩放快结束时就显得卡一下
    if (std::abs(m_zoomTarget - m_zoomCurrent) < std::max(0.5, m_zoomTarget * 0.002)) {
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

double TimeWindow::captureEnd() const
{
    // 与“继续回到最新”共用时间常数和指数减速曲线：约 0.9 秒走完 95%。
    const double remaining = std::exp(-double(m_captureClock.elapsed()) / AxisSmoother::kShrinkMs);
    return m_captureTargetEnd + (m_captureFromEnd - m_captureTargetEnd) * remaining;
}

void TimeWindow::onTransitionTick()
{
    // 滑和淡入可能一起进行(离得远时)：都走完才算结束
    // 滑到离最新不到万分之一屏(一千像素宽的图上不到 0.1 像素)就算到了
    if (m_sliding && slideLag() < qMax(0.01, double(m_size) * 1e-4))
        m_sliding = false;
    if (m_fading && m_transitionClock.elapsed() >= kFadeMs)
        m_fading = false;
    if (m_captureAnimating && std::abs(captureEnd() - m_captureTargetEnd) < qMax(0.01, double(m_size) * 1e-4))
        m_captureAnimating = false;
    if (!m_sliding && !m_fading && !m_captureAnimating)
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
    intervalChanged();
}

void TimeWindow::setTiming(Timing timing)
{
    if (!m_timestampChannel.isEmpty())
        timing = Timing::Manual;
    if (timing == m_timing)
        return;
    m_timing = timing;
    intervalChanged();
}

void TimeWindow::noteReceivedBatch(double monotonicSeconds)
{
    if (!m_gapTimer.isActive() || m_externalFrameClock || !std::isfinite(monotonicSeconds))
        return;
    const qint64 last = m_store->totalFrames() - 1;
    if (last < 0 || (!m_receipts.empty() && last <= m_receipts.back().frame))
        return;
    if (m_receipts.empty()) {
        m_receiptOrigin = monotonicSeconds;
        m_receipts.push_back({last, 0.0});
        return;
    }
    // 首批之前没有参考点，按前两批之间的平均间隔推算首批的起点。
    if (m_receipts.size() == 1) {
        auto &first = m_receipts.front();
        const double step = std::max(1e-9, (monotonicSeconds - m_receiptOrigin) / (last - first.frame));
        first.seconds = first.frame * step;
        m_receiptOrigin -= first.seconds;
    }
    const double seconds = std::max(m_receipts.back().seconds + 1e-9, monotonicSeconds - m_receiptOrigin);
    m_receipts.push_back({last, seconds});
    // 缓冲区最老一帧的左边留一个点，供插值。
    const qint64 oldest = m_store->totalFrames() - m_store->bufferedFrames();
    while (m_receipts.size() > 2 && m_receipts[1].frame <= oldest)
        m_receipts.pop_front();
}

double TimeWindow::receiveTime(double frame) const
{
    const auto &last = m_receipts.back();
    if (frame > last.frame && fixedStepUs() > 0.0)
        return last.seconds + (frame - last.frame) * fixedStepUs() * 1e-6;
    auto right = std::lower_bound(m_receipts.begin() + 1, m_receipts.end(), frame,
                                  [](const Receipt &r, double f) { return r.frame < f; });
    if (right == m_receipts.end())
        --right;
    const auto &left = *(right - 1);
    return left.seconds + (frame - left.frame) * (right->seconds - left.seconds) / (right->frame - left.frame);
}

void TimeWindow::updateMeasuredRate(double framesPerSecond)
{
    // 只跟随本机实时采集。暂停时固定游标读数，文件回放和远程镜像使用源时间。
    if (!m_gapTimer.isActive() || m_externalFrameClock || m_paused
        || !std::isfinite(framesPerSecond) || framesPerSecond <= 0.0)
        return;
    const double us = std::min(1e6 / framesPerSecond, kMaxFrameIntervalUs);
    if (us == m_measuredUs)
        return;
    // 各模式共用本次采集的最近有效值。仅缓存时无需刷新时间轴。
    m_measuredUs = us;
    if (usingMeasuredRate() && !hasTimestamp())
        intervalChanged();
}

void TimeWindow::intervalChanged()
{
    const double value = fixedStepUs();
    // 断开后切换模式也应更新最近一段的游标读数，保留更早连接的时间轴。
    if (!m_segments.isEmpty() && value > 0 && (m_gapTimer.isActive() || m_timestampChannel.isEmpty()))
        m_segments.last().step = value * 1e-6;
    emit changed();
}

void TimeWindow::setTimestampChannel(const QString &channel, double unitUs, std::optional<Timing> fallback)
{
    const QString name = channel.trimmed();
    const double unit = std::isfinite(unitUs) && unitUs > 0.0 ? unitUs : 1000.0;
    if (name.isEmpty())
        fallback.reset();
    const bool channelChanged = name != m_timestampChannel || unit != m_timestampUnitUs;
    if (!channelChanged && fallback == m_timestampFallback)
        return;
    if (channelChanged) {
        m_segments.clear();
        m_lastStepUs = 0;
    }
    m_timestampFallback = fallback;
    if (!name.isEmpty() || !m_timestampChannel.isEmpty())
        m_timing = Timing::Manual;
    m_timestampChannel = name;
    m_timestampUnitUs = unit;
    emit changed();
}

int TimeWindow::timestampIndex() const
{
    return m_timestampChannel.isEmpty() ? -1 : m_store->findChannel(m_timestampChannel);
}

bool TimeWindow::hasTimestamp() const
{
    const int index = timestampIndex();
    if (index < 0)
        return false;
    const qint64 total = m_store->totalFrames();
    if (m_store->bufferedFrames() < 2 || !std::isfinite(m_store->valueAt(index, total - 1)))
        return false;
    if (!m_timestampFallback)
        return true;
    // 启用显式回退时，停住或倒退的时间戳也不能当作有效时间轴。
    const float previous = m_store->valueAt(index, total - 2);
    return total - 2 >= m_store->sessionStart() && std::isfinite(previous)
           && m_store->valueAt(index, total - 1) > previous;
}

double TimeWindow::frameIntervalUs() const
{
    if (hasReceiveTimes() && !usingMeasuredRate()) {
        const auto &a = m_receipts.front();
        const auto &b = m_receipts.back();
        return (b.seconds - a.seconds) * 1e6 / (b.frame - a.frame);
    }
    if (!hasTimestamp())
        return fixedStepUs();
    // 最近约 1000 帧的头尾时间戳：平均每帧多久。头上那一帧可能没值(NaN)，往后找一个有值的
    const int index = timestampIndex();
    const qint64 last = m_store->totalFrames() - 1;
    const qint64 oldest = last + 1 - m_store->bufferedFrames();
    const float end = m_store->valueAt(index, last);
    for (qint64 first = std::max({oldest, last - 1000, m_store->sessionStart()}); first < last; ++first) {
        const float start = m_store->valueAt(index, first);
        if (std::isfinite(start)) {
            const double us = (double(end) - double(start)) * m_timestampUnitUs / double(last - first);
            return us > 0.0 ? std::min(us, kMaxFrameIntervalUs) : fixedStepUs();
        }
    }
    return m_lastStepUs > 0 ? m_lastStepUs : fixedStepUs();
}

double TimeWindow::segmentTime(qint64 frame) const
{
    auto it = m_segments.upperBound(frame);
    if (it != m_segments.cbegin())
        --it;
    if (it->stampIndex >= 0) {
        const float stamp = m_store->valueAt(it->stampIndex, frame);
        if (std::isfinite(stamp))
            return double(stamp) * m_timestampUnitUs * 1e-6 + it->stampOffset;
    }
    return it->origin + (frame - it.key()) * it->step;
}

double TimeWindow::timeOfFrame(double frame) const
{
    if (hasReceiveTimes())
        return receiveTime(frame);
    if (m_timestampFallback && !hasTimestamp())
        return frame * fixedStepUs() * 1e-6;
    if (!m_segments.isEmpty()) {
        const auto f = qint64(std::floor(frame));
        const double a = segmentTime(f);
        return frame == f ? a : a + (frame - f) * (segmentTime(f + 1) - a);
    }
    if (!hasTimestamp())
        return frame * fixedStepUs() * 1e-6;
    const int index = timestampIndex();
    const double unit = m_timestampUnitUs * 1e-6;
    const qint64 below = qint64(std::floor(frame));
    const float a = m_store->valueAt(index, below);
    const double t = frame - double(below);
    if (t <= 0.0 && std::isfinite(a))
        return double(a) * unit;
    const float b = m_store->valueAt(index, below + 1);
    if (std::isfinite(a) && std::isfinite(b))
        return (double(a) + (double(b) - double(a)) * t) * unit;
    // 这一帧没时间戳(还没收到、被挤出缓冲区、那一帧没带)：从最近一个有值的帧按平均间隔推
    const double step = frameIntervalUs() * 1e-6;
    const qint64 total = m_store->totalFrames();
    const qint64 oldest = total - m_store->bufferedFrames();
    const qint64 anchor = std::clamp<qint64>(below, oldest, total - 1);
    for (qint64 i = 0; i < 64; ++i) {
        for (const qint64 f : {anchor - i, anchor + i}) {
            const float v = m_store->valueAt(index, f);
            if (std::isfinite(v))
                return double(v) * unit + (frame - double(f)) * step;
        }
    }
    return frame * step;
}

double TimeWindow::frameOfTime(double seconds, qint64 firstFrame, qint64 lastFrame) const
{
    if (!hasReceiveTimes() && m_segments.isEmpty() && !hasTimestamp()) {
        const double step = fixedStepUs() * 1e-6;
        return step > 0.0 ? seconds / step : 0.0;
    }
    // 二分找 seconds 落在哪两帧之间，再插值
    qint64 lo = firstFrame;
    qint64 hi = std::max(firstFrame, lastFrame);
    if (seconds <= timeOfFrame(double(lo)))
        return double(lo);
    if (seconds >= timeOfFrame(double(hi)))
        return double(hi);
    while (hi - lo > 1) {
        const qint64 mid = lo + (hi - lo) / 2;
        if (timeOfFrame(double(mid)) <= seconds)
            lo = mid;
        else
            hi = mid;
    }
    const double a = timeOfFrame(double(lo));
    const double b = timeOfFrame(double(hi));
    return b > a ? double(lo) + (seconds - a) / (b - a) : double(lo);
}

void TimeWindow::setPaused(bool paused)
{
    if (paused && m_paused) return;
    if (paused) {
        // 滑到一半又暂停：停在现在看到的位置，不跳回最新
        const Range shown = currentRange();
        const double lag = double(m_store->totalFrames())
            - (double(shown.firstFrameNumber + shown.count) - shown.fraction);
        m_sliding = m_fading = m_captureAnimating = false;
        m_transitionTimer.stop();
        m_paused = true;
        m_pausedTotal = m_store->totalFrames();
        m_scrollBack = 0;
        m_scrollFraction = 0.0;
        if (tracksLive(m_pausedTotal) && shown.first == 0 && !m_trigger.enabled) {
            m_pausedTotal = shown.firstFrameNumber + shown.count;
            m_scrollFraction = shown.fraction;
        } else if (m_playbackScroll && shown.count < m_size)
            m_pausedTotal = qMin(m_pausedTotal, qint64(std::ceil(double(shown.firstFrameNumber + shown.count) - shown.fraction)));
        else
            scrollByFrames(lag);  // m_paused 已经是 true
        updateTriggerTimer();
        emit changed();
        return;
    }
    // 单次触发：点「继续」就是重新等，只认从现在起的触发
    m_armFrame = m_store->totalFrames();
    m_singleFired = false;
    // 继续：先算出现在的画面离最新差多少帧，再决定滑过去还是淡入
    double distance = 0.0;
    if (m_paused) {
        const Range range = currentRange();
        distance = qMax(0.0, liveEnd() - (double(range.firstFrameNumber + range.count) - range.fraction));
    }
    m_captureAnimating = false;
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
    updateTriggerTimer();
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
    const bool wasCapturing = m_captureAnimating;
    m_captureAnimating = false; // 用户拖动、滚动时接管画面，旧捕获动画不能再推动它。
    if (frames == m_scrollBack && fraction == m_scrollFraction)
        return wasCapturing;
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
    m_captureAnimating = false;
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

void TimeWindow::setPlaybackScrollEnabled(bool enabled)
{
    m_liveScroll = {};
    m_remoteScroll = {};
    m_playbackScroll = enabled;
    m_presentationTimeCached = false;
    m_presentationClock.start();
    m_scrollPresentation.reset(m_store->totalFrames(), 0.0);
    emit changed();
}

void TimeWindow::resetGapClock()
{
    m_lastDataFrame = m_store->totalFrames();
    m_gapFrames = 0;
    m_batchMs = m_observedMs = 0;
    m_sinceData.start();
    m_receivedBatch = false;
}

void TimeWindow::stopLiveSession()
{
    if (!m_gapTimer.isActive())
        return;
    advanceGap();
    m_gapTimer.stop();
    if (m_store->totalFrames() > 0 && m_segments.isEmpty()) {
        const double step = frameIntervalUs() * 1e-6;
        if (step > 0)
            m_segments.insert(0, {0, step, 0, hasTimestamp() ? timestampIndex() : -1});
    }
    m_liveScroll = {};
    m_remoteScroll = {};
    emit changed();
}

void TimeWindow::advanceGap()
{
    if (m_externalFrameClock) return; // 桌面已计入采集空白，网络延迟不能再补一次。
    // 首帧之前的等待不属于采集时间，也不能把上次连接的波形挤出窗口。
    if (!m_receivedBatch)
        return;
    const auto total = m_store->totalFrames();
    if (total != m_lastDataFrame + m_gapFrames) {
        // 持续生成的计算通道已在推进时间，避免重复补帧。
        m_lastDataFrame = total;
        m_gapFrames = 0;
        m_sinceData.start();
        return;
    }
    const double ms = m_sinceData.nsecsElapsed() / 1e6;
    const double interval = hasTimestamp() && m_lastStepUs > 0 ? m_lastStepUs : fixedStepUs();
    const double fallback = m_observedMs > 0 ? m_observedMs : 1000.0;
    const double step = qMax(0.001, interval > 0 ? interval / 1000.0 : fallback);
    // 给低频和成批数据留出到达余量，超出后补齐缺失的时间，不按定时器次数累加。
    if (ms < qMax(120.0, 1.5 * qMax(step, m_batchMs)))
        return;
    const qint64 missing = qint64(ms / step) - m_gapFrames;
    if (missing <= 0)
        return;
    if (m_segments.isEmpty() && hasTimestamp()) {
        const auto last = total - 1;
        m_segments.insert(0, {timeOfFrame(last) - last * step / 1000.0, step / 1000.0, 0, timestampIndex()});
    }
    m_store->appendGap(missing);
    m_gapFrames += missing;
    m_liveScroll = {};
}

void TimeWindow::setExternalFrameClock(bool enabled)
{
    if (m_externalFrameClock == enabled) return;
    m_externalFrameClock = enabled;
    m_liveScroll = {};
    m_remoteScroll = {};
    m_presentationTimeCached = false;
}

void TimeWindow::noteLiveFrames()
{
    if (m_gapTimer.isActive()) {
        const auto count = m_store->totalFrames() - m_lastDataFrame - m_gapFrames;
        if (!m_receivedBatch && count <= 0)
            return;
        if (!m_timestampChannel.isEmpty() && hasTimestamp()) {
            m_lastStepUs = frameIntervalUs();
            if (!m_segments.isEmpty()) {
                auto &segment = m_segments.last();
                if (m_lastStepUs > 0)
                    segment.step = m_lastStepUs * 1e-6;
                if (segment.stampIndex < 0) {
                    const auto last = m_store->totalFrames() - 1;
                    const auto index = timestampIndex();
                    segment.stampOffset = segmentTime(last) - m_store->valueAt(index, last) * m_timestampUnitUs * 1e-6;
                    segment.stampIndex = index;
                }
            }
        }
        if (m_receivedBatch && count > 0 && !m_gapFrames) {
            const double ms = m_sinceData.nsecsElapsed() / 1e6;
            if (ms >= 1.0) {
                m_batchMs = ms;
                m_observedMs = ms / count;
            }
        }
        m_receivedBatch = true;
        m_sinceData.start();
        m_lastDataFrame = m_store->totalFrames();
        m_gapFrames = 0;
    }
    if (m_playbackScroll || m_trigger.enabled) return;
    if (!m_presentationClock.isValid()) m_presentationClock.start();
    m_presentationTimeCached = false;
    const double now = m_presentationClock.nsecsElapsed() / 1e6;
    if (m_externalFrameClock)
        m_remoteScroll.observe(m_store->totalFrames(), now, frameIntervalUs(), m_store->bufferedFrames());
    else
        m_liveScroll.observe(m_store->totalFrames(), now);
}

void TimeWindow::notePlaybackFrames(double recordedMs, double speed)
{
    if (m_playbackScroll) {
        m_presentationTimeCached = false;
        m_scrollPresentation.observe(m_store->totalFrames(), m_presentationClock.nsecsElapsed() / 1e6, recordedMs, speed);
    }
}

void TimeWindow::beginPresentationFrame(quint64 serial)
{
    if (serial == m_displayFrameSerial) return;
    m_displayFrameSerial = serial;
    m_presentationTimeCached = false; // 丢弃唤醒定时器的旧查询，按本次屏幕刷新时刻取快照。
}

double TimeWindow::presentationNow() const
{
    // 一次界面绘制中的所有控件共用同一个时刻，避免上下两幅图因描线耗时而错开。
    if (!m_presentationTimeCached) {
        m_presentationTimeCached = true;
        m_presentationTimeMs = m_presentationClock.nsecsElapsed() / 1e6;
        QMetaObject::invokeMethod(const_cast<TimeWindow *>(this), [this] { m_presentationTimeCached = false; },
            Qt::QueuedConnection);
    }
    return m_presentationTimeMs;
}

double TimeWindow::liveEnd() const
{
    const qint64 total = m_store->totalFrames();
    if (m_trigger.enabled || (!m_playbackScroll && !tracksLive(total))) return double(total);
    const qsizetype buffered = m_store->bufferedFrames();
    double oldest = double(m_store->totalFrames() - buffered);
    // 本地缓存已满时优先保证一屏有效数据。远程端仍需预留显示缓冲，左端不足一屏允许留白。
    if (!m_externalFrameClock && buffered == m_store->capacity()) oldest += double(qMin(m_size, buffered));
    const double now = presentationNow();
    const double end = m_playbackScroll ? m_scrollPresentation.position(now)
                       : m_externalFrameClock ? m_remoteScroll.position(now) : m_liveScroll.position(now);
    return qBound(oldest, end, double(total));
}

double TimeWindow::presentationEnd() const
{
    return (m_playbackScroll || tracksLive(m_store->totalFrames())) && !m_paused && !m_trigger.enabled ? liveEnd()
        : std::numeric_limits<double>::quiet_NaN();
}

qsizetype TimeWindow::displayLag() const
{
    if (!isFrozen())
        return 0;
    const Range range = currentRange();
    return qMax<qsizetype>(0, m_store->bufferedFrames() - (range.first + range.count));
}

TimeWindow::Range TimeWindow::currentRange() const
{
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();
    qint64 end = windowEnd(total, buffered, m_paused, m_pausedTotal);

    // 往回翻：窗口整体往前挪，最多挪到窗口左边碰到最老的数据
    Range range;
    range.smoothLive = !m_trigger.enabled && tracksLive(total);
    if (m_paused) {
        const qint64 maxBack = maxScrollBack();
        qint64 back = m_scrollBack;
        double fraction = m_scrollFraction;
        if (m_captureAnimating || m_scrollTimer.isActive()) {
            const double requested = m_captureAnimating ? double(m_pausedTotal) - captureEnd() : animatedScroll();
            const double position = qBound(0.0, requested, double(maxBack));
            back = qint64(std::floor(position));
            fraction = position - std::floor(position);
        }
        range.scrolledBack = qBound<qint64>(0, back, maxBack);
        if (range.scrolledBack < maxBack || (maxBack == 0 && (total == buffered || m_externalFrameClock)))
            range.fraction = fraction;
        end -= range.scrolledBack;
    } else {
        bool aligned = false;
        if (m_trigger.enabled && m_trigger.mode == Trigger::Single) {
            // 绘制不能抢先切到候选位置，否则捕获时已经丢失过渡起点。
            // 单次触发由 pollSingleTrigger 锁定，等待期间正常显示恢复动画。
            m_triggerState = TriggerState::Waiting;
            m_triggerMarker = std::numeric_limits<double>::quiet_NaN();
        } else {
            aligned = triggeredEnd(total, buffered, &end, &range.fraction);
        }
        const bool clocked = range.smoothLive || (m_playbackScroll && !m_trigger.enabled);
        if (!aligned && (m_sliding || clocked)) {
            // 显示时钟与继续过渡共用连续帧位置，不改变实际接收位置。
            const double lag = qMax(0.0, double(total) - liveEnd()) + slideLag();
            const qint64 maxBack = clocked ? end : qMax<qint64>(0, end - m_size);
            const qint64 whole = qint64(std::floor(lag));
            end -= qMin(whole, maxBack);
            range.fraction = whole < maxBack ? lag - std::floor(lag) : 0.0;
        }
    }

    range.count = qMin(m_size, qsizetype(end));
    range.first = qsizetype(end) - range.count;
    if (range.first == 0) {
        // 刚连接时也要连续滚动。只有左端被环形缓存覆盖，才没有余量继续移动。
        if ((!m_externalFrameClock && total > buffered) || (!m_paused && !range.smoothLive))
            range.fraction = 0.0;
        range.lead = m_size - range.count;  // 不够一屏：左边空着(见 Range::lead)
    }
    range.firstFrameNumber = total - buffered + range.first;
    return range;
}

bool TimeWindow::triggeredEnd(qint64 total, qsizetype buffered, qint64 *end, double *fraction) const
{
    m_triggerMarker = std::numeric_limits<double>::quiet_NaN();
    if (!m_trigger.enabled) {
        m_triggerState = TriggerState::Off;
        return false;
    }
    const bool waits = m_trigger.mode != Trigger::Auto;
    m_triggerState = waits ? TriggerState::Waiting : TriggerState::Rolling;
    if (buffered < m_size)
        return false;  // 数据还不够一屏：先照常显示

    // 触发点左边画 pre 帧、右边画 post 帧；右边那些帧得已经收到了，所以只找 limit 这一帧之前的触发
    const qint64 pre = qint64(std::llround(qBound(0.0, m_trigger.position, 1.0) * double(m_size - 1)));
    const qint64 post = qint64(m_size) - 1 - pre;
    const qint64 limit = total - 1 - post;
    const qint64 oldest = total - buffered;
    const EdgeTrigger::Hit hit = m_triggerScanner.latest(*m_store, m_trigger.channel, m_trigger.edge, m_trigger.level,
                                                         m_trigger.hysteresis, limit, m_trigger.widthCondition,
                                                         m_trigger.widthFrames,
                                                         {m_trigger.slopeCondition, m_trigger.slopeLevel, m_trigger.slopeFrames});
    if (!hit.isValid() || hit.frame - pre < oldest)
        return false;
    if (m_trigger.mode == Trigger::Auto && limit - hit.frame > qint64(m_size))
        return false;  // 超过一屏没有新的触发：照常滚动
    if (m_trigger.mode == Trigger::Single && hit.frame < m_armFrame)
        return false;  // 「继续」之前的触发不算

    *end = hit.frame + post + 1 - oldest;
    *fraction = hit.fraction;
    m_triggerMarker = double(hit.frame) - hit.fraction;
    m_triggerState = TriggerState::Triggered;
    return true;
}

TimeWindow::TriggerState TimeWindow::triggerState() const
{
    if (!m_trigger.enabled)
        return TriggerState::Off;
    if (m_paused)
        return m_singleFired ? TriggerState::Stopped : m_triggerState;
    currentRange();  // 现算一次，状态是此刻的
    return m_triggerState;
}

void TimeWindow::setTrigger(const Trigger &trigger)
{
    Trigger t = trigger;
    t.position = qBound(0.0, std::isfinite(t.position) ? t.position : 0.5, 1.0);
    t.hysteresis = std::isfinite(t.hysteresis) ? qMax(0.0, t.hysteresis) : 0.0;
    if (!std::isfinite(t.level))
        t.level = 0.0;
    if (!std::isfinite(t.widthFrames) || t.widthFrames <= 0.0) {
        t.widthFrames = 0.0;
        t.widthCondition = EdgeTrigger::AnyWidth;
    }
    if (!std::isfinite(t.slopeLevel))
        t.slopeLevel = 0.0;
    if (!std::isfinite(t.slopeFrames) || t.slopeFrames <= 0.0) {
        t.slopeFrames = 0.0;
        t.slopeCondition = EdgeTrigger::AnySlope;
    }
    if (t.slopeCondition != EdgeTrigger::AnySlope) {  // 斜率和脉宽只能选一种
        t.widthCondition = EdgeTrigger::AnyWidth;
        t.widthFrames = 0.0;
    }
    if (t.enabled) { m_liveScroll = {}; m_remoteScroll = {}; }
    m_trigger = t;
    m_armFrame = m_store->totalFrames();
    m_singleFired = false;
    if (!m_paused)
        m_triggerMarker = std::numeric_limits<double>::quiet_NaN();
    if (!t.enabled)
        m_triggerState = TriggerState::Off;
    updateTriggerTimer();
    emit changed();
}

void TimeWindow::setTriggerEnabled(bool enabled)
{
    if (enabled == m_trigger.enabled)
        return;
    Trigger t = m_trigger;
    t.enabled = enabled;
    setTrigger(t);
}

void TimeWindow::setTriggerLevel(double level)
{
    if (!std::isfinite(level) || level == m_trigger.level)
        return;
    m_trigger.level = level;  // 只改电平：单次模式不用重新等
    emit changed();
}

void TimeWindow::updateTriggerTimer()
{
    const bool wanted = m_trigger.enabled && m_trigger.mode == Trigger::Single && !m_paused;
    if (wanted && !m_triggerTimer.isActive())
        m_triggerTimer.start();
    else if (!wanted)
        m_triggerTimer.stop();
}

void TimeWindow::pollSingleTrigger()
{
    if (!m_trigger.enabled || m_trigger.mode != Trigger::Single || m_paused)
        return;
    const Range before = currentRange();
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();
    qint64 targetEnd = 0;
    double fraction = 0.0;
    if (!triggeredEnd(total, buffered, &targetEnd, &fraction))
        return;
    // 立即锁定新触发并停止等待；仅显示位置过渡，后续数据不能移动捕获目标。
    m_captureFromEnd = double(before.firstFrameNumber + before.count) - before.fraction;
    m_captureTargetEnd = double(total - buffered + targetEnd) - fraction;
    m_scrollTimer.stop();
    m_sliding = false;
    m_paused = true;
    m_pausedTotal = total;
    m_scrollBack = buffered - targetEnd;
    m_scrollFraction = fraction;
    m_singleFired = true;
    m_captureAnimating = std::abs(m_captureFromEnd - m_captureTargetEnd) > 0.01;
    if (m_captureAnimating) m_captureClock.start();
    if (m_captureAnimating || m_fading) m_transitionTimer.start();
    else m_transitionTimer.stop();
    updateTriggerTimer();
    emit changed();
    const qint64 last = total - buffered + targetEnd - 1;
    emit singleTriggerCaptured(last - qint64(m_size) + 1, last);
}

namespace {
const char *const kEdgeNames[] = {"rising", "falling", "either"};
const char *const kModeNames[] = {"auto", "normal", "single"};
const char *const kWidthNames[] = {"any", "longer", "shorter"};
const char *const kSlopeNames[] = {"any", "faster", "slower"};
}

QJsonObject TimeWindow::triggerToJson() const
{
    return QJsonObject{{"enabled", m_trigger.enabled},
                       {"channel", m_trigger.channel},
                       {"edge", QLatin1String(kEdgeNames[m_trigger.edge])},
                       {"level", m_trigger.level},
                       {"hysteresis", m_trigger.hysteresis},
                       {"mode", QLatin1String(kModeNames[m_trigger.mode])},
                       {"position", m_trigger.position},
                       {"width", m_trigger.widthCondition == EdgeTrigger::AnyWidth
                                     ? QJsonValue()
                                     : QJsonValue(QJsonObject{{"condition", QLatin1String(kWidthNames[m_trigger.widthCondition])},
                                                              {"frames", m_trigger.widthFrames}})},
                       {"slope", m_trigger.slopeCondition == EdgeTrigger::AnySlope
                                     ? QJsonValue()
                                     : QJsonValue(QJsonObject{{"condition", QLatin1String(kSlopeNames[m_trigger.slopeCondition])},
                                                              {"level", m_trigger.slopeLevel},
                                                              {"frames", m_trigger.slopeFrames}})},
                       {"autoExport", m_trigger.autoExport ? QJsonValue(true) : QJsonValue()}};
}

void TimeWindow::setTriggerFromJson(const QJsonObject &json)
{
    Trigger t;
    t.enabled = json.value("enabled").toBool(false);
    t.channel = json.value("channel").toInt(-1);
    const QString edge = json.value("edge").toString();
    for (int i = 0; i < 3; ++i) {
        if (edge == QLatin1String(kEdgeNames[i]))
            t.edge = EdgeTrigger::Edge(i);
    }
    t.level = json.value("level").toDouble(0.0);
    t.hysteresis = json.value("hysteresis").toDouble(0.0);
    const QString mode = json.value("mode").toString();
    for (int i = 0; i < 3; ++i) {
        if (mode == QLatin1String(kModeNames[i]))
            t.mode = Trigger::Mode(i);
    }
    t.position = json.value("position").toDouble(0.5);
    // 按脉宽触发：老布局没有这一项就是普通边沿触发
    const QJsonObject width = json.value("width").toObject();
    const QString condition = width.value("condition").toString();
    for (int i = 1; i < 3; ++i) {
        if (condition == QLatin1String(kWidthNames[i]))
            t.widthCondition = EdgeTrigger::WidthCondition(i);
    }
    t.widthFrames = width.value("frames").toDouble(0.0);
    const QJsonObject slope = json.value("slope").toObject();
    const QString slopeCondition = slope.value("condition").toString();
    for (int i = 1; i < 3; ++i) {
        if (slopeCondition == QLatin1String(kSlopeNames[i]))
            t.slopeCondition = EdgeTrigger::SlopeCondition(i);
    }
    t.slopeLevel = slope.value("level").toDouble(0.0);
    t.slopeFrames = slope.value("frames").toDouble(0.0);
    t.autoExport = json.value("autoExport").toBool(false);
    setTrigger(t);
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
