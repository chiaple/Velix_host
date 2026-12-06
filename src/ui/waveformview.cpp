#include "ui/smoothing.h"
#include "ui/waveformview.h"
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
    const double presentation = m_window->playbackPresentationEnd();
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
    requestVisualFrame();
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

// 这一段的第一帧画在绘图区最左边，最后一帧画在最右边，中间均匀分开
double WaveformView::xOfFrame(const TimeWindow::Range &range, qint64 frame) const
{
    const QRectF plot = plotRect();
    // range.fraction：往回翻了不到一帧的零头，整体再往右挪这么多(拖动时画面跟手)
    return plot.left() + (double(frame - range.viewFirst()) + range.fraction) * plot.width()
                             / double(qMax<qsizetype>(1, range.span() - 1));
}

// 反过来：横坐标 x 离哪一帧最近。超出两头就算最边上那一帧
qint64 WaveformView::frameAtX(const TimeWindow::Range &range, double x) const
{
    const QRectF plot = plotRect();
    const double index = (x - plot.left()) * double(qMax<qsizetype>(1, range.span() - 1)) / plot.width() - range.fraction;
    // 左边空着的地方没有数据：算最老的那一帧
    return range.viewFirst() + qBound<qint64>(range.lead, std::llround(index), qMax<qsizetype>(range.lead, range.span() - 1));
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
        if (m_triggerHandle.contains(pos))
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
    if (!m_window->cursorsShown() || (key != Qt::Key_Left && key != Qt::Key_Right)) {
        QWidget::keyPressEvent(event);  // 不是我们要的键：交给父控件
        return;
    }
    const qint64 step = (event->modifiers() & Qt::ShiftModifier) ? 10 : 1;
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
        // 两张图跟显卡绘制层的画面一样大(物理像素)，按逻辑像素画
        const qreal dpr = devicePixelRatioF();
        for (QImage *image : {&m_gpuUnder, &m_gpuOver}) {
            if (image->size() != pixels)
                *image = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
            image->setDevicePixelRatio(dpr);
            image->fill(Qt::transparent);
        }
        m_gpuTraces = GpuTraces();
        {
            QPainter painter(&m_gpuUnder);
            paintScene(painter, true);
        }
        WaveformGpuLayer::Frame frame;
        frame.under = &m_gpuUnder;
        frame.over = &m_gpuOver;
        frame.background = background(this);
        if (m_gpuTraces.valid) {
            frame.traces = &m_columnRaster;
            frame.traceRect = m_gpuTraces.rect;
            frame.traceClip = m_gpuTraces.clip;
            frame.traceOpacity = m_gpuTraces.opacity;
        }
        return frame;
    });
    m_gpu->setGeometry(rect());
    // 显卡用不了(驱动、图形接口出错)：退回 CPU 画
    connect(m_gpu, &QRhiWidget::renderFailed, this, [this] {
        qWarning().noquote() << tr("示波器显卡绘制初始化失败，改用 CPU 绘制");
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

    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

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

    if (plot.width() < 20 || plot.height() < 20) { m_yAnimating = false; return; }
    if (count < 2) {
        m_yAnimating = false;
        m_cursorPanel.rect = m_measurePanel.rect = QRectF();
        invalidateMeasurements();
        m_ySmoother.reset();  // 数据清空了：下次有数据直接到位，不从清空前的范围滑过来
        m_yTarget.reset();
        drawHint(painter, m_window->isPaused() ? tr("显示已暂停\n点击底部「继续」查看数据")
                                              : tr("等待数据…\n连接后自动识别 JustFloat / FireWater / 文字"));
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
    std::vector<double> columnX;
    if (decimate && m_pointsOnly) {
        // 每组正好一物理像素宽：只算第一组的位置，对齐到屏幕像素(高分屏按物理像素)，后面每组严格加一个物理像素。
        // 每组各算各的小数再各自取整的话，个别组会因为浮点误差取整到隔壁像素，画面里随机地左右跳，看着在闪
        const double centerFrame = (firstColumn + 0.5) * framesPerColumn;
        const double x0 = plot.left() + (centerFrame - double(range.viewFirst()) + fraction)
                                            * plot.width() / double(span - 1);
        const double snapped = std::round(x0 * dpr) / dpr;
        columnX.resize(size_t(columnCount));
        for (int k = 0; k < columnCount; ++k)
            columnX[size_t(k)] = snapped + double(k) / dpr;
    }

    m_traceCache.resize(size_t(m_store->count()));
    std::vector<std::reference_wrapper<const Trace>> traces;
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

        auto &cached = m_traceCache[size_t(c)];
        const auto revision = channel.samples.rangeRevision(first - extra, count + extra);
        if (!cached.valid || cached.firstFrame != firstFrameNumber - extra || cached.count != count + extra
            || cached.framesPerColumn != framesPerColumn || cached.pointsOnly != m_pointsOnly
            || cached.revision != revision) {
            Trace trace;
            trace.channel = c;
            trace.color = channel.color;
            trace.low = std::numeric_limits<float>::max();
            trace.high = std::numeric_limits<float>::lowest();
            auto widenTrace = [&](float value) {
                if (std::isfinite(value)) {
                    trace.low = std::min(trace.low, value);
                    trace.high = std::max(trace.high, value);
                }
            };
            if (decimate && !m_pointsOnly) {
                trace.envelope = cached.envelopeCache.update(channel.samples, first - extra, count + extra,
                                                           range.firstFrameNumber - extra, framesPerColumn);
                for (const auto &point : trace.envelope) widenTrace(point.value);
            } else if (decimate) {
                trace.lo.assign(size_t(columnCount), kNaN);
                trace.hi.assign(size_t(columnCount), kNaN);
                // 第 frame 帧落在哪一组(见上面 columnX 的说明)。帧号是一帧帧往上数的，不用每个点都做除法：
                // 记着下一组从第几帧开始(nextStart)，数到了就换到下一组，每个点只比一下
                double frame = double(range.firstFrameNumber);
                size_t column = 0;
                double nextStart = (firstColumn + 1.0) * framesPerColumn;
                channel.samples.forEach(first, count, [&](float v) {
                    while (frame >= nextStart && column + 1 < size_t(columnCount)) {
                        ++column;
                        nextStart = (firstColumn + double(column) + 1.0) * framesPerColumn;
                    }
                    frame += 1.0;
                    if (!std::isfinite(v))
                        return;
                    float &lo = trace.lo[column];
                    float &hi = trace.hi[column];
                    if (std::isnan(lo)) {
                        lo = hi = v;
                    } else {
                        lo = std::min(lo, v);
                        hi = std::max(hi, v);
                    }
                });
                std::for_each(trace.hi.begin(), trace.hi.end(), widenTrace);
            } else {
                trace.lo.reserve(size_t(count + extra));
                channel.samples.forEach(first - extra, count + extra, [&](float v) { trace.lo.push_back(v); });
            }
            std::for_each(trace.lo.begin(), trace.lo.end(), widenTrace);
            cached.trace = std::move(trace);
            cached.firstFrame = firstFrameNumber - extra;
            cached.count = count + extra;
            cached.framesPerColumn = framesPerColumn;
            cached.pointsOnly = m_pointsOnly;
            cached.revision = revision;
            cached.valid = true;
            ++m_tracePreparationCount;
        }
        if (cached.trace.low <= cached.trace.high) {
            widenRange(cached.trace.low);
            widenRange(cached.trace.high);
        }
        traces.push_back(std::cref(cached.trace));
    }

    // 参考波形：先算好要画的线，自动纵轴把它也算进去，不然参考比现在的大时会画到图外面
    QList<int> drawnChannels;
    for (const Trace &trace : traces)
        drawnChannels.append(trace.channel);
    const std::vector<ReferenceTrace> references = referenceTraces(range, drawnChannels);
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
        if (!m_showAll && !m_shown.isEmpty()) {
            // 选了通道，只是这些通道现在还没有(设备没连、还没发到这么多路)：说清楚在等哪个
            QStringList waiting;
            for (int channel : shownChannels())
                waiting << QStringLiteral("CH%1").arg(channel);
            if (waiting.size() > 3)
                waiting = waiting.mid(0, 3) << tr("…");
            drawHint(painter, tr("等待 %1 的数据…\n设备发来这个通道就会画出来").arg(waiting.join(tr("、"))));
        } else {
            drawHint(painter, tr("此图尚未选择通道\n右键选择「通道」，勾选要显示的通道"));
        }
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

    auto mapX = [&](double index) { return plot.left() + (index + lead + fraction) * plot.width() / double(span - 1); };
    auto mapY = [&](double v) { return plot.bottom() - (v - yLow) * plot.height() / (yHigh - yLow); };
    // 所有连线统一吸附整个时间原点(最多半个物理像素)，避免滚动时抗锯齿覆盖率逐列闪动。
    // 组内点仍使用真实采样时刻，不再压到同一列上。
    const double xScale = plot.width() / double(span - 1);
    const double denseOrigin = std::round((plot.left() - (double(range.viewFirst()) - fraction) * xScale) * dpr) / dpr;

    // ---- 3. 网格和刻度 ----
    // 网格线都是横平竖直的一像素细线：画到屏幕上时直接填一像素宽的长条，一次写一整段内存。
    // QPainter 画细线是一个像素一个像素地填，高分屏上一根竖线八百多个像素，网格加起来占了画一帧一成多的时间。
    // 导出 SVG / PDF 时照旧画线(保留矢量)
    const bool rasterGrid = painter.paintEngine()->type() == QPaintEngine::Raster;
    const QColor gridColor = grid();
    auto snap = [dpr](double v) { return std::floor(v * dpr) / dpr; };
    auto gridHLine = [&](double y, double x1, double x2) {
        if (rasterGrid) {
            painter.fillRect(QRectF(snap(x1), snap(y), snap(x2) - snap(x1) + 1.0 / dpr, 1.0 / dpr), gridColor);
        } else {
            painter.setPen(QPen(gridColor, 0));
            painter.drawLine(QPointF(x1, y), QPointF(x2, y));
        }
    };
    auto gridVLine = [&](double x, double y1, double y2) {
        if (rasterGrid) {
            painter.fillRect(QRectF(snap(x), snap(y1), 1.0 / dpr, snap(y2) - snap(y1) + 1.0 / dpr), gridColor);
        } else {
            painter.setPen(QPen(gridColor, 0));
            painter.drawLine(QPointF(x, y1), QPointF(x, y2));
        }
    };
    gridHLine(plot.top(), plot.left(), plot.right());
    gridHLine(plot.bottom(), plot.left(), plot.right());
    gridVLine(plot.left(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);
    gridVLine(plot.right(), plot.top() + 1.0 / dpr, plot.bottom() - 1.0 / dpr);

    const double yStep = niceStep(yHigh - yLow, qBound(2, int(plot.height() / 28), 5));  // 矮的图上少几个刻度
    // 有效数字位数跟着刻度间隔走：放大很多倍时 1.0001 和 1.0002 也要能分清
    const double magnitude = qMax(std::abs(yLow), std::abs(yHigh));
    const int digits = qBound(3, int(std::ceil(std::log10(magnitude / yStep))) + 2, 12);
    // 网格线先画；刻度数字等曲线画完再画(见第 5 步)，压在曲线上面才看得清
    std::vector<std::pair<double, QString>> yLabels;
    for (double y = std::ceil(yLow / yStep) * yStep; y <= yHigh; y += yStep) {
        const double py = mapY(y);
        gridHLine(py, plot.left(), plot.right());
        yLabels.emplace_back(py, QString::number(std::abs(y) < yStep * 1e-6 ? 0.0 : y, 'g', digits));
    }

    if (m_window->hasFrameInterval()) {
        // 设了 Δt：刻度按时间取整(0、0.5 ms、1 ms……)，再换回帧号算位置。刻度不一定正好落在某一帧上。
        // 开了时间戳通道时第几帧是什么时刻按时间戳算(丢帧、发得不匀时刻度间距跟着变)
        const qint64 lastFrame = firstFrameNumber + count - 1;
        const double tFirst = m_window->timeOfFrame(double(firstFrameNumber));
        const double tLast = m_window->timeOfFrame(double(lastFrame));
        // 刻度间隔按整屏算：不够一屏时(左边空着)间隔也不跟着数据变
        const double tStep = range.lead > 0 ? niceStep(double(span) * m_window->secondsOfFrame(1.0), 6)
                                            : niceStep(tLast > tFirst ? tLast - tFirst : double(count) * m_window->secondsOfFrame(1.0), 6);
        for (double t = std::ceil(tFirst / tStep) * tStep; tStep > 0.0 && t <= tLast + tStep * 1e-9; t += tStep) {
            const double px = mapX(m_window->frameOfTime(t, firstFrameNumber, lastFrame) - double(firstFrameNumber));
            if (px > plot.right() + 0.5)  // 往右挪了零点几帧：最右边那个刻度可能挪出去了
                continue;
            gridVLine(px, plot.top(), plot.bottom());
            drawXLabel(painter, px, plot.bottom() + 4, FrameTime::format(t, tStep), 0, width());
        }
    } else {
        const double xStep = niceStep(double(span), 6);
        for (double x = std::ceil(firstFrameNumber / xStep) * xStep; x < firstFrameNumber + count; x += xStep) {
            const double px = mapX(x - firstFrameNumber);
            if (px > plot.right() + 0.5)
                continue;
            gridVLine(px, plot.top(), plot.bottom());
            drawXLabel(painter, px, plot.bottom() + 4, QString::number(qint64(x)), 0, width());
        }
    }

    // ---- 4a. 参考波形：虚线，压在现在的曲线下面 ----
    if (!references.empty()) {
        painter.save();
        painter.setClipRect(plot);
        painter.setRenderHint(QPainter::Antialiasing);
        for (const ReferenceTrace &reference : references) {
            QColor color = reference.color;
            color.setAlphaF(color.alphaF() * 0.7f);
            painter.setPen(QPen(color, 1.2, Qt::DashLine));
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
            for (const QPointF &point : reference.points) addPoint(point.x(), point.y());
            painter.drawPath(path);
        }
        painter.restore();
    }

    // ---- 4. 画曲线：遇到 NaN 断开 ----
    painter.save();
    painter.setClipRect(plot);
    painter.setOpacity(m_window->transitionOpacity());  // 继续时离最新很远：曲线淡入
    // 点多(每个物理像素列至少四分之一个点)时按列填像素(见 ColumnRaster)：数据跳变很大、纵轴每帧都在变，
    // 也只是逐行写内存，不会像抗锯齿描线那样一帧几十毫秒。
    // 点少(放大看细节)时线段又长又少，交给 QPainter 抗锯齿描线，斜线更圆滑，耗时也小。
    // 导出 SVG / PDF 时画的不是位图，照旧描线，保留矢量
    const bool columnFill = !m_pointsOnly && painter.paintEngine()->type() == QPaintEngine::Raster
        && double(span - 1) >= physicalWidth / 4.0;
    if (columnFill) {
        QElapsedTimer fillClock; fillClock.start();
        const QSize canvas(int(std::ceil(plot.width() * dpr)), int(std::ceil(plot.height() * dpr)));
        // 画布按纵轴要去的地方(自动纵轴的目标范围)画，不按正在滑的范围：纵轴滑的那零点几秒里，
        // 画布只在开始时整张画一次，之后每帧只画新进来的几列，贴到窗口上时再按现在的范围竖着拉伸。
        // 不然纵轴每滑一步都得整张重画，数据密、跳变大时一帧十几毫秒，一超出范围就卡一下。
        // 目标范围一定包住了所有数据，拉伸时不会有曲线被切掉；滑到位以后两个范围一样，就是原样贴
        const bool towardTarget = m_autoY && m_yTarget.isValid() && m_yTarget.high() > m_yTarget.low();
        const double rasterLow = towardTarget ? m_yTarget.low() : yLow;
        const double rasterHigh = towardTarget ? m_yTarget.high() : yHigh;
        auto rasterY = [&](float value) {  // 画布上的纵坐标(物理像素)
            return (rasterHigh - double(value)) * plot.height() / (rasterHigh - rasterLow) * dpr;
        };
        // 实时滚动：新的一帧只是上一帧整体左移几个像素、右边多了几列新数据。
        // 纵轴、每列点数、画哪些通道和颜色都没变，左边那部分的数据也没被改写(比如 function 重算)时，
        // 上一帧的图左移，只重画右边几列(见 ColumnRaster::beginScrolled)；不然整个重画
        const qint64 origin = std::llround(denseOrigin * dpr);  // 时间原点在物理像素上的位置，每帧整像素地往左挪
        std::vector<std::pair<int, QRgb>> drawn;
        for (const Trace &trace : traces)
            drawn.emplace_back(trace.channel, trace.color.rgba());
        bool scrolled = false;
        int writeFrom = 0;  // 左移接着画时从第几列(物理像素)开始重画
        const ScrollState &last = m_scrollState;
        if (last.valid && last.canvas == canvas && last.dpr == dpr && last.yMin == rasterLow && last.yMax == rasterHigh
            && last.framesPerColumn == framesPerColumn && last.decimate == decimate && last.channels == drawn
            && origin <= last.origin && last.origin - origin < canvas.width() / 2) {
            const int shift = int(last.origin - origin);
            // 右边要重画的：新进来的 shift 列，加上旧图最右边还没收全的一组、线宽影响到的几列。
            // 数据的版本号按块记(RingBuffer::kChunkSize 帧一块)，新数据所在那一块整块都算变过，
            // 所以从上一帧最后收到的那块开头起都重画，左边只检查更早的数据有没有被改写
            const double recent = double(last.total - RingBuffer<float>::kChunkSize);
            const int recentColumn = int(std::floor((denseOrigin + recent * xScale - plot.left()) * dpr));
            int redrawFrom = std::min(canvas.width() - shift, recentColumn) - 4;
            // 左边留着的那部分用到的数据(多算一组和线宽)，从上一帧到现在有没有被改写。
            // 改写过(function 在后台算完晚一点写回去)：从最早改过的那一块往右重画，更左边的照样留着
            const double lastFrame = ((double(redrawFrom + 2) / dpr + plot.left()) - denseOrigin) / xScale
                                     + std::ceil(framesPerColumn) + 1.0;
            const qsizetype keep = qBound<qsizetype>(0, qsizetype(lastFrame) - (firstFrameNumber - extra) + 1, count + extra);
            for (size_t i = 0; redrawFrom > 0 && i < traces.size(); ++i) {
                const auto &samples = m_store->channel(traces[i].get().channel).samples;
                const qsizetype changed = samples.firstChangedSince(first - extra, keep, last.revisions[i]);
                if (changed < 0)
                    continue;
                // 改过的那一帧前面一组也会画到它的列里(降采样按组画最小到最大)，多退一组和线宽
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
        std::vector<QPointF> points;
        // 左移接着画时只重画右边几列：只把那附近的点交给 ColumnRaster(往左多留线宽和一个点连线)，
        // 不用每帧把整个窗口上万个点都换算一遍坐标再一个个跳过
        const double fromFrame = writeFrom > 0
            ? ((double(writeFrom) - dpr - 4.0) / dpr + plot.left() - denseOrigin) / xScale - double(firstFrameNumber - extra)
            : -1.0;  // 相对 firstFrameNumber - extra 的帧位置
        for (const Trace &trace : traces) {
            points.clear();
            points.reserve(decimate ? trace.envelope.size() : trace.lo.size());
            // 画布左上角是绘图区左上角；纵坐标是 NaN 时 mapY 也是 NaN，画的时候在那里断线
            auto add = [&](double frame, float value) {
                points.emplace_back((denseOrigin + frame * xScale - plot.left()) * dpr, rasterY(value));
            };
            if (decimate) {
                auto begin = trace.envelope.begin();
                if (fromFrame > 0.0) {
                    begin = std::lower_bound(trace.envelope.begin(), trace.envelope.end(), fromFrame,
                                             [](const auto &point, double frame) { return double(point.offset) < frame; });
                    if (begin != trace.envelope.begin())
                        --begin;  // 前一个点：跟重画区里的第一个点连上
                }
                for (auto it = begin; it != trace.envelope.end(); ++it)
                    add(double(firstFrameNumber - extra) + double(it->offset), it->value);
            } else {
                const size_t start = fromFrame > 1.0 ? std::min(trace.lo.size(), size_t(std::floor(fromFrame)) - 1) : 0;
                for (size_t i = start; i < trace.lo.size(); ++i)
                    add(double(firstFrameNumber - extra + qint64(i)), trace.lo[i]);
            }
            m_columnRaster.drawPolyline(points, trace.color, dpr);  // 线宽 1 个逻辑像素
            m_columnPointCount += points.size();
        }
        // 只贴画了曲线的几块，不贴整张透明画布。纵轴还在往目标滑：竖着拉伸到现在的范围
        // (画布第 r 行是数值 v，现在 v 该画在 top + (yHigh - v) / (yHigh - yLow) × 高 那里，对 r 是线性的)
        const bool stretched = rasterLow != yLow || rasterHigh != yHigh;
        if (gpu) {
            // 显卡绘制：画布由显卡贴上去(只上传新画的几列)，这里只记下贴在哪里。拉伸跟下面 QPainter 的变换一样
            const double scale = (rasterHigh - rasterLow) / (yHigh - yLow);
            const double top = stretched ? plot.top() + (yHigh - rasterHigh) / (yHigh - yLow) * plot.height() : plot.top();
            m_gpuTraces.valid = true;
            m_gpuTraces.rect = QRectF(plot.left(), top, canvas.width() / dpr, canvas.height() / dpr * (stretched ? scale : 1.0));
            m_gpuTraces.clip = plot;
            m_gpuTraces.opacity = m_window->transitionOpacity();
        } else if (stretched) {
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            const double scale = (rasterHigh - rasterLow) / (yHigh - yLow);
            painter.translate(0.0, plot.top() + (yHigh - rasterHigh) / (yHigh - yLow) * plot.height());
            painter.scale(1.0, scale);
            painter.translate(0.0, -plot.top());
        }
        if (!gpu) {
            for (const QRect &part : m_columnRaster.paintedRects())
                painter.drawImage(QPointF(plot.left() + part.left() / dpr, plot.top() + part.top() / dpr),
                                  m_columnRaster.image(), part);
        }
        if (stretched && !gpu)
            painter.restore();
        m_lastFillMs = fillClock.nsecsElapsed() / 1e6;
        m_scrollState.valid = true;
        m_scrollState.canvas = canvas;
        m_scrollState.dpr = dpr;
        m_scrollState.yMin = rasterLow;  // 画布按哪个纵轴范围画的
        m_scrollState.yMax = rasterHigh;
        m_scrollState.framesPerColumn = framesPerColumn;
        m_scrollState.decimate = decimate;
        m_scrollState.origin = origin;
        m_scrollState.total = m_store->totalFrames();
        m_scrollState.channels = std::move(drawn);
        m_scrollState.revisions.clear();
        for (const Trace &trace : traces)
            m_scrollState.revisions.push_back(m_store->channel(trace.channel).samples.rangeRevision(first - extra, count + extra));
    } else {
        m_scrollState.valid = false;
        painter.setRenderHint(QPainter::Antialiasing, !m_pointsOnly);
        for (const Trace &trace : traces) {
            if (m_pointsOnly) {
                // 只画点：每个采样点一个圆点；降采样时一列里的点从最小值到最大值画成一小竖线(那一列有很多点)
                QVector<QPointF> points;
                QVector<QLineF> columns;
                if (decimate) {
                    for (int c = 0; c < int(trace.lo.size()); ++c) {
                        const float lo = trace.lo[size_t(c)];
                        const float hi = trace.hi[size_t(c)];
                        if (!std::isfinite(lo))
                            continue;
                        const double px = columnX[size_t(c)];
                        if (hi == lo)
                            points.append(QPointF(px, mapY(double(lo))));
                        else
                            columns.append(QLineF(px, mapY(double(lo)), px, mapY(double(hi))));
                    }
                } else {
                    for (size_t i = 0; i < trace.lo.size(); ++i) {
                        if (std::isfinite(trace.lo[i]))
                            points.append(QPointF(mapX(double(i) - double(extra)), mapY(double(trace.lo[i]))));
                    }
                }
                QPen dot(trace.color, 3.0);
                dot.setCapStyle(Qt::RoundCap);  // 圆点
                painter.setPen(dot);
                painter.drawPoints(points);
                painter.setPen(QPen(trace.color, 2.0));
                painter.drawLines(columns);
                continue;
            }
            // 按线段批量绘制，避免整条宽路径描边产生大量相交轮廓
            QPen curvePen(trace.color, 1.0);
            curvePen.setCapStyle(Qt::FlatCap);
            painter.setPen(curvePen);
            QVector<QLineF> segments;
            segments.reserve(int(decimate ? trace.envelope.size() : trace.lo.size()));
            QPointF previous;
            bool penDown = false;
            auto addPoint = [&](double px, float v) {
                if (!std::isfinite(v)) {
                    penDown = false;
                    return;
                }
                const QPointF point(px, mapY(double(v)));
                if (penDown) segments.append(QLineF(previous, point));
                previous = point;
                penDown = true;
            };
            if (decimate) {
                for (const auto &point : trace.envelope)
                    addPoint(denseOrigin + double(firstFrameNumber - extra + point.offset) * xScale, point.value);
            } else {
                for (size_t i = 0; i < trace.lo.size(); ++i)
                    addPoint(denseOrigin + double(firstFrameNumber - extra + qint64(i)) * xScale, trace.lo[i]);
            }
            painter.drawLines(segments);
        }
    }
    painter.restore();
    if (gpu) {
        // 下面的都压在曲线上面：换到上层那张图上画
        painter.end();
        painter.begin(&m_gpuOver);
        painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    }

    const QFontMetrics metrics = painter.fontMetrics();
    const double tagHeight = metrics.height() + 4;
    const double tagTop = plot.top() + 6;

    // ---- 5. 纵轴刻度数字：在绘图区里面的左边。最上面一行留给名字、暂停这些提示和帧率，撞上的刻度不画 ----
    const QRectF topRow(plot.left(), plot.top(), plot.width(), tagTop + tagHeight + 2 - plot.top());
    m_yAxisRight = plot.left() + 48;  // 一个刻度都没画出来时，左边 48 像素也算刻度那一条
    for (const auto &[py, text] : yLabels) {  // 结构化绑定(C++17)：把 pair 的两个成员直接拆成两个变量
        const QRectF box = drawYLabel(painter, plot, py, text, topRow);
        m_yAxisRight = std::max(m_yAxisRight, box.right());
    }

    // ---- 6. 浮在绘图区里的提示：左上角(控件名字的右边)暂停、往回翻、纵轴手动；
    //         右上角刷新率和点数(鼠标不在控件上时才画；鼠标移上来时那里换成 ✕) ----
    // 每条文字底下垫一块半透明圆角底色，压在曲线上也看得清
    auto drawOverlay = [&](const QRectF &box, const QString &text, const QColor &color) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(color);
        painter.drawText(box, Qt::AlignCenter, text);
    };

    double x = plot.left() + 6 + m_titleReserve;
    auto drawTag = [&](const QString &text, const QColor &color) {
        const double width = metrics.horizontalAdvance(text) + 12;
        drawOverlay(QRectF(x, tagTop, width, tagHeight), text, color);
        x += width + 6;
    };
    if (m_window->isPaused()) {
        drawTag(range.scrolledBack > 0 ? tr("已暂停 · 往回 %L1 帧").arg(range.scrolledBack) : tr("已暂停"),
                pausedText());
    }
    switch (m_window->triggerState()) {
    case TimeWindow::TriggerState::Off:
        break;
    case TimeWindow::TriggerState::Triggered:
        if (!m_window->isPaused())
            drawTag(tr("已触发"), Theme::color(QStringLiteral("success")));
        break;
    case TimeWindow::TriggerState::Rolling:
        if (!m_window->isPaused())
            drawTag(tr("没等到触发 · 自动滚动"), axisText());
        break;
    case TimeWindow::TriggerState::Waiting:
        if (!m_window->isPaused())
            drawTag(tr("等待触发"), pausedText());
        break;
    case TimeWindow::TriggerState::Stopped:
        drawTag(tr("单次触发 · 点「继续」再等一次"), manualText());
        break;
    }
    if (!m_autoY)
        drawTag(tr("纵轴手动 · 双击恢复自动"), manualText());
    if (!m_reference.isEmpty())
        drawTag(tr("参考：%1").arg(m_reference.fileName), axisText());

    if (m_infoVisible && plot.width() >= 240.0) {
        const auto &trigger = m_window->trigger();
        const bool hasTrigger = trigger.enabled && trigger.channel >= 0 && trigger.channel < m_store->count()
                                && isChannelShown(trigger.channel);
        const double right = hasTrigger ? triggerHandleRight() - 18.0 - 6.0 : plot.right() - 6.0;
        const QString fullInfo = tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(count).arg(traces.size());
        const QString compactInfo = tr("%1 FPS").arg(m_fps);
        const double fullWidth = metrics.horizontalAdvance(fullInfo) + 12;
        const bool useCompact = plot.width() < 380.0 || (right - fullWidth < x + 8.0);
        const QString &info = useCompact ? compactInfo : fullInfo;
        const double width = useCompact ? metrics.horizontalAdvance(compactInfo) + 12 : fullWidth;
        QRectF box(right - width, tagTop, width, tagHeight);
        if (box.left() < x + 4.0)  // 图太窄，跟左边的提示撞上了：挪到下一行
            box.translate(0, tagHeight + 4);
        drawOverlay(box, info, axisText());
    }

    // ---- 7. 测量游标和鼠标十字线：最后画，压在所有东西上面 ----
    QList<int> channels;
    for (const Trace &trace : traces)
        channels.append(trace.channel);
    drawTrigger(painter, range, channels);
    if (m_window->cursorsShown())
        drawCursors(painter, range, channels);
    if (m_measureShown)
        drawMeasurements(painter, range, channels);
    if (m_hovering && m_dragAxis == DragAxis::None && !m_dragTrigger && !m_dragPanel && !panelAt(m_hoverPos) && plot.contains(m_hoverPos))
        drawHover(painter, range, channels);
}
