#include "ui/smoothing.h"
#include "ui/waveformview.h"
#include <QVarLengthArray>
#include "ui/waveformgpulayer.h"
#include "data/perfmonitor.h"
#include "ui/waveformview_p.h"
#include "ui/displayframeclock.h"
#include <QGuiApplication>
#include <QDebug>
#include <QScopeGuard>

#include <QFontDatabase>
#include <QJsonArray>
#include <QDateTime>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEngine>
#include <QScreen>
#include <QTimer>
#include <QHideEvent>
#include <QToolTip>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "ui/plotstyle.h"
#include "analysis/binning.h"
#include "ui/plotvalue.h"
#include "ui/latestcomputation.h"

using namespace PlotStyle;  // 配色、留白、刻度间隔，跟频谱图共用
using namespace WaveformViewDetail;  // 两个 .cpp 共用的常量和数字格式(waveformview_p.h)

WaveformView::WaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
{
    // 纵轴平滑跟着「设置」里的总开关
    setYSmoothing(Smoothing::axis());
    connect(Smoothing::notifier(), &Smoothing::Notifier::changed, this, [this] {
        setYSmoothing(Smoothing::axis());
        updateRefreshRate();  // 「设置」里改了波形最高刷新率
    });

    setMinimumSize(200, 60);  // 不能比 3 行高的控件能给的地方大，不然横轴会被挤出去
    setToolTip(tr("滚轮：缩放横轴(所有示波器一起；暂停时以鼠标为中心)\n"
                  "左侧刻度上滚轮，或按住 ⌥ / ⌘ 滚轮：缩放纵轴\n"
                  "上下拖动：平移纵轴；左右拖动：回看历史(自动暂停，单击「继续」回到最新)\n"
                  "双击：纵轴恢复自适应\n"
                  "右键「测量游标」：A / B 两条竖线测量两处的差值，拖动竖线可移动，← / → 逐帧移动\n"
                  "右键「触发」：使周期信号稳定显示，上下拖动右侧的 T 调整触发电平"));
    // 点一下波形图就拿到键盘焦点，← / → 才能挪测量游标。ClickFocus：只有点它才拿，按 Tab 切换时跳过它
    setFocusPolicy(Qt::ClickFocus);

    // PreciseTimer：精确定时。默认的 CoarseTimer 为了省电允许 5% 误差，还会跟别的定时器凑到一起触发，
    // 16 ms 一次实际只有 50 次左右；精确定时才能稳在屏幕刷新率上
    m_timer = new QTimer(this);
    m_timer->setObjectName(QStringLiteral("waveformRefresh"));
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &WaveformView::onTick);
    updateRefreshRate();
    m_measureAnalysis = new LatestComputation<Measurement>(this, [this](Measurement result) {
        applyMeasurements(std::move(result));
    });

    // 通道名称变了、数据清空了、显示点数或暂停状态变了：马上重画
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_traceCache.clear();
        m_refCacheValid = false;
        m_cpuBaseCacheValid = false;
        m_cpuBaseKeyValid = false;
        m_cpuBaseStaticStreak = 0;
        m_gpuUnderKeyValid = false;
        m_gpuOverKeyValid = false;
        m_scrollState.valid = false;
        invalidateMeasurements(); // 重连、清空或通道变化后，不复用旧连接的测量结果。
        m_displayRange.reset();
        requestVisualFrame();
    });
    connect(m_window, &TimeWindow::changed, this, [this] {
        m_displayRange.reset();
        requestVisualFrame();
    });
    connect(m_window, &TimeWindow::transitionStep, this, &WaveformView::requestVisualFrame);

    m_fpsClock.start();
    if (WaveformGpuLayer::wanted())
        enableGpu();
}

WaveformView::~WaveformView()
{
    m_timer->stop();
    if (m_displayClock) m_displayClock->unsubscribe(this);
}

void WaveformView::setShowAllChannels(bool showAll)
{
    m_showAll = showAll;
    m_shown.clear();
    requestVisualFrame();
    emit shownChannelsChanged();
}

// 卡顿提示里怎么称呼这个波形图：画的前三个通道的名字(工作台上一般靠这个认出是哪个图)
QString WaveformView::perfName() const
{
    const QList<int> channels = visibleChannels();
    QStringList names;
    for (int i = 0; i < channels.size() && i < 3; ++i) {
        if (channels.at(i) < m_store->count())
            names << m_store->channel(channels.at(i)).name;
    }
    if (channels.size() > 3)
        names << QStringLiteral("…");
    return names.join(QStringLiteral("、"));
}

QList<int> WaveformView::visibleChannels() const
{
    if (!m_showAll)
        return shownChannels();
    QList<int> all;
    for (int i = 0; i < m_store->count(); ++i)
        all.append(i);
    return all;
}

QList<int> WaveformView::shownChannels() const
{
    QList<int> channels(m_shown.cbegin(), m_shown.cend());
    std::sort(channels.begin(), channels.end());  // QSet 没有顺序，排一下存出来好看
    return channels;
}

void WaveformView::setAutoY()
{
    m_yZoom.stop();
    if (!m_autoY) {
        m_ySmoother.setCurrent(m_yMin, m_yMax);  // 从手动时看到的范围滑到自动算出的范围
        m_yTarget.reset();
    }
    m_autoY = true;
    requestVisualFrame();
}

void WaveformView::setManualYRange(double min, double max)
{
    // 范围太小(放大过头)或者不合法就不改。!(a > b) 的写法也能挡住 NaN：NaN 跟谁比都是 false
    if (!(max - min > 1e-9 * qMax(1.0, qMax(std::abs(min), std::abs(max)))))
        return;
    m_autoY = false;
    m_yZoom.stop();  // 直接设的范围(拖动平移、读布局)马上到位，停掉滚轮缩放的过渡
    m_yMin = min;
    m_yMax = max;
    requestVisualFrame();
}

void WaveformView::setChannelShown(int index, bool shown)
{
    // 从"显示全部"里去掉一个：先把现有通道都列出来，再去掉这一个
    if (m_showAll && !shown) {
        m_showAll = false;
        for (int i = 0; i < m_store->count(); ++i)
            m_shown.insert(i);
    }
    if (shown)
        m_shown.insert(index);
    else
        m_shown.remove(index);
    requestVisualFrame();
    emit shownChannelsChanged();
}

void WaveformView::channelRemoved(int index)
{
    QSet<int> shifted;
    for (int channel : std::as_const(m_shown)) {
        const int moved = channel > index ? channel - 1 : channel == index ? -1 : channel;
        if (moved >= 0)
            shifted.insert(moved);
    }
    if (shifted == m_shown)
        return;
    m_shown = shifted;
    requestVisualFrame();
    emit shownChannelsChanged();
}

void WaveformView::removeMissingChannels()
{
    QSet<int> valid;
    for (int index : std::as_const(m_shown))
        if (index >= 0 && index < m_store->count()) valid.insert(index);
    if (valid == m_shown) return;
    m_shown = valid;
    requestVisualFrame();
    emit shownChannelsChanged();
}

void WaveformView::channelInserted(int index)
{
    QSet<int> shifted;
    for (int channel : std::as_const(m_shown))
        shifted.insert(channel >= index ? channel + 1 : channel);
    if (shifted == m_shown)
        return;
    m_shown = shifted;
    requestVisualFrame();
    emit shownChannelsChanged();
}

// 无原生同步时的后备刷新间隔；Cocoa 上仅用于唤醒空闲的屏幕时钟。
void WaveformView::updateRefreshRate()
{
    const QScreen *s = screen();
    const double rate = s && s->refreshRate() > 1.0 ? s->refreshRate() : kDefaultRefreshRate;
    m_frameDivisor = Smoothing::frameDivisor(rate, Smoothing::waveformMaxFps());
    const double clamped = qBound(kMinRefreshRate, rate / m_frameDivisor, kMaxRefreshRate);
    m_timer->setInterval(qMax(1, qRound(1000.0 / clamped)));
    if (isVisible()) m_timer->start();
    else m_timer->stop();
}

// 刚显示出来时才有窗口句柄(QWindow)，这时接上"换了屏幕"的信号：窗口拖到另一块屏上，按那块屏的刷新率重新设
void WaveformView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (QWindow *handle = window()->windowHandle())
        connect(handle, &QWindow::screenChanged, this, &WaveformView::updateRefreshRate, Qt::UniqueConnection);
    updateRefreshRate();
    if (QGuiApplication::platformName() == QLatin1String("cocoa"))
        setDisplayFrameClock(DisplayFrameClock::forWidget(this));
}

void WaveformView::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    setDisplayFrameClock(nullptr);
    m_columnRaster = ColumnRaster(); // 后台页面不占着画曲线的画布
    m_curveSpans = CurveSpanBuffer();
    m_cpuBaseCache = QImage();
    m_cpuBaseCacheValid = false;
    m_cpuBaseKeyValid = false;
    m_cpuBaseStaticStreak = 0;
    m_gpuUnderKeyValid = false;
    m_gpuOverKeyValid = false;
    m_gpuOverPrevBounds = QRect();
    m_gpuOverPrevFull = false;
    m_scrollState.valid = false;
    m_measureAnalysis->invalidate();
    m_measureRequested.reset();
    QWidget::hideEvent(event);
}

// 定时器到了：有新数据才重画。update() 只是"预约"一次重画，Qt 会合并多次预约，在合适的时候调 paintEvent
void WaveformView::setDisplayFrameClock(DisplayFrameClock *clock)
{
    if (m_displayClock == clock) return;
    if (m_displayClock) m_displayClock->unsubscribe(this);
    m_displayClock = clock;
    m_displayRange.reset();
    m_frameDirty = true;
    m_countFramePending = true;
    if (clock) {
        clock->subscribe(this, [this](quint64 serial) { return displayFrame(serial); });
        clock->requestFrame();
    }
}

void WaveformView::requestVisualFrame()
{
    m_frameDirty = true;
    if (m_displayClock) m_displayClock->requestFrame();
    else scheduleRepaint();
}

bool WaveformView::needsFrame() const
{
    // 帧数变了是新数据；帧数没变但旧帧被改写了(function 在后台算完晚一点写回去，设备停了以后也会来最后一批)也要重画，
    // 暂停时也画：停住的那一段里 function 的输出可能是刚算好的
    const bool newData = (!m_window->isPaused() && m_store->totalFrames() != m_lastRefreshTotal)
        || m_store->rewriteRevision() != m_lastRewriteRevision;
    const double presentation = m_window->presentationEnd();
    const bool moved = std::isfinite(presentation) && std::abs(presentation - m_lastPresentedEnd) > 1e-6;
    return m_frameDirty || m_yAnimating || m_window->isTransitioning() || newData || moved
        || (m_measureShown && m_measurePending && m_measureClock.elapsed() >= 200);
}

bool WaveformView::displayFrame(quint64 serial)
{
    if (!isVisible()) return false;
    // 限了最高刷新率：每 m_frameDivisor 次屏幕刷新才画一次(所有波形图按同一个序号，同一次一起画)。
    // 没轮到时有活儿也先不画，告诉时钟下次接着叫
    if (m_frameDivisor > 1 && serial % quint64(m_frameDivisor) != 0) return needsFrame();
    m_window->beginPresentationFrame(serial);
    if (!needsFrame()) return false;
    m_lastRefreshTotal = m_store->totalFrames();
    m_lastRewriteRevision = m_store->rewriteRevision();
    m_displayRange = m_window->currentRange();
    m_frameDirty = false;
    m_countFramePending = true;
    scheduleRepaint();
    return true;
}

void WaveformView::onTick()
{
    if (!isVisible()) return;
    if (!m_displayClock && QGuiApplication::platformName() == QLatin1String("cocoa"))
        setDisplayFrameClock(DisplayFrameClock::forWidget(this));
    if (m_displayClock) {
        // 定时器不再推进画面；活动期间下一帧由 display-link 连续预约。
        if (!m_displayClock->isPending() && needsFrame()) m_displayClock->requestFrame();
    } else {
        if (needsFrame()) scheduleRepaint();
        m_lastRefreshTotal = m_store->totalFrames();
        m_lastRewriteRevision = m_store->rewriteRevision();
        m_frameDirty = false;
    }
    if (m_fpsClock.elapsed() >= 1000) countFrameRate();
}

TimeWindow::Range WaveformView::displayedRange() const
{
    if (m_displayClock && m_displayRange) {
        auto range = *m_displayRange;
        const qint64 first = range.firstFrameNumber - (m_store->totalFrames() - m_store->bufferedFrames());
        if (first >= 0 && first + range.count <= m_store->bufferedFrames()) {
            range.first = qsizetype(first); // 收包覆盖了环形缓冲区前端，绝对帧位置仍保持不变。
            return range;
        }
    }
    return m_window->currentRange();
}

void WaveformView::countFrameRate()
{
    if (m_fpsClock.elapsed() >= 1000) {
        m_fps = m_paintsThisSecond;
        m_paintsThisSecond = 0;
        m_fpsClock.restart();
    }
}

// 实时滚动顺不顺：只有超过 40 ms 的长帧才记「波形慢帧」，但 120 Hz 屏幕一帧只有 8.3 ms，
// 十几、二十几毫秒的帧也会掉帧、看着一顿一顿。这里攒 10 秒的帧间隔和绘制耗时，
// 有间隔超过两帧、或者绘制本身就超过一帧时记一行：绘制慢说明是画波形慢，绘制快间隔却大说明主线程在忙别的
void WaveformView::recordScrollFrame(double paintMs)
{
    const double now = m_scrollClock.isValid() ? m_scrollClock.nsecsElapsed() / 1e6 : 0.0;
    if (!m_scrollClock.isValid() || now - m_lastScrollFrame > 500) {
        // 刚开始滚动，或者停了一阵(暂停、断开、页面藏起来)：重新统计，停的那段不算间隔
        m_scrollClock.start();
        m_scrollIntervals.clear();
        m_scrollPaints.clear();
        m_scrollFills.clear();
        m_extraPaints = 0;
        m_extraPaintMs = 0.0;
        m_lastScrollFrame = 0;
        m_scrollWindowStart = 0;
        return;
    }
    m_scrollIntervals.push_back(now - m_lastScrollFrame);
    m_scrollPaints.push_back(paintMs);
    m_scrollFills.push_back(m_lastFillMs);
    m_lastScrollFrame = now;
    if (now - m_scrollWindowStart < 10000)
        return;

    const QScreen *s = screen();
    const double rate = (s && s->refreshRate() > 1.0 ? s->refreshRate() : 60.0) / m_frameDivisor;  // 限了刷新率按限过的算
    const double budget = 1000.0 / rate;
    auto percentile = [](std::vector<double> values, double p) {
        std::sort(values.begin(), values.end());
        return values[size_t(p * double(values.size() - 1))];
    };
    const auto late = std::count_if(m_scrollIntervals.begin(), m_scrollIntervals.end(),
                                    [budget](double gap) { return gap > budget * 2; });
    const double paintP95 = percentile(m_scrollPaints, .95);
    const double seconds = (now - m_scrollWindowStart) / 1000.0;
    // 额外重画一秒超过 100 ms 也记：画面不一定掉帧，但主线程被它占了
    const bool busyExtra = m_extraPaintMs / seconds > 100.0;
    if (late > 0 || paintP95 > budget || busyExtra) {
        const QString message =
            tr("示波器滚动统计(%1 秒)：屏幕 %2 Hz · %3 帧(平均 %4 FPS) · 间隔超过两帧 %5 次、最长 %6 ms · "
               "绘制 p50 / p95 / 最长 %7 / %8 / %9 ms · 其中画曲线 p95 %10 ms · 窗口 %11 点 × %12 通道 · DPR %13 · "
               "另外非新帧重画 %14 次、共 %15 ms")
                .arg(seconds, 0, 'f', 0).arg(rate, 0, 'f', 0).arg(m_scrollIntervals.size())
                .arg(double(m_scrollIntervals.size()) / seconds, 0, 'f', 0).arg(late)
                .arg(percentile(m_scrollIntervals, 1.0), 0, 'f', 1)
                .arg(percentile(m_scrollPaints, .5), 0, 'f', 1).arg(paintP95, 0, 'f', 1)
                .arg(percentile(m_scrollPaints, 1.0), 0, 'f', 1).arg(percentile(m_scrollFills, .95), 0, 'f', 1)
                .arg(m_window->size()).arg(m_showAll ? m_store->count() : m_shown.size()).arg(devicePixelRatioF())
                .arg(m_extraPaints).arg(m_extraPaintMs, 0, 'f', 0);
        QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
    }
    m_scrollIntervals.clear();
    m_scrollPaints.clear();
    m_scrollFills.clear();
    m_extraPaints = 0;
    m_extraPaintMs = 0.0;
    m_scrollWindowStart = now;
}

void WaveformView::drawHint(QPainter &painter, const QString &text)
{
    painter.setPen(axisText());
    painter.drawText(rect(), Qt::AlignCenter, text);
}

void WaveformView::setInfoVisible(bool visible)
{
    if (m_infoVisible == visible)
        return;
    m_infoVisible = visible;
    if (!m_infoVisible)
        m_infoRect = QRectF();
    requestVisualFrame();
}

double WaveformView::infoRightEdge(const QRectF &plot, bool hasTrigger) const
{
    if (hasTrigger)
        return triggerHandleRight() - 18.0 - 6.0;
    double right = plot.right() - 6.0;
    if (m_closeControl) {
        const QPoint corner = mapFromGlobal(m_closeControl->mapToGlobal(QPoint()));
        const QRect reserved(corner, m_closeControl->size());
        if (reserved.intersects(rect()))
            right = qMin(right, double(reserved.left()) - 6.0);
    }
    return right;
}

QRectF WaveformView::infoRect() const
{
    const QRectF plot = plotRect();
    if (plot.width() < 240.0)
        return {};
    const auto &trigger = m_window->trigger();
    const bool hasTrigger = trigger.enabled && trigger.channel >= 0 && trigger.channel < m_store->count()
                            && isChannelShown(trigger.channel);
    const double right = infoRightEdge(plot, hasTrigger);
    const QFontMetrics tagMetrics(fixedFont());
    const double tagHeight = tagMetrics.height() + 4;
    const double tagTop = plot.top() + 6;
    const double x = plot.left() + 6 + m_titleReserve;
    const TimeWindow::Range range = displayedRange();
    const QString fullInfo = tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(range.count).arg(visibleChannels().size());
    const QString compactInfo = tr("%1 FPS").arg(m_fps);
    const double fullWidth = tagMetrics.horizontalAdvance(fullInfo) + 12;
    const bool useCompact = plot.width() < 380.0 || (right - fullWidth < x + 8.0);
    const double w = useCompact ? tagMetrics.horizontalAdvance(compactInfo) + 12 : fullWidth;
    QRectF box(right - w, tagTop, w, tagHeight);
    if (box.left() < x + 4.0)
        box.translate(0, tagHeight + 4);
    return box;
}

QRectF WaveformView::infoHotZone() const
{
    const QRectF box = m_infoRect.isEmpty() ? infoRect() : m_infoRect;
    return box.isEmpty() ? QRectF() : box.adjusted(-6.0, -6.0, 6.0, 6.0);
}

void WaveformView::setTitleReserve(int width)
{
    m_titleReserve = width;
    requestVisualFrame();
}

QRectF WaveformView::plotRect() const
{
    return QRectF(rect()).adjusted(kMarginLeft, kMarginTop, -kMarginRight, -kMarginBottom);
}

namespace {
// 接收时间模式按批次时刻排布横坐标。画线、游标和鼠标拾取共用这一对正反变换。
struct WaveformAxis
{
    const TimeWindow &window;
    const TimeWindow::Range &range;
    double firstTime = 0.0;
    double framesPerSecond = 0.0;

    WaveformAxis(const TimeWindow &w, const TimeWindow::Range &r) : window(w), range(r)
    {
        if (!window.hasReceiveTimes() || range.count < 2)
            return;
        firstTime = window.timeOfFrame(range.firstFrameNumber);
        const double duration = window.timeOfFrame(range.firstFrameNumber + range.count - 1) - firstTime;
        if (duration > 0.0)
            framesPerSecond = (range.count - 1) / duration;
    }

    double index(double frame) const
    {
        return framesPerSecond > 0.0 ? (window.timeOfFrame(frame) - firstTime) * framesPerSecond
                                    : frame - range.firstFrameNumber;
    }

    qint64 nearest(double index) const
    {
        const qint64 first = range.firstFrameNumber;
        const qint64 last = first + qMax<qsizetype>(0, range.count - 1);
        if (framesPerSecond > 0.0)
            return std::llround(window.frameOfTime(firstTime + index / framesPerSecond, first, last));
        return qBound(first, first + qint64(std::llround(index)), last);
    }
};
}

double WaveformView::xOfFrame(const TimeWindow::Range &range, double frame) const
{
    const QRectF plot = plotRect();
    const double index = WaveformAxis(*m_window, range).index(frame);
    return plot.left() + (index + range.lead + range.fraction) * plot.width()
                             / double(qMax<qsizetype>(1, range.span() - 1));
}

qint64 WaveformView::frameAtX(const TimeWindow::Range &range, double x) const
{
    const QRectF plot = plotRect();
    const double index = (x - plot.left()) * double(qMax<qsizetype>(1, range.span() - 1)) / plot.width() - range.fraction;
    return WaveformAxis(*m_window, range).nearest(index - range.lead);
}

double WaveformView::yOfValue(double value) const
{
    const QRectF plot = plotRect();
    return plot.bottom() - (value - m_yMin) * plot.height() / (m_yMax - m_yMin);
}

double WaveformView::valueAtY(double y) const
{
    const QRectF plot = plotRect();
    return m_yMin + (plot.bottom() - y) / plot.height() * (m_yMax - m_yMin);
}

void WaveformView::setYCursorsShown(bool shown)
{
    if (m_yCursorsShown == shown)
        return;
    m_yCursorsShown = shown;
    m_placeYCursors = shown;
    m_dragYCursor = -1;
    m_activeYCursor = 1;
    requestVisualFrame();
}

int WaveformView::yCursorNear(const QPointF &pos) const
{
    if (!m_yCursorsShown || m_placeYCursors || !plotRect().contains(pos))
        return -1;
    int best = -1;
    double distance = kCursorGrab;
    for (int i = 0; i < 2; ++i) {
        if (m_yCursorTags[i].contains(pos))
            return i;
        const double dy = std::abs(yOfValue(m_yCursors[i]) - pos.y());
        if (dy <= distance) {
            best = i;
            distance = dy;
        }
    }
    return best;
}

int WaveformView::cursorNear(double x) const
{
    if (!m_window->cursorsShown())
        return -1;
    const TimeWindow::Range range = displayedRange();
    if (range.count < 2)
        return -1;
    // 两条都在附近(挨得很近)：挑离鼠标近的那条
    int best = -1;
    double bestDistance = kCursorGrab;
    for (int which : {TimeWindow::CursorA, TimeWindow::CursorB}) {
        const double distance = std::abs(xOfFrame(range, m_window->cursorFrame(TimeWindow::Cursor(which))) - x);
        if (distance <= bestDistance) {
            best = which;
            bestDistance = distance;
        }
    }
    return best;
}

// ---------- 鼠标操作 ----------

void WaveformView::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        event->ignore();  // 横向滚动不处理，交给外面
        return;
    }

    // 往上滚(delta > 0)是放大，范围变小。用 pow 算倍数：鼠标滚一格正好 1.25 倍，
    // 触控板一次只报很小的 delta，算出来的倍数也很小，连续滑动就很顺
    const double factor = std::pow(kZoomPerNotch, -delta / kNotch);

    const QPointF pos = event->position();
    // 纵轴刻度数字那一条(绘图区里面的左边)上滚：缩放纵轴
    const bool onYAxis = pos.x() < m_yAxisRight;
    const bool modifier = event->modifiers() & (Qt::AltModifier | Qt::ControlModifier);  // Mac 上 ⌘ 在 Qt 里叫 Control
    if (onYAxis || modifier)
        zoomY(factor, pos.y());
    else
        zoomX(factor, pos.x());

    event->accept();  // 吃掉滚轮事件，不然外面的页面也会跟着滚
}

void WaveformView::zoomX(double factor, double x)
{
    // 平滑过渡、暂停时以鼠标为中心都在 TimeWindow 里(3D 轨迹的时间轴视角也用它，手感一样)
    const QRectF plot = plotRect();
    m_window->zoomBy(factor, (x - plot.left()) / plot.width());
}

void WaveformView::zoomY(double factor, double y)
{
    const QRectF plot = plotRect();
    const double py = qBound(plot.top(), y, plot.bottom());
    const double center = m_yMax - (py - plot.top()) / plot.height() * (m_yMax - m_yMin);  // 鼠标处的值(看到的)

    // 鼠标处的值不动，上下两边按比例缩放。平滑过渡(ZoomSmoother)：还在过渡中就在没到位的目标上接着缩放
    const bool wasZooming = m_yZoom.isActive();
    if (!m_yZoom.zoom(m_yMin, m_yMax, center, factor))
        return;  // 放大过头：不改
    if (!Smoothing::axis()) {  // 设置里关了纵轴平滑：一下到位
        setManualYRange(m_yZoom.targetLow(), m_yZoom.targetHigh());
        return;
    }
    m_autoY = false;  // 从自动切到手动：从现在看到的范围开始滑
    if (!wasZooming)
        m_yZoomClock.start();
    requestVisualFrame();
}

void WaveformView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !plotRect().contains(event->position())) {
        QWidget::mousePressEvent(event);
        return;
    }
    if (auto *panel = panelAt(event->position())) {
        if (panel->foldRect.contains(event->position())) {
            panel->collapsed = !panel->collapsed;
            m_measurePending = false;
            requestVisualFrame();
        } else {
            m_dragPanel = panel;
            m_panelDragOffset = event->position() - panel->rect.topLeft();
            setCursor(Qt::ClosedHandCursor);
        }
        return;
    }
    // 按在触发电平的「T」上：拖的是触发电平
    if (m_triggerHandle.contains(event->position())) {
        m_dragTrigger = true;
        return;
    }
    // 按在测量游标上：拖的是游标，不是平移波形
    const int yCursor = yCursorNear(event->position());
    if (yCursor >= 0) {
        m_dragYCursor = m_activeYCursor = yCursor;
        requestVisualFrame();
        return;
    }
    const int cursor = cursorNear(event->position().x());
    if (cursor >= 0) {
        m_dragCursor = cursor;
        m_activeCursor = TimeWindow::Cursor(cursor);
        requestVisualFrame();
        return;
    }
    m_dragAxis = DragAxis::Undecided;
    m_dragStart = event->position();
    m_dragStartYMin = m_yMin;
    m_dragStartYMax = m_yMax;
    m_dragLastX = event->position().x();
}

void WaveformView::mouseMoveEvent(QMouseEvent *event)
{
    const QPointF pos = event->position();
    // 没按键也会收到(控件打开了 mouseTracking)：记下鼠标在哪，重画十字线和读数
    m_hoverPos = pos;
    m_hovering = true;
    requestVisualFrame();

    if (m_dragPanel) {
        if (event->buttons() & Qt::LeftButton) {
            movePanel(*m_dragPanel, pos - m_panelDragOffset);
            return;
        }
        m_dragPanel = nullptr;
    }
    if (m_dragTrigger) {
        const QRectF plot = plotRect();
        const double inset = qMin(kTriggerInset, plot.height() / 2.0);
        m_window->setTriggerLevel(valueAtY(qBound(plot.top() + inset, pos.y(), plot.bottom() - inset)));
        return;
    }
    if (m_dragYCursor >= 0) {
        m_yCursors[m_dragYCursor] = qBound(m_yMin, valueAtY(pos.y()), m_yMax);
        return;
    }
    if (m_dragCursor >= 0) {
        m_window->setCursorFrame(TimeWindow::Cursor(m_dragCursor), frameAtX(displayedRange(), pos.x()));
        return;
    }
    if (m_dragAxis == DragAxis::None) {
        if (panelAt(pos)) {
            setCursor(Qt::OpenHandCursor);
            return;
        }
        // 移到测量游标上：光标变成左右箭头，提示这条线能拖
        if (m_triggerHandle.contains(pos) || yCursorNear(pos) >= 0)
            setCursor(Qt::SizeVerCursor);
        else if (cursorNear(pos.x()) >= 0 && plotRect().contains(pos))
            setCursor(Qt::SizeHorCursor);
        else
            unsetCursor();
        return;
    }

    const QPointF moved = pos - m_dragStart;

    // 第一次拖出几个像素时，看哪个方向动得多，就锁定哪个方向
    if (m_dragAxis == DragAxis::Undecided) {
        if (moved.manhattanLength() < kDragThreshold)
            return;
        m_dragAxis = std::abs(moved.x()) > std::abs(moved.y()) ? DragAxis::Horizontal : DragAxis::Vertical;
        setCursor(m_dragAxis == DragAxis::Horizontal ? Qt::SizeHorCursor : Qt::SizeVerCursor);
    }

    const QRectF plot = plotRect();
    if (m_dragAxis == DragAxis::Vertical) {
        // 曲线跟着鼠标走：往下拖，看到的范围往上移
        const double shift = moved.y() / plot.height() * (m_dragStartYMax - m_dragStartYMin);
        setManualYRange(m_dragStartYMin + shift, m_dragStartYMax + shift);
    } else {
        // 往右拖看更早的数据。没暂停就先暂停(跟拖底部时间轴一样)：断开连接后数据停了、画面没暂停，也能直接拖。
        // 像素换算成帧数，不够一帧的也挪(TimeWindow 记着零头)，画面跟着鼠标走
        if (!m_window->isPaused())
            m_window->setPaused(true);
        const double framesPerPixel = double(qMax<qsizetype>(1, displayedRange().span() - 1)) / plot.width();
        m_window->scrollByFrames((pos.x() - m_dragLastX) * framesPerPixel);
        m_dragLastX = pos.x();
    }
}

void WaveformView::mouseReleaseEvent(QMouseEvent *event)
{
    const bool wasVertical = m_dragAxis==DragAxis::Vertical;
    m_dragPanel = nullptr;
    m_dragAxis = DragAxis::None;
    m_dragCursor = -1;
    m_dragYCursor = -1;
    m_dragTrigger = false;
    unsetCursor();
    if (wasVertical) requestVisualFrame(); // 暂停时也需在松手后交回滚动缓存。
    QWidget::mouseReleaseEvent(event);
}

void WaveformView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        if (auto *panel = panelAt(event->position())) {
            panel->collapsed = !panel->collapsed;
            m_dragPanel = nullptr;
            m_measurePending = false;
            requestVisualFrame();
        } else {
            setAutoY();
        }
    }
}

void WaveformView::leaveEvent(QEvent *event)
{
    m_hovering = false;
    requestVisualFrame();
    QWidget::leaveEvent(event);
}

// ← / →：把最后点过的测量游标挪一帧，按住 Shift 一次挪 10 帧。鼠标放大到看得清每一个点之前，
// 拖动很难正好停在想要的那一帧上，键盘一帧一帧挪才准
void WaveformView::keyPressEvent(QKeyEvent *event)
{
    const int key = event->key();
    const qint64 step = (event->modifiers() & Qt::ShiftModifier) ? 10 : 1;
    if (m_yCursorsShown && !m_placeYCursors && (key == Qt::Key_Up || key == Qt::Key_Down)) {
        double &value = m_yCursors[m_activeYCursor];
        const double dy = (m_yMax - m_yMin) / qMax(1.0, plotRect().height());
        value = qBound(m_yMin, value + (key == Qt::Key_Up ? step : -step) * dy, m_yMax);
        requestVisualFrame();
        return;
    }
    if (!m_window->cursorsShown() || (key != Qt::Key_Left && key != Qt::Key_Right)) {
        QWidget::keyPressEvent(event);  // 不是我们要的键：交给父控件
        return;
    }
    const qint64 frame = m_window->cursorFrame(m_activeCursor);
    m_window->setCursorFrame(m_activeCursor, key == Qt::Key_Left ? frame - step : frame + step);
}

// event()：控件收到的所有事件都先经过这里，再分给 paintEvent、mousePressEvent 这些。
// 鼠标停住不动一会儿，Qt 会发一个 ToolTip 事件来弹提示框。在曲线上停住是在看读数，
// 弹出来的操作说明会把读数挡住，所以只在左边纵轴刻度那一条和下面横轴数字那一条上才弹
bool WaveformView::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        const QPointF pos = static_cast<QHelpEvent *>(event)->pos();
        if (panelAt(pos)) {
            QToolTip::showText(static_cast<QHelpEvent *>(event)->globalPos(), tr("拖动移动并靠边吸附；点击箭头或双击折叠、展开"), this);
            return true;
        }
        if (plotRect().contains(pos) && pos.x() > m_yAxisRight) {
            QToolTip::hideText();
            return true;  // 处理过了(其实是不弹)
        }
    }
    return QWidget::event(event);
}

// ---------- 绘制 ----------

const QFont &WaveformView::fixedFont()
{
    static const QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    return font;
}

void WaveformView::scheduleRepaint()
{
    if (m_gpu)
        m_gpu->update();
    else
        QWidget::update();
}

void WaveformView::enableGpu()
{
    m_gpu = new WaveformGpuLayer(this, [this](QSize pixels) {
        m_gpuPixels = pixels;
        m_gpuTraces = GpuTraces();
        m_gpuGridRects.clear();
        m_gpuInfoPos.reset();
        m_gpuUnderChanged = false;
        m_gpuUnderHasContent = false;
        m_gpuUnderRect = QRectF();
        m_gpuOverChanged = false;
        m_gpuOverHasContent = false;
        m_gpuOverDirty = QRect();
        {
            QPainter dummy;
            paintScene(dummy, true);
        }
        WaveformGpuLayer::Frame frame;
        if (!m_gpuGridRects.empty())
            frame.gridRects = &m_gpuGridRects;
        if (m_gpuUnderHasContent && !m_gpuUnder.isNull()) {
            frame.under = &m_gpuUnder;
            frame.underRect = m_gpuUnderRect;
            frame.underChanged = m_gpuUnderChanged;
        }
        if (m_gpuInfoPos) {
            frame.info = &m_infoTag;
            frame.infoPos = *m_gpuInfoPos;
        }
        frame.showOver = m_gpuOverHasContent;
        if (m_gpuOverHasContent && !m_gpuOver.isNull()) {
            frame.over = &m_gpuOver;
            frame.overChanged = m_gpuOverChanged;
            frame.overDirty = m_gpuOverDirty;
        }
        frame.background = background(this);
        if (m_gpuTraces.valid) {
            if (m_gpuTraces.useCurveShader) {
                frame.curveSpans = &m_curveSpans;
                frame.curveColors = &m_curveColors;
                frame.curveYLow = m_gpuTraces.yLow;
                frame.curveYHigh = m_gpuTraces.yHigh;
                frame.curveLineWidth = m_gpuTraces.lineWidth;
            } else {
                frame.traces = &m_columnRaster;
            }
            frame.traceRect = m_gpuTraces.rect;
            frame.traceClip = m_gpuTraces.clip;
            frame.traceOpacity = m_gpuTraces.opacity;
        }
        return frame;
    });
    m_gpu->setGeometry(rect());
    // 显卡用不了(驱动、图形接口出错)：退回 CPU 画，并记住本次运行不再重试
    connect(m_gpu, &QRhiWidget::renderFailed, this, [this] {
        WaveformGpuLayer::markRuntimeFailed();
        qWarning().noquote() << tr("示波器显卡绘制初始化失败，自动回退为 CPU 绘制");
        QMetaObject::invokeMethod(this, [this] { disableGpu(); }, Qt::QueuedConnection);
    });
}

void WaveformView::disableGpu()
{
    if (!m_gpu)
        return;
    m_gpu->hide();
    m_gpu->deleteLater();
    m_gpu = nullptr;
    m_gpuUnder = QImage();
    m_gpuOver = QImage();
    m_curveSpans = CurveSpanBuffer();
    m_gpuUnderKeyValid = false;
    m_gpuOverKeyValid = false;
    m_gpuOverPrevBounds = QRect();
    m_gpuOverPrevFull = false;
    m_scrollState.valid = false;
    QWidget::update();
}

void WaveformView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_gpu)
        m_gpu->setGeometry(rect());
}

void WaveformView::paintEvent(QPaintEvent *)
{
    // 显卡绘制层盖着整块，这里不用画；导出图片(PlotExport 设了 velixExporting)时照常用 QPainter 画
    if (m_gpu && !property("velixExporting").toBool()) {
        setAttribute(Qt::WA_OpaquePaintEvent, false);
        return;
    }
    // 背景完全透明(开着毛玻璃、控件不透明度 0%)：不用填，大窗口上整块填一遍要好几毫秒。
    // 完全不透明：告诉 Qt 自己会盖满整块，它就不用每帧先把底下的控件、窗口背景在这块重画一遍
    const QColor fill = background(this);
    setAttribute(Qt::WA_OpaquePaintEvent, fill.alpha() == 255);
    QPainter painter(this);
    if (fill.alpha() > 0)
        painter.fillRect(rect(), fill);
    paintScene(painter, false);
}

void WaveformView::paintScene(QPainter &painter, bool gpu)
{
    QElapsedTimer paintClock; paintClock.start();
    m_lastFillMs = 0;
    const auto previousPoints = m_columnPointCount;
    const auto reportSlowFrame = qScopeGuard([this, &paintClock, previousPoints] {
        const double elapsed = paintClock.nsecsElapsed() / 1e6;
        PerfMonitor::add(PerfMonitor::Kind::Waveform, perfName(), paintClock.nsecsElapsed(), this);  // 两个图画同一组通道也各算各的
        if (elapsed < 40 || (m_slowReportClock.isValid() && m_slowReportClock.elapsed() < 10000)) return;
        m_slowReportClock.start();
        const QString message = tr("示波器慢帧：绘制 %1 ms · 其中画曲线 %2 ms · 窗口 %3 点 × %4 通道 · DPR %5 · 曲线 %6 点 · %7")
            .arg(elapsed, 0, 'f', 1).arg(m_lastFillMs, 0, 'f', 1).arg(m_window->size())
            .arg(m_showAll ? m_store->count() : m_shown.size()).arg(devicePixelRatioF())
            .arg(m_columnPointCount - previousPoints).arg(m_window->isPaused() ? tr("暂停") : tr("滚动"));
        // 排队到绘制结束后记录，避免日志通知在绘图调用栈里再次请求背景刷新。
        QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
    });
    const bool advanceAnimation = !m_displayClock || m_countFramePending;
    // 实时滚动时的帧间隔和绘制耗时，每 10 秒看一次有没有掉帧(见 recordScrollFrame)
    const auto recordScroll = qScopeGuard([this, &paintClock, advanceAnimation] {
        if (advanceAnimation && !m_window->isPaused()) {
            recordScrollFrame(paintClock.nsecsElapsed() / 1e6);
        } else if (!m_window->isPaused()) {
            ++m_extraPaints;
            m_extraPaintMs += paintClock.nsecsElapsed() / 1e6;
        }
    });
    if (!m_displayClock) m_frameDirty = false;
    if (advanceAnimation) ++m_paintsThisSecond;
    m_countFramePending = false; // 背景、遮挡恢复及鼠标重绘不冒充新的波形帧。
    countFrameRate();

    const bool gpuLayerActive = gpu && m_gpu != nullptr;
    const QFontMetricsF fontMetrics(fixedFont());
    if (!gpuLayerActive && painter.isActive())
        painter.setFont(fixedFont());

    const QRectF plot = plotRect();
    if (advanceAnimation) m_yAnimating = false; // 背景重绘沿用上一帧坐标轴，不能额外推进动画。

    // ---- 1. 这次画哪一段：由共用的时间窗口决定，几个图画的是同一段 ----
    const TimeWindow::Range range = displayedRange();
    const qsizetype first = range.first;
    const qsizetype count = range.count;
    const qint64 firstFrameNumber = range.firstFrameNumber;
    // 横轴按 span 帧的比例画(不够一屏时左边空着 lead 帧，见 TimeWindow::Range::lead)
    const qsizetype span = range.span();
    const double lead = double(range.lead);
    m_lastPresentedEnd = double(range.firstFrameNumber + range.count) - range.fraction;

    auto paintGpuHint = [&](const QString &text) {
        if (m_gpuPixels.isEmpty())
            return;
        if (m_gpuOver.size() != m_gpuPixels)
            m_gpuOver = QImage(m_gpuPixels, QImage::Format_ARGB32_Premultiplied);
        m_gpuOver.setDevicePixelRatio(devicePixelRatioF());
        m_gpuOver.fill(Qt::transparent);
        QPainter op(&m_gpuOver);
        op.setFont(fixedFont());
        drawHint(op, text);
        m_gpuOverHasContent = true;
        m_gpuOverChanged = true;
        m_gpuOverDirty = QRect();
        m_gpuOverKeyValid = false;
        m_gpuOverPrevFull = true;
        m_gpuOverPrevBounds = QRect();
        m_gpuUnderHasContent = false;
        m_gpuUnderKeyValid = false;
    };

    if (plot.width() < 20 || plot.height() < 20) { m_yAnimating = false; return; }
    if (count < 2) {
        m_yAnimating = false;
        m_cursorPanel.rect = m_measurePanel.rect = QRectF();
        invalidateMeasurements();
        m_ySmoother.reset();  // 数据清空了：下次有数据直接到位，不从清空前的范围滑过来
        m_yTarget.reset();
        const QString hint = m_window->isPaused() ? tr("显示已暂停\n点击底部「继续」查看数据")
                                                  : tr("等待数据…\n连接后自动识别 JustFloat / FireWater / 文字");
        if (gpuLayerActive)
            paintGpuHint(hint);
        else
            drawHint(painter, hint);
        return;
    }

    // ---- 2. 取出每个可见通道的数据，同时找出纵轴范围(手动纵轴时找出来也不用) ----
    const double dpr = devicePixelRatioF();
    const double physicalWidth = qMax(1.0, plot.width() * dpr);
    const int columns = int(std::ceil(physicalWidth));
    const bool decimate = span > qsizetype(columns) * 2;  // 点比像素多很多才降采样(按整屏算，不够一屏时也不变)
    // 拖动时不足一帧的零头：整体右移 fraction 帧，左边用前一帧补齐并裁切
    const double fraction = range.fraction;
    const qsizetype extra = fraction > 0.0 && first > 0 ? 1 : 0;
    // 降采样按物理像素分组，每组画最小到最大。分组按数据的绝对帧号定(第 a 帧在第 floor(a / 每组帧数) 组)，
    // 不按画面左边数：画面平移时每组里还是那些点，曲线整体平滑地挪，不会闪、不会一像素一像素地跳。
    // 组的位置按组中间那一帧算横坐标(带小数)，最左、最右两组可能只露出一部分，画在图外面的被裁掉
    const double framesPerColumn = double(span - 1) / physicalWidth;
    const double firstColumn = std::floor(double(range.firstFrameNumber) / framesPerColumn);
    const int columnCount = columns + 2;  // 两头各多一组：左边露半组、右边露半组
    double snappedColumnX0 = 0.0;
    if (decimate && m_pointsOnly) {
        // 每组正好一物理像素宽：只算第一组的位置，对齐到屏幕像素(高分屏按物理像素)，后面每组严格加一个物理像素
        const double centerFrame = (firstColumn + 0.5) * framesPerColumn;
        const double x0 = plot.left() + (centerFrame - double(range.viewFirst()) + fraction)
                                            * plot.width() / double(span - 1);
        snappedColumnX0 = std::round(x0 * dpr) / dpr;
    }

    m_traceCache.resize(size_t(m_store->count()));
    std::vector<std::reference_wrapper<const Trace>> traces;
    traces.reserve(size_t(m_store->count()));
    float yMin = std::numeric_limits<float>::max();
    float yMax = std::numeric_limits<float>::lowest();
    auto widenRange = [&](float v) {
        if (std::isfinite(v)) {
            yMin = std::min(yMin, v);
            yMax = std::max(yMax, v);
        }
    };

    for (int c = 0; c < m_store->count(); ++c) {
        if (!isChannelShown(c))
            continue;
        const ChannelStore::Channel &channel = m_store->channel(c);

        const qsizetype traceFirst = (decimate && m_pointsOnly) ? first : (first - extra);
        const qsizetype traceCount = (decimate && m_pointsOnly) ? count : (count + extra);
        const qint64 traceFirstFrame = (decimate && m_pointsOnly) ? firstFrameNumber : (firstFrameNumber - extra);

        auto &cached = m_traceCache[size_t(c)];
        const quint64 revision = channel.samples.rangeRevision(traceFirst, traceCount);
        if (!cached.valid || cached.firstFrame != traceFirstFrame || cached.count != traceCount
            || cached.framesPerColumn != framesPerColumn || cached.pointsOnly != m_pointsOnly
            || cached.decimate != decimate || cached.revision != revision) {
            cached.trace.channel = c;
            cached.trace.color = channel.color;
            cached.trace.lo.clear();
            cached.trace.bins = nullptr;
            cached.trace.low = std::numeric_limits<float>::max();
            cached.trace.high = std::numeric_limits<float>::lowest();
            if (decimate) {
                const qint64 binOrigin = m_pointsOnly ? range.firstFrameNumber : (range.firstFrameNumber - extra);
                cached.envelopeCache.updateBins(channel.samples, traceFirst, traceCount, binOrigin, framesPerColumn);
                cached.trace.bins = &cached.envelopeCache.bins();
                cached.trace.low = cached.envelopeCache.low();
                cached.trace.high = cached.envelopeCache.high();
            } else {
                cached.trace.lo.reserve(size_t(traceCount));
                float lo = std::numeric_limits<float>::max();
                float hi = std::numeric_limits<float>::lowest();
                channel.samples.forEach(traceFirst, traceCount, [&](float v) {
                    cached.trace.lo.push_back(v);
                    if (std::isfinite(v)) {
                        lo = std::min(lo, v);
                        hi = std::max(hi, v);
                    }
                });
                cached.trace.low = lo;
                cached.trace.high = hi;
            }
            cached.firstFrame = traceFirstFrame;
            cached.count = traceCount;
            cached.framesPerColumn = framesPerColumn;
            cached.pointsOnly = m_pointsOnly;
            cached.decimate = decimate;
            cached.revision = revision;
            cached.valid = true;
            ++m_tracePreparationCount;
        } else {
            cached.trace.color = channel.color;
        }
        if (cached.trace.low <= cached.trace.high) {
            widenRange(cached.trace.low);
            widenRange(cached.trace.high);
        }
        traces.push_back(std::cref(cached.trace));
    }

    // 参考波形：先算好要画的线，自动纵轴把它也算进去，不然参考比现在的大时会画到图外面
    m_channelList.clear();
    m_drawnChannels.clear();
    m_channelList.reserve(int(traces.size()));
    m_drawnChannels.reserve(traces.size());
    for (const Trace &trace : traces) {
        m_channelList.append(trace.channel);
        m_drawnChannels.emplace_back(trace.channel, trace.color.rgba());
    }
    const std::vector<ReferenceTrace> &references = referenceTraces(range, m_channelList);
    for (const ReferenceTrace &reference : references) {
        for (const QPointF &point : reference.points)
            widenRange(float(point.y()));
    }

    if (traces.empty()) {
        m_yAnimating = false;
        m_cursorPanel.rect = m_measurePanel.rect = QRectF();
        invalidateMeasurements();
        m_ySmoother.reset();
        m_yTarget.reset();
        QString hint;
        if (!m_showAll && !m_shown.isEmpty()) {
            // 选了通道，只是这些通道现在还没有(设备没连、还没发到这么多路)：说清楚在等哪个
            QStringList waiting;
            for (int channel : shownChannels())
                waiting << QStringLiteral("CH%1").arg(channel);
            if (waiting.size() > 3)
                waiting = waiting.mid(0, 3) << tr("…");
            hint = tr("等待 %1 的数据…\n设备发来这个通道就会画出来").arg(waiting.join(tr("、")));
        } else {
            hint = tr("此图尚未选择通道\n右键选择「通道」，勾选要显示的通道");
        }
        if (gpuLayerActive)
            paintGpuHint(hint);
        else
            drawHint(painter, hint);
        return;
    }
    if (advanceAnimation) {
        if (m_autoY) {
            if (yMin > yMax) {  // 选中的通道全是 NaN
                yMin = -1.0f;
                yMax = 1.0f;
            }
            if (yMax - yMin < 1e-9f) {  // 一条水平直线：上下各留一点
                yMin -= 1.0f;
                yMax += 1.0f;
            }
            m_yTarget.update(double(yMin), double(yMax));
            // 算出来的是目标范围，显示的范围往它滑过去，来了个很大的数也不会一下跳过去。
            // 两次重画之间最多按 50 ms 算：数据停了一阵再来，也照样滑过去，不会因为隔得久直接跳到位
            if (!m_ySmoothClock.isValid())
                m_ySmoothClock.start();
            const double elapsed = double(std::min<qint64>(m_ySmoothClock.restart(), 50));
            m_yAnimating = m_ySmoother.step(m_yTarget.low(), m_yTarget.high(), elapsed);
            m_yMin = m_ySmoother.low();  // 记下来：用户开始手动调时，从现在看到的范围接着调
            m_yMax = m_ySmoother.high();
        } else if (m_yZoom.isActive()) {
            // 手动纵轴的滚轮缩放：往目标靠一步(两次重画最多按 50 ms 算)；还没到位没有新数据也接着画
            const double elapsed = double(qMax<qint64>(1, std::min<qint64>(m_yZoomClock.restart(), 50)));
            m_yAnimating = m_yZoom.step(m_yMin, m_yMax, elapsed);
        } else {
            m_yAnimating = false;
        }
    }
    const double yLow = m_yMin;
    const double yHigh = m_yMax;
    if (m_placeYCursors) {
        const double third = (yHigh - yLow) / 3.0;
        m_yCursors = {yLow + third, yHigh - third};
        m_placeYCursors = false;
    }

    const WaveformAxis axis(*m_window, range);
    const bool byTime = axis.framesPerSecond > 0.0;
    auto mapX = [&](double index) {
        if (byTime)
            index = axis.index(firstFrameNumber + index);
        return plot.left() + (index + lead + fraction) * plot.width() / double(span - 1);
    };
    auto mapY = [&](double v) { return plot.bottom() - (v - yLow) * plot.height() / (yHigh - yLow); };
    // 高速滚动时统一吸附整个时间原点(最多半个物理像素)，避免滚动时抗锯齿覆盖率逐列闪动。
    // 组内点仍使用真实采样时刻，不再压到同一列上。
    const double xScale = plot.width() / double(span - 1);
    const double rawOrigin = plot.left() - (double(range.viewFirst()) - fraction) * xScale;
    const double denseOrigin = range.smoothLive ? rawOrigin : std::round(rawOrigin * dpr) / dpr;

    const bool rasterEngine = gpuLayerActive || (painter.paintEngine() && painter.paintEngine()->type() == QPaintEngine::Raster);
    // 列缓存按帧号平移，非等距的接收时间轴改用已有的矢量绘制路径。
    const bool columnFill = !byTime && !m_pointsOnly && rasterEngine && double(span - 1) >= physicalWidth / 4.0;

    // 预先整理 Y 轴与 X 轴刻度文字（网格线和标签复用同一份列表）
    const double yStep = niceStep(yHigh - yLow, qBound(2, int(plot.height() / 28), 5));  // 矮的图上少几个刻度
    const double magnitude = qMax(std::abs(yLow), std::abs(yHigh));
    const int digits = qBound(3, int(std::ceil(std::log10(magnitude / yStep))) + 2, 12);
    m_yLabels.clear();
    for (double y = std::ceil(yLow / yStep) * yStep; y <= yHigh; y += yStep) {
        const double py = mapY(y);
        m_yLabels.emplace_back(py, QString::number(std::abs(y) < yStep * 1e-6 ? 0.0 : y, 'g', digits));
    }

    m_xLabels.clear();
    if (m_window->hasFrameInterval()) {
        const qint64 lastFrame = firstFrameNumber + count - 1;
        const double tFirst = m_window->timeOfFrame(double(firstFrameNumber));
        const double tLast = m_window->timeOfFrame(double(lastFrame));
        const double tStep = range.lead > 0
            ? niceStep(double(span) * m_window->secondsOfFrame(1.0), 6)
            : niceStep(tLast > tFirst ? tLast - tFirst : double(count) * m_window->secondsOfFrame(1.0), 6);
        for (double t = std::ceil(tFirst / tStep) * tStep; tStep > 0.0 && t <= tLast + tStep * 1e-9; t += tStep) {
            const double px = mapX(m_window->frameOfTime(t, firstFrameNumber, lastFrame) - double(firstFrameNumber));
            if (px > plot.right() + 0.5)
                continue;
            m_xLabels.emplace_back(px, FrameTime::format(t, tStep));
        }
    } else {
        const double xStep = niceStep(double(span), 6);
        for (double x = std::ceil(firstFrameNumber / xStep) * xStep; x < firstFrameNumber + count; x += xStep) {
            const double px = mapX(x - firstFrameNumber);
            if (px > plot.right() + 0.5)
                continue;
            m_xLabels.emplace_back(px, QString::number(qint64(x)));
        }
    }

    // 先排版，状态提示仍在上层，右上角统计放在网格和所有曲线之间。
    const QFontMetrics tagMetrics(fixedFont());
    const double tagHeight = tagMetrics.height() + 4;
    const double tagTop = plot.top() + 6;
    struct StatusTag { QRectF box; QString text; QColor color; };
    QVarLengthArray<StatusTag, 6> statusTags;
    double x = plot.left() + 6 + m_titleReserve;
    auto addStatus = [&](const QString &text, const QColor &color) {
        const double w = tagMetrics.horizontalAdvance(text) + 12;
        statusTags.append(StatusTag{QRectF(x, tagTop, w, tagHeight), text, color});
        x += w + 6;
    };
    switch (m_window->triggerState()) {
    case TimeWindow::TriggerState::Off:
        break;
    case TimeWindow::TriggerState::Triggered:
        if (!m_window->isPaused())
            addStatus(tr("已触发"), Theme::color(QStringLiteral("success")));
        break;
    case TimeWindow::TriggerState::Rolling:
        if (!m_window->isPaused())
            addStatus(tr("没等到触发 · 自动滚动"), axisText());
        break;
    case TimeWindow::TriggerState::Waiting:
        if (!m_window->isPaused())
            addStatus(tr("等待触发"), pausedText());
        break;
    case TimeWindow::TriggerState::Stopped:
        addStatus(tr("单次触发 · 点「继续」再等一次"), manualText());
        break;
    }
    if (!m_reference.isEmpty())
        addStatus(tr("参考：%1").arg(m_reference.fileName), axisText());
    QPointF infoPos;
    bool showInfo = false;
    if (m_infoVisible && plot.width() >= 240.0) {
        const auto &trigger = m_window->trigger();
        const bool hasTrigger = trigger.enabled && trigger.channel >= 0 && trigger.channel < m_store->count()
                                && isChannelShown(trigger.channel);
        const double right = infoRightEdge(plot, hasTrigger);
        const QString fullInfo = tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(count).arg(traces.size());
        const QString compactInfo = tr("%1 FPS").arg(m_fps);
        const double fullWidth = tagMetrics.horizontalAdvance(fullInfo) + 12;
        const bool useCompact = plot.width() < 380.0 || (right - fullWidth < x + 8.0);
        const QString &info = useCompact ? compactInfo : fullInfo;
        const double w = useCompact ? tagMetrics.horizontalAdvance(compactInfo) + 12 : fullWidth;
        QRectF box(right - w, tagTop, w, tagHeight);
        if (box.left() < x + 4.0)
            box.translate(0, tagHeight + 4);
        m_infoRect = box;
        infoPos = QPointF(qRound(box.x() * dpr) / dpr, qRound(box.y() * dpr) / dpr);
        const QSize pixels(qCeil(w * dpr), qCeil(tagHeight * dpr));
        const QColor bg = overlayBackground();
        const QColor fg = axisText();
        if (m_infoTag.size() != pixels || m_infoTag.devicePixelRatio() != dpr || m_infoText != info
            || m_infoBg != bg || m_infoFg != fg || m_infoFont != fixedFont()) {
            m_infoTag = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
            m_infoTag.setDevicePixelRatio(dpr);
            m_infoTag.fill(Qt::transparent);
            m_infoText = info;
            m_infoBg = bg;
            m_infoFg = fg;
            m_infoFont = fixedFont();
            QPainter tag(&m_infoTag);
            tag.setFont(m_infoFont);
            tag.setPen(Qt::NoPen);
            tag.setBrush(bg);
            const QRectF local(QPointF(), box.size());
            tag.drawRoundedRect(local, 4, 4);
            tag.setPen(fg);
            tag.drawText(local, Qt::AlignCenter, info);
        }
        showInfo = true;
        if (gpuLayerActive) m_gpuInfoPos = infoPos;
    } else {
        m_infoRect = QRectF();
    }
    auto drawInfo = [&](QPainter &target) {
        if (showInfo) target.drawImage(infoPos, m_infoTag);
    };

    // ---- CPU 自适应静态底图缓存：实时滚动零额外复制，暂停悬停 / 拖游标 / 重绘直接贴缓存 ----
    std::vector<quint64> currentRevisions;
    currentRevisions.reserve(traces.size());
    for (const Trace &trace : traces)
        currentRevisions.push_back(m_traceCache[size_t(trace.channel)].revision);

    bool cpuBaseHit = false;
    bool cpuBaseBuilding = false;
    QPainter cpuBasePainter;
    const QColor baseFill = background(this);
    if (!byTime && !gpu && rasterEngine && baseFill.alpha() == 255 && !property("velixExporting").toBool()) {
        if (columnFill && !m_scrollState.valid) {
            // 测试通过清空 m_scrollState.valid 强制全图重画校验与滚动像素一致性，绕过静态底图缓存
            m_cpuBaseCacheValid = false;
            m_cpuBaseKeyValid = false;
            m_cpuBaseStaticStreak = 0;
        } else {
            const QSize basePixels(qMax(1, int(std::round(double(width()) * dpr))),
                                   qMax(1, int(std::round(double(height()) * dpr))));
            CpuBaseKey baseKey;
            baseKey.pixels = basePixels;
            baseKey.dpr = dpr;
            baseKey.plot = plot;
            baseKey.bgColor = baseFill.rgba();
            baseKey.gridColor = grid().rgba();
            baseKey.axisColor = axisText().rgba();
            baseKey.overlayColor = overlayBackground().rgba();
            baseKey.viewFirst = range.viewFirst();
            baseKey.count = range.count;
            baseKey.lead = range.lead;
            baseKey.fraction = range.fraction;
            baseKey.yLow = yLow;
            baseKey.yHigh = yHigh;
            baseKey.opacity = m_window->transitionOpacity();
            baseKey.pointsOnly = m_pointsOnly;
            baseKey.hasFrameInterval = m_window->hasFrameInterval();
            baseKey.frameIntervalUs = m_window->frameIntervalUs();
            baseKey.xLabels = m_xLabels;
            baseKey.refRevision = m_reference.isEmpty() ? 0 : m_referenceRevision;
            baseKey.channels = m_drawnChannels;
            baseKey.revisions = currentRevisions;

            if (!m_cpuBaseKeyValid || !(m_cpuBaseKey == baseKey)) {
                m_cpuBaseKey = std::move(baseKey);
                m_cpuBaseKeyValid = true;
                m_cpuBaseStaticStreak = 1;
                m_cpuBaseCacheValid = false;
            } else {
                ++m_cpuBaseStaticStreak;
                if (m_cpuBaseCacheValid && m_cpuBaseCache.size() == basePixels) {
                    painter.drawImage(QPointF(0, 0), m_cpuBaseCache);
                    m_yAxisRight = m_cpuBaseYAxisRight;
                    cpuBaseHit = true;
                } else {
                    if (m_cpuBaseCache.size() != basePixels)
                        m_cpuBaseCache = QImage(basePixels, QImage::Format_ARGB32_Premultiplied);
                    m_cpuBaseCache.setDevicePixelRatio(dpr);
                    m_cpuBaseCache.fill(baseFill);
                    cpuBasePainter.begin(&m_cpuBaseCache);
                    cpuBasePainter.setFont(fixedFont());
                    cpuBaseBuilding = true;
                }
            }
        }
    }

    // ---- 3. 网格与底层（CPU 路径直接绘制；GPU 路径送往批次网格矩形 + 按需底部 X 轴条） ----
    const QColor gridColor = grid();
    const auto snap = [dpr](double v) { return std::floor(v * dpr) / dpr; };
    auto drawGridAndXLabels = [&](QPainter &targetPainter) {
        const bool targetRaster = targetPainter.paintEngine() && targetPainter.paintEngine()->type() == QPaintEngine::Raster;
        auto gridHLine = [&](double y, double x1, double x2) {
            if (targetRaster) {
                targetPainter.fillRect(QRectF(snap(x1), snap(y), snap(x2) - snap(x1) + 1.0 / dpr, 1.0 / dpr), gridColor);
            } else {
                targetPainter.setPen(QPen(gridColor, 0));
                targetPainter.drawLine(QPointF(x1, y), QPointF(x2, y));
            }
        };
        auto gridVLine = [&](double x, double y1, double y2) {
            if (targetRaster) {
                targetPainter.fillRect(QRectF(snap(x), snap(y1), 1.0 / dpr, snap(y2) - snap(y1) + 1.0 / dpr), gridColor);
            } else {
                targetPainter.setPen(QPen(gridColor, 0));
                targetPainter.drawLine(QPointF(x, y1), QPointF(x, y2));
            }
        };
        gridHLine(plot.top(), plot.left(), plot.right());
        gridHLine(plot.bottom(), plot.left(), plot.right());
        gridVLine(plot.left(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);
        gridVLine(plot.right(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);
        for (const auto &[py, label] : m_yLabels) {
            Q_UNUSED(label);
            gridHLine(py, plot.left(), plot.right());
        }
        for (const auto &[px, text] : m_xLabels) {
            gridVLine(px, plot.top(), plot.bottom());
            drawXLabel(targetPainter, fontMetrics, px, plot.bottom() + 4, text, 0, width());
        }
    };

    auto drawReferenceTraces = [&](QPainter &targetPainter) {
        if (references.empty())
            return;
        targetPainter.save();
        targetPainter.setClipRect(plot);
        targetPainter.setRenderHint(QPainter::Antialiasing);
        for (const ReferenceTrace &reference : references) {
            QColor color = reference.color;
            color.setAlphaF(color.alphaF() * 0.7f);
            targetPainter.setPen(QPen(color, 1.2, Qt::DashLine));
            QPainterPath path;
            bool penDown = false;
            auto addPoint = [&](double px, double v) {
                if (!std::isfinite(v)) {
                    penDown = false;
                    return;
                }
                const QPointF point(px, mapY(v));
                if (penDown)
                    path.lineTo(point);
                else
                    path.moveTo(point);
                penDown = true;
            };
            for (const QPointF &point : reference.points)
                addPoint(point.x(), point.y());
            targetPainter.drawPath(path);
        }
        targetPainter.restore();
    };

    auto drawVectorTraces = [&](QPainter &targetPainter) {
        targetPainter.save();
        targetPainter.setClipRect(plot);
        targetPainter.setOpacity(m_window->transitionOpacity());
        targetPainter.setRenderHint(QPainter::Antialiasing, !m_pointsOnly);
        for (const Trace &trace : traces) {
            if (m_pointsOnly) {
                m_dotPoints.clear();
                m_dotColumns.clear();
                if (decimate && trace.bins) {
                    const qint64 colBase = qint64(firstColumn);
                    for (const auto &bin : *trace.bins) {
                        if (!bin.hasFinite())
                            continue;
                        const int k = int(std::clamp<qint64>(bin.number - colBase, 0, columnCount - 1));
                        const double px = byTime ? mapX(double(bin.firstFrame - firstFrameNumber)) : snappedColumnX0 + double(k) / dpr;
                        const double yLo = mapY(double(bin.low));
                        if (bin.low == bin.high)
                            m_dotPoints.append(QPointF(px, yLo));
                        else
                            m_dotColumns.append(QLineF(px, yLo, px, mapY(double(bin.high))));
                    }
                } else {
                    m_dotPoints.reserve(int(trace.lo.size()));
                    for (size_t i = 0; i < trace.lo.size(); ++i) {
                        if (std::isfinite(trace.lo[i]))
                            m_dotPoints.append(QPointF(mapX(double(i) - double(extra)), mapY(double(trace.lo[i]))));
                    }
                }
                QPen dot(trace.color, 3.0);
                dot.setCapStyle(Qt::RoundCap);
                targetPainter.setPen(dot);
                targetPainter.drawPoints(m_dotPoints);
                targetPainter.setPen(QPen(trace.color, 2.0));
                targetPainter.drawLines(m_dotColumns);
                continue;
            }
            QPen curvePen(trace.color, 1.0);
            curvePen.setCapStyle(Qt::FlatCap);
            targetPainter.setPen(curvePen);
            m_lineSegments.clear();
            QPointF previous;
            bool penDown = false;
            auto addPoint = [&](double px, float v) {
                if (!std::isfinite(v)) {
                    penDown = false;
                    return;
                }
                const QPointF point(px, mapY(double(v)));
                if (penDown)
                    m_lineSegments.append(QLineF(previous, point));
                previous = point;
                penDown = true;
            };
            if (decimate && trace.bins) {
                m_lineSegments.reserve(int(trace.bins->size() * 4));
                for (const auto &bin : *trace.bins) {
                    const qint64 binStart = bin.firstFrame;
                    const qsizetype n = bin.pointCount();
                    for (qsizetype j = 0; j < n; ++j) {
                        const Binning::EnvelopePoint &pt = bin.pointAt(j);
                        addPoint(byTime ? mapX(double(binStart + pt.offset - firstFrameNumber))
                                        : denseOrigin + double(binStart + pt.offset) * xScale, pt.value);
                    }
                }
            } else {
                m_lineSegments.reserve(int(trace.lo.size()));
                for (size_t i = 0; i < trace.lo.size(); ++i)
                    addPoint(byTime ? mapX(double(i) - extra)
                                    : denseOrigin + double(firstFrameNumber - extra + qint64(i)) * xScale, trace.lo[i]);
            }
            targetPainter.drawLines(m_lineSegments);
        }
        targetPainter.restore();
    };

    auto drawYLabels = [&](QPainter &targetPainter, QRectF *boundsOut) {
        const QFontMetrics tagMetrics = targetPainter.fontMetrics();
        const double tagHeight = tagMetrics.height() + 4;
        const double tagTop = plot.top() + 6;
        const double avoidLeft = m_titleReserve > 0
            ? plot.left() + 56.0
            : (statusTags.isEmpty() ? plot.right() : statusTags.front().box.left());
        const QRectF topRow = avoidLeft < plot.right()
            ? QRectF(avoidLeft, plot.top(), plot.right() - avoidLeft, tagTop + tagHeight + 2 - plot.top())
            : QRectF();
        m_yAxisRight = plot.left() + 48;
        for (const auto &[py, text] : m_yLabels) {
            const QRectF box = drawYLabel(targetPainter, fontMetrics, plot, py, text, topRow);
            if (!box.isEmpty()) {
                m_yAxisRight = std::max(m_yAxisRight, box.right());
                if (boundsOut)
                    *boundsOut = boundsOut->isEmpty() ? box : boundsOut->united(box);
            }
        }
    };

    auto renderColumnTraces = [&](QPainter *targetPainter) {
        QElapsedTimer fillClock;
        fillClock.start();
        const QSize canvas(int(std::ceil(plot.width() * dpr)), int(std::ceil(plot.height() * dpr)));
        const qint64 origin = std::llround(denseOrigin * dpr);
        // 列缓存只能按整像素平移。小数位移变化时重新计算覆盖率，CPU 和 GPU 都不能沿用旧列。
        const double subpixel = range.smoothLive ? denseOrigin * dpr - origin : 0.0;
        if (subpixel != m_scrollState.subpixel)
            m_scrollState.valid = false;
        m_scrollState.subpixel = subpixel;
        const bool useGpuCurveShader = gpuLayerActive && columnFill && m_gpu->supportsCurveShader()
            && int(traces.size()) <= CurveSpanBuffer::kMaxChannels;

        if (useGpuCurveShader) {
            m_curveColors.clear();
            m_curveColors.reserve(traces.size());
            for (const Trace &trace : traces)
                m_curveColors.push_back(trace.color);

            const ScrollState &last = m_scrollState;
            const bool canReuseAll = last.valid && last.gpuCurveShader && last.canvas == canvas && last.dpr == dpr
                && last.framesPerColumn == framesPerColumn && last.decimate == decimate
                && last.channels == m_drawnChannels && last.total == m_store->totalFrames()
                && origin == last.origin && last.revisions == currentRevisions
                && m_curveSpans.width() == canvas.width() && m_curveSpans.channelCount() == int(traces.size());
            if (!canReuseAll) {
                bool scrolled = false;
                int writeFrom = 0;
                if (last.valid && last.gpuCurveShader && last.canvas == canvas && last.dpr == dpr
                    && last.framesPerColumn == framesPerColumn && last.decimate == decimate
                    && last.channels == m_drawnChannels && origin <= last.origin
                    && last.origin - origin < canvas.width() / 2) {
                    const int shift = int(last.origin - origin);
                    const double recent = double(last.total - RingBuffer<float>::kChunkSize);
                    const int recentColumn = int(std::floor((denseOrigin + recent * xScale - plot.left()) * dpr));
                    int redrawFrom = std::min(canvas.width() - shift, recentColumn) - 4;
                    const double lastFrame = ((double(redrawFrom + 2) / dpr + plot.left()) - denseOrigin) / xScale
                        + std::ceil(framesPerColumn) + 1.0;
                    const qsizetype keep = qBound<qsizetype>(0, qsizetype(lastFrame) - (firstFrameNumber - extra) + 1,
                                                            count + extra);
                    for (size_t i = 0; redrawFrom > 0 && i < traces.size(); ++i) {
                        const auto &samples = m_store->channel(traces[i].get().channel).samples;
                        const qsizetype changed = samples.firstChangedSince(first - extra, keep, last.revisions[i]);
                        if (changed < 0)
                            continue;
                        const double frame = double(firstFrameNumber - extra + changed) - std::ceil(framesPerColumn) - 1.0;
                        const int column = int(std::floor((denseOrigin + frame * xScale - plot.left()) * dpr)) - 4;
                        redrawFrom = std::min(redrawFrom, column);
                    }
                    if (redrawFrom > 0)
                        scrolled = m_curveSpans.beginScrolled(canvas.width(), int(traces.size()), shift, redrawFrom);
                    if (scrolled)
                        writeFrom = redrawFrom;
                }
                if (!scrolled)
                    m_curveSpans.begin(canvas.width(), int(traces.size()));
                m_scrolledFrames += scrolled ? 1 : 0;

                const double absFromFrame = writeFrom > 0
                    ? ((double(writeFrom) - dpr - 4.0) / dpr + plot.left() - denseOrigin) / xScale
                    : -1.0;
                for (size_t ti = 0; ti < traces.size(); ++ti) {
                    const Trace &trace = traces[ti];
                    m_rasterPoints.clear();
                    auto add = [&](double frame, float value) {
                        m_rasterPoints.emplace_back((denseOrigin + frame * xScale - plot.left()) * dpr, double(value));
                    };
                    if (decimate && trace.bins) {
                        m_rasterPoints.reserve(trace.bins->size() * 4);
                        auto binIt = trace.bins->begin();
                        if (writeFrom > 0) {
                            binIt = std::lower_bound(trace.bins->begin(), trace.bins->end(), absFromFrame,
                                                     [](const Binning::EnvelopeCache::Bin &b, double f) {
                                                         return double(b.firstFrame + b.count) <= f;
                                                     });
                            if (binIt != trace.bins->begin())
                                --binIt;
                        }
                        for (; binIt != trace.bins->end(); ++binIt) {
                            const qint64 binStart = binIt->firstFrame;
                            const qsizetype n = binIt->pointCount();
                            for (qsizetype j = 0; j < n; ++j) {
                                const Binning::EnvelopePoint &pt = binIt->pointAt(j);
                                add(double(binStart + pt.offset), pt.value);
                            }
                        }
                    } else {
                        m_rasterPoints.reserve(trace.lo.size());
                        size_t start = 0;
                        if (writeFrom > 0) {
                            const double relFrame = absFromFrame - double(firstFrameNumber - extra);
                            if (relFrame > 1.0)
                                start = std::min(trace.lo.size(), size_t(std::floor(relFrame)) - 1);
                        }
                        for (size_t i = start; i < trace.lo.size(); ++i)
                            add(double(firstFrameNumber - extra + qint64(i)), trace.lo[i]);
                    }
                    m_curveSpans.drawPolyline(int(ti), m_rasterPoints, dpr);
                    m_columnPointCount += m_rasterPoints.size();
                }
            }

            m_gpuTraces.valid = true;
            m_gpuTraces.useCurveShader = true;
            m_gpuTraces.rect = QRectF(plot.left(), plot.top(), canvas.width() / dpr, plot.height());
            m_gpuTraces.clip = plot;
            m_gpuTraces.opacity = m_window->transitionOpacity();
            m_gpuTraces.yLow = yLow;
            m_gpuTraces.yHigh = yHigh;
            m_gpuTraces.lineWidth = dpr;

            m_lastFillMs = fillClock.nsecsElapsed() / 1e6;
            m_scrollState.valid = true;
            m_scrollState.gpuCurveShader = true;
            m_scrollState.canvas = canvas;
            m_scrollState.dpr = dpr;
            m_scrollState.yMin = yLow;
            m_scrollState.yMax = yHigh;
            m_scrollState.framesPerColumn = framesPerColumn;
            m_scrollState.decimate = decimate;
            m_scrollState.origin = origin;
            m_scrollState.total = m_store->totalFrames();
            m_scrollState.channels = m_drawnChannels;
            m_scrollState.revisions = currentRevisions;
            return;
        }

        const bool towardTarget = m_autoY && m_yTarget.isValid() && m_yTarget.high() > m_yTarget.low();
        const double rasterLow = towardTarget ? m_yTarget.low() : yLow;
        const double rasterHigh = towardTarget ? m_yTarget.high() : yHigh;
        auto rasterY = [&](float value) {
            return (rasterHigh - double(value)) * plot.height() / (rasterHigh - rasterLow) * dpr;
        };
        bool scrolled = false;
        int writeFrom = 0;
        const ScrollState &last = m_scrollState;
        if (last.valid && !last.gpuCurveShader && last.canvas == canvas && last.dpr == dpr && last.yMin == rasterLow
            && last.yMax == rasterHigh && last.framesPerColumn == framesPerColumn && last.decimate == decimate
            && last.channels == m_drawnChannels && origin <= last.origin && last.origin - origin < canvas.width() / 2) {
            const int shift = int(last.origin - origin);
            const double recent = double(last.total - RingBuffer<float>::kChunkSize);
            const int recentColumn = int(std::floor((denseOrigin + recent * xScale - plot.left()) * dpr));
            int redrawFrom = std::min(canvas.width() - shift, recentColumn) - 4;
            const double lastFrame = ((double(redrawFrom + 2) / dpr + plot.left()) - denseOrigin) / xScale
                + std::ceil(framesPerColumn) + 1.0;
            const qsizetype keep = qBound<qsizetype>(0, qsizetype(lastFrame) - (firstFrameNumber - extra) + 1, count + extra);
            for (size_t i = 0; redrawFrom > 0 && i < traces.size(); ++i) {
                const auto &samples = m_store->channel(traces[i].get().channel).samples;
                const qsizetype changed = samples.firstChangedSince(first - extra, keep, last.revisions[i]);
                if (changed < 0)
                    continue;
                const double frame = double(firstFrameNumber - extra + changed) - std::ceil(framesPerColumn) - 1.0;
                const int column = int(std::floor((denseOrigin + frame * xScale - plot.left()) * dpr)) - 4;
                redrawFrom = std::min(redrawFrom, column);
            }
            if (redrawFrom > 0)
                scrolled = m_columnRaster.beginScrolled(canvas, dpr, shift, redrawFrom);
            if (scrolled)
                writeFrom = redrawFrom;
        }
        if (!scrolled)
            m_columnRaster.begin(canvas, dpr);
        m_scrolledFrames += scrolled ? 1 : 0;
        const double absFromFrame = writeFrom > 0
            ? ((double(writeFrom) - dpr - 4.0) / dpr + plot.left() - denseOrigin) / xScale
            : -1.0;
        for (const Trace &trace : traces) {
            m_rasterPoints.clear();
            auto add = [&](double frame, float value) {
                m_rasterPoints.emplace_back((denseOrigin + frame * xScale - plot.left()) * dpr, rasterY(value));
            };
            if (decimate && trace.bins) {
                m_rasterPoints.reserve(trace.bins->size() * 4);
                auto binIt = trace.bins->begin();
                if (writeFrom > 0) {
                    binIt = std::lower_bound(trace.bins->begin(), trace.bins->end(), absFromFrame,
                                             [](const Binning::EnvelopeCache::Bin &b, double f) {
                                                 return double(b.firstFrame + b.count) <= f;
                                             });
                    if (binIt != trace.bins->begin())
                        --binIt;
                }
                for (; binIt != trace.bins->end(); ++binIt) {
                    const qint64 binStart = binIt->firstFrame;
                    const qsizetype n = binIt->pointCount();
                    for (qsizetype j = 0; j < n; ++j) {
                        const Binning::EnvelopePoint &pt = binIt->pointAt(j);
                        add(double(binStart + pt.offset), pt.value);
                    }
                }
            } else {
                m_rasterPoints.reserve(trace.lo.size());
                size_t start = 0;
                if (writeFrom > 0) {
                    const double relFrame = absFromFrame - double(firstFrameNumber - extra);
                    if (relFrame > 1.0)
                        start = std::min(trace.lo.size(), size_t(std::floor(relFrame)) - 1);
                }
                for (size_t i = start; i < trace.lo.size(); ++i)
                    add(double(firstFrameNumber - extra + qint64(i)), trace.lo[i]);
            }
            m_columnRaster.drawPolyline(m_rasterPoints, trace.color, dpr);
            m_columnPointCount += m_rasterPoints.size();
        }

        const bool stretched = rasterLow != yLow || rasterHigh != yHigh;
        if (gpu) {
            const double scale = (rasterHigh - rasterLow) / (yHigh - yLow);
            const double top = stretched ? plot.top() + (yHigh - rasterHigh) / (yHigh - yLow) * plot.height() : plot.top();
            m_gpuTraces.valid = true;
            m_gpuTraces.useCurveShader = false;
            m_gpuTraces.rect = QRectF(plot.left(), top, canvas.width() / dpr, canvas.height() / dpr * (stretched ? scale : 1.0));
            m_gpuTraces.clip = plot;
            m_gpuTraces.opacity = m_window->transitionOpacity();
        } else if (targetPainter) {
            targetPainter->save();
            targetPainter->setClipRect(plot);
            targetPainter->setOpacity(m_window->transitionOpacity());
            if (stretched) {
                targetPainter->setRenderHint(QPainter::SmoothPixmapTransform);
                const double scale = (rasterHigh - rasterLow) / (yHigh - yLow);
                targetPainter->translate(0.0, plot.top() + (yHigh - rasterHigh) / (yHigh - yLow) * plot.height());
                targetPainter->scale(1.0, scale);
                targetPainter->translate(0.0, -plot.top());
            }
            for (const QRect &part : m_columnRaster.paintedRects())
                targetPainter->drawImage(QPointF(plot.left() + part.left() / dpr, plot.top() + part.top() / dpr),
                                         m_columnRaster.image(), part);
            targetPainter->restore();
        }

        m_lastFillMs = fillClock.nsecsElapsed() / 1e6;
        m_scrollState.valid = true;
        m_scrollState.gpuCurveShader = false;
        m_scrollState.canvas = canvas;
        m_scrollState.dpr = dpr;
        m_scrollState.yMin = rasterLow;
        m_scrollState.yMax = rasterHigh;
        m_scrollState.framesPerColumn = framesPerColumn;
        m_scrollState.decimate = decimate;
        m_scrollState.origin = origin;
        m_scrollState.total = m_store->totalFrames();
        m_scrollState.channels = m_drawnChannels;
        m_scrollState.revisions = currentRevisions;
    };

    // ---- 分支 A：正常 CPU 绘制（含连续静态底图缓存命中 / 填充 / 首帧直画） ----
    if (!gpu) {
        if (!cpuBaseHit) {
            QPainter &scenePainter = cpuBaseBuilding ? cpuBasePainter : painter;
            drawGridAndXLabels(scenePainter);
            drawReferenceTraces(scenePainter);
            if (columnFill) {
                renderColumnTraces(&scenePainter);
            } else {
                m_scrollState.valid = false;
                drawVectorTraces(scenePainter);
            }
            drawYLabels(scenePainter, nullptr);
            if (cpuBaseBuilding) {
                cpuBasePainter.end();
                m_cpuBaseYAxisRight = m_yAxisRight;
                m_cpuBaseCacheValid = true;
                painter.drawImage(QPointF(0, 0), m_cpuBaseCache);
            }
        }
    } else if (!gpuLayerActive) {
        // ---- 分支 B：TestReference::gpuLayersMatchCpu（gpu == true && m_gpu == nullptr）兼容路径 ----
        drawGridAndXLabels(painter);
        drawReferenceTraces(painter);
        if (columnFill) {
            renderColumnTraces(nullptr);
        } else {
            m_scrollState.valid = false;
            drawVectorTraces(painter);
        }
        painter.end();
        painter.begin(&m_gpuOver);
        painter.setFont(fixedFont());
        drawYLabels(painter, nullptr);
    } else {
        // ---- 分支 C：完整 GPU 合成路径（网格 GPU 批次、底层 X 轴条缓存、RGBA32F 曲线或回退、上层键值/脏矩形） ----
        auto addGridH = [&](double y, double x1, double x2) {
            m_gpuGridRects.push_back({QRectF(snap(x1), snap(y), snap(x2) - snap(x1) + 1.0 / dpr, 1.0 / dpr), gridColor});
        };
        auto addGridV = [&](double x, double y1, double y2) {
            m_gpuGridRects.push_back({QRectF(snap(x), snap(y1), 1.0 / dpr, snap(y2) - snap(y1) + 1.0 / dpr), gridColor});
        };
        addGridH(plot.top(), plot.left(), plot.right());
        addGridH(plot.bottom(), plot.left(), plot.right());
        addGridV(plot.left(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);
        addGridV(plot.right(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);
        for (const auto &[py, label] : m_yLabels) {
            Q_UNUSED(label);
            addGridH(py, plot.left(), plot.right());
        }
        for (const auto &[px, text] : m_xLabels) {
            Q_UNUSED(text);
            addGridV(px, plot.top(), plot.bottom());
        }

        const bool needFullUnder = !references.empty() || !columnFill;
        if (!needFullUnder) {
            if (m_xLabels.empty()) {
                m_gpuUnderHasContent = false;
                m_gpuUnderChanged = false;
            } else {
                const int stripTopPx = std::clamp(int(std::floor(plot.bottom() * dpr)), 0, m_gpuPixels.height());
                const QSize stripSize(m_gpuPixels.width(), std::max(1, m_gpuPixels.height() - stripTopPx));
                m_gpuUnderRect = QRectF(0.0, double(stripTopPx) / dpr, double(stripSize.width()) / dpr,
                                        double(stripSize.height()) / dpr);
                GpuUnderKey underKey;
                underKey.pixels = m_gpuPixels;
                underKey.dpr = dpr;
                underKey.plotBottom = plot.bottom();
                underKey.axisColor = axisText().rgba();
                underKey.xLabels = m_xLabels;
                if (m_gpuUnderKeyValid && m_gpuUnderStripMode && m_gpuUnder.size() == stripSize
                    && m_gpuUnderKey == underKey) {
                    m_gpuUnderHasContent = true;
                    m_gpuUnderChanged = false;
                } else {
                    if (m_gpuUnder.size() != stripSize)
                        m_gpuUnder = QImage(stripSize, QImage::Format_ARGB32_Premultiplied);
                    m_gpuUnder.setDevicePixelRatio(dpr);
                    m_gpuUnder.fill(Qt::transparent);
                    QPainter up(&m_gpuUnder);
                    up.setFont(fixedFont());
                    up.translate(0.0, -double(stripTopPx) / dpr);
                    for (const auto &[px, text] : m_xLabels)
                        drawXLabel(up, fontMetrics, px, plot.bottom() + 4, text, 0, width());
                    m_gpuUnderHasContent = true;
                    m_gpuUnderChanged = true;
                    m_gpuUnderStripMode = true;
                    m_gpuUnderKey = std::move(underKey);
                    m_gpuUnderKeyValid = true;
                }
            }
        } else {
            if (m_gpuUnder.size() != m_gpuPixels)
                m_gpuUnder = QImage(m_gpuPixels, QImage::Format_ARGB32_Premultiplied);
            m_gpuUnder.setDevicePixelRatio(dpr);
            m_gpuUnder.fill(Qt::transparent);
            QPainter up(&m_gpuUnder);
            up.setFont(fixedFont());
            for (const auto &[px, text] : m_xLabels)
                drawXLabel(up, fontMetrics, px, plot.bottom() + 4, text, 0, width());
            drawReferenceTraces(up);
            if (!columnFill) {
                m_scrollState.valid = false;
                drawVectorTraces(up);
            }
            m_gpuUnderRect = QRectF();
            m_gpuUnderHasContent = true;
            m_gpuUnderChanged = true;
            m_gpuUnderStripMode = false;
            m_gpuUnderKeyValid = false;
        }

        if (columnFill)
            renderColumnTraces(nullptr);
    }

    auto drawTagsAndOverlays = [&](QPainter &targetPainter, QRectF *boundsOut) {
        if (!gpuLayerActive)
            drawInfo(targetPainter);
        for (const auto &tag : statusTags) {
            targetPainter.setPen(Qt::NoPen);
            targetPainter.setBrush(overlayBackground());
            targetPainter.drawRoundedRect(tag.box, 4, 4);
            targetPainter.setPen(tag.color);
            targetPainter.drawText(tag.box, Qt::AlignCenter, tag.text);
            if (boundsOut)
                *boundsOut = boundsOut->isEmpty() ? tag.box : boundsOut->united(tag.box);
        }

        drawTrigger(targetPainter, range, m_channelList);
        if (m_window->cursorsShown() || m_yCursorsShown)
            drawCursors(targetPainter, range, m_channelList);
        if (m_measureShown)
            drawMeasurements(targetPainter, range, m_channelList);
        if (m_hovering && m_dragAxis == DragAxis::None && !m_dragTrigger && m_dragYCursor < 0 && !m_dragPanel && !panelAt(m_hoverPos)
            && plot.contains(m_hoverPos)) {
            drawHover(targetPainter, range, m_channelList);
        }
    };

    if (!gpuLayerActive) {
        drawTagsAndOverlays(painter, nullptr);
        return;
    }

    // GPU 上层键值缓存与局部脏区更新
    const bool hoverActive = m_hovering && m_dragAxis == DragAxis::None && !m_dragTrigger && m_dragYCursor < 0 && !m_dragPanel
        && !panelAt(m_hoverPos) && plot.contains(m_hoverPos);
    GpuOverKey overKey;
    overKey.pixels = m_gpuPixels;
    overKey.dpr = dpr;
    overKey.plot = plot;
    overKey.yLow = yLow;
    overKey.yHigh = yHigh;
    overKey.titleReserve = m_titleReserve;
    overKey.paused = m_window->isPaused();
    overKey.scrolledBack = range.scrolledBack;
    overKey.triggerState = int(m_window->triggerState());
    overKey.autoY = m_autoY;
    overKey.refFileName = m_reference.isEmpty() ? QString() : m_reference.fileName;
    overKey.count = count;
    const auto &trig = m_window->trigger();
    overKey.triggerEnabled = trig.enabled;
    overKey.triggerChannel = trig.channel;
    overKey.triggerLevel = trig.level;
    const double trigM = m_window->triggerMarkerFrame();
    overKey.triggerMarker = (trig.enabled && std::isfinite(trigM)) ? trigM : 0.0;
    if (m_closeControl) {
        const QPoint c = mapFromGlobal(m_closeControl->mapToGlobal(QPoint()));
        overKey.closeRect = QRect(c, m_closeControl->size());
    }
    overKey.cursorsShown = m_window->cursorsShown();
    if (overKey.cursorsShown) {
        overKey.cursorA = m_window->cursorFrame(TimeWindow::CursorA);
        overKey.cursorB = m_window->cursorFrame(TimeWindow::CursorB);
        overKey.activeCursor = m_activeCursor;
    }
    if (m_yCursorsShown) {
        overKey.yCursors = m_yCursors;
        overKey.activeYCursor = m_activeYCursor;
    }
    if (overKey.cursorsShown || m_yCursorsShown) {
        overKey.cursorAnchor = m_cursorPanel.anchor;
        overKey.cursorCollapsed = m_cursorPanel.collapsed;
    }
    overKey.measureShown = m_measureShown;
    overKey.measureRevision = m_measureRevision;
    if (overKey.measureShown) {
        overKey.measureAnchor = m_measurePanel.anchor;
        overKey.measureCollapsed = m_measurePanel.collapsed;
    }
    overKey.hovering = hoverActive;
    overKey.hoverPos = hoverActive ? m_hoverPos : QPointF();
    overKey.bgColor = background(this).rgba();
    overKey.axisColor = axisText().rgba();
    overKey.overlayColor = overlayBackground().rgba();
    overKey.legendColor = legendText().rgba();
    overKey.pausedColor = pausedText().rgba();
    overKey.manualColor = manualText().rgba();
    overKey.successColor = Theme::color(QStringLiteral("success")).rgba();
    overKey.cursorColor = measureCursor().rgba();
    overKey.crosshairColor = crosshair().rgba();
    if (overKey.cursorsShown || overKey.hovering || overKey.triggerEnabled) {
        overKey.viewFirst = range.viewFirst();
        overKey.span = range.span();
        overKey.fraction = range.fraction;
        overKey.windowDt = m_window->frameIntervalUs();
        overKey.channels = m_drawnChannels;
        overKey.revisions = currentRevisions;
        overKey.refRevision = m_reference.isEmpty() ? 0 : m_referenceRevision;
        if (m_window->hasTimestamp() || byTime)
            overKey.xLabels = m_xLabels;
    }

    if (m_gpuOverKeyValid && m_gpuOver.size() == m_gpuPixels && m_gpuOverKey == overKey) {
        m_gpuOverHasContent = true;
        m_gpuOverChanged = false;
        return;
    }

    const bool resizedOver = m_gpuOver.size() != m_gpuPixels;
    if (resizedOver) {
        m_gpuOver = QImage(m_gpuPixels, QImage::Format_ARGB32_Premultiplied);
        m_gpuOverPrevFull = true;
        m_gpuOverPrevBounds = QRect();
    }
    m_gpuOver.setDevicePixelRatio(dpr);

    const bool complexOverlay = trig.enabled || overKey.cursorsShown || m_yCursorsShown || m_measureShown || hoverActive;
    if (complexOverlay || m_gpuOverPrevFull || m_gpuOverPrevBounds.isEmpty()) {
        m_gpuOver.fill(Qt::transparent);
        QPainter op(&m_gpuOver);
        op.setFont(fixedFont());
        QRectF logicalBounds;
        QRectF *boundsPtr = complexOverlay ? nullptr : &logicalBounds;
        drawYLabels(op, boundsPtr);
        drawTagsAndOverlays(op, boundsPtr);
        QRect currPx;
        if (!complexOverlay && !logicalBounds.isEmpty()) {
            const QRectF padded = logicalBounds.adjusted(-4.0, -4.0, 4.0, 4.0);
            currPx = QRectF(padded.left() * dpr, padded.top() * dpr, padded.width() * dpr, padded.height() * dpr)
                         .toAlignedRect()
                         .intersected(m_gpuOver.rect());
        }
        m_gpuOverDirty = QRect();
        m_gpuOverPrevFull = complexOverlay || currPx.isEmpty();
        m_gpuOverPrevBounds = m_gpuOverPrevFull ? QRect() : currPx;
    } else {
        for (int y = m_gpuOverPrevBounds.top(); y <= m_gpuOverPrevBounds.bottom(); ++y) {
            std::memset(m_gpuOver.scanLine(y) + size_t(m_gpuOverPrevBounds.left()) * sizeof(QRgb), 0,
                        size_t(m_gpuOverPrevBounds.width()) * sizeof(QRgb));
        }
        QPainter op(&m_gpuOver);
        op.setFont(fixedFont());
        QRectF logicalBounds;
        drawYLabels(op, &logicalBounds);
        drawTagsAndOverlays(op, &logicalBounds);
        QRect currPx;
        if (!logicalBounds.isEmpty()) {
            const QRectF padded = logicalBounds.adjusted(-4.0, -4.0, 4.0, 4.0);
            currPx = QRectF(padded.left() * dpr, padded.top() * dpr, padded.width() * dpr, padded.height() * dpr)
                         .toAlignedRect()
                         .intersected(m_gpuOver.rect());
        }
        m_gpuOverDirty = m_gpuOverPrevBounds.united(currPx).intersected(m_gpuOver.rect());
        m_gpuOverPrevBounds = currPx;
        m_gpuOverPrevFull = currPx.isEmpty();
    }
    m_gpuOverHasContent = true;
    m_gpuOverChanged = true;
    m_gpuOverKey = std::move(overKey);
    m_gpuOverKeyValid = true;
}

