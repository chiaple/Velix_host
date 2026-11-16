#include "ui/smoothing.h"
#include "ui/waveformview.h"
#include "ui/displayframeclock.h"
#include "ui/waveformgpurenderer.h"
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

namespace {

// 每秒重画几次跟着屏幕刷新率走(60 Hz 屏 60 次，144 Hz 屏 144 次)，再快屏幕也显示不出来。
// 读不到刷新率时按 60；限制在 30 ~ 240，免得读到怪数
constexpr double kDefaultRefreshRate = 60.0;
constexpr double kMinRefreshRate = 30.0;
constexpr double kMaxRefreshRate = 240.0;

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

constexpr double kTriggerInset = 9.0; // 电平线与 T 标记一起停在边界内，保留完整标记的高度
constexpr double kCursorGrab = 5.0;  // 鼠标离测量游标几个像素以内算"抓住"了它
constexpr int kMaxListedChannels = 8;  // 读数框里最多列几个通道，再多框就太高了

QString formatValue(double value)
{
    return PlotValue::formatValue(value);
}

QString formatDelta(double a, double b)
{
    return PlotValue::formatDelta(a, b);
}

} // namespace

WaveformView::WaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
{
    m_gpuRenderer = std::make_unique<WaveformGpuRenderer>();
    m_gpuWarmupTimer = new QTimer(this);
    m_gpuWarmupTimer->setSingleShot(true);
    connect(m_gpuWarmupTimer, &QTimer::timeout, this, [this] {
        if (isVisible()) m_gpuRenderer->warmUp(size()*devicePixelRatioF(), devicePixelRatioF());
    });
    m_gpuSettleTimer = new QTimer(this);
    m_gpuSettleTimer->setSingleShot(true);
    m_gpuSettleTimer->setInterval(160);
    connect(m_gpuSettleTimer, &QTimer::timeout, this, &WaveformView::requestVisualFrame);
    // 纵轴平滑跟着「设置」里的总开关
    setYSmoothing(Smoothing::axis());
    connect(Smoothing::notifier(), &Smoothing::Notifier::changed, this, [this] { setYSmoothing(Smoothing::axis()); });

    setMinimumSize(200, 60);  // 不能比 3 行高的控件能给的地方大，不然横轴会被挤出去
    setToolTip(tr("滚轮：缩放横轴(所有波形图一起；暂停时以鼠标为中心)\n"
                  "左侧刻度上滚轮，或按住 ⌥ / ⌘ 滚轮：缩放纵轴\n"
                  "上下拖动：平移纵轴；左右拖动：往回翻看(会先暂停，点「继续」回到最新)\n"
                  "双击：纵轴恢复自适应\n"
                  "右键「测量游标」：A / B 两条竖线量两处的差，拖动竖线移动，← / → 一次挪一帧\n"
                  "右键「触发」：周期信号定住不滚动，上下拖右边的 T 改触发电平"));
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
        m_rasterCache.clear();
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
    if (!m_autoY)
        m_ySmoother.setCurrent(m_yMin, m_yMax);  // 从手动时看到的范围滑到自动算出的范围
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
    const double clamped = qBound(kMinRefreshRate, rate, kMaxRefreshRate);
    m_timer->setInterval(qMax(1, qRound(1000.0 / clamped)));
    if (isVisible()) m_timer->start();
    else m_timer->stop();
}

// 刚显示出来时才有窗口句柄(QWindow)，这时接上"换了屏幕"的信号：窗口拖到另一块屏上，按那块屏的刷新率重新设
void WaveformView::showEvent(QShowEvent *event)
{
    m_gpuWarmupTimer->start(0);
    QWidget::showEvent(event);
    if (QWindow *handle = window()->windowHandle())
        connect(handle, &QWindow::screenChanged, this, &WaveformView::updateRefreshRate, Qt::UniqueConnection);
    updateRefreshRate();
    if (QGuiApplication::platformName() == QLatin1String("cocoa"))
        setDisplayFrameClock(DisplayFrameClock::forWidget(this));
}

void WaveformView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // 布局尺寸连续变化时合并预热，停下来后按最终物理尺寸准备。
    if (isVisible()) m_gpuWarmupTimer->start(120);
}

void WaveformView::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    setDisplayFrameClock(nullptr);
    m_rasterCache.clear(); // 后台页面不占用曲线位图缓存。
    m_gpuSettleTimer->stop();
    m_gpuWarmupTimer->stop();
    m_gpuRenderer->releaseFrame();
    m_gpuActive = false;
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
    else QWidget::update();
}

bool WaveformView::needsFrame() const
{
    const bool newData = !m_window->isPaused() && m_store->totalFrames() != m_lastRefreshTotal;
    const double presentation = m_window->playbackPresentationEnd();
    const bool moved = std::isfinite(presentation) && std::abs(presentation - m_lastPresentedEnd) > 1e-6;
    return m_frameDirty || m_yAnimating || m_window->isTransitioning() || newData || moved
        || (m_gpuActive && m_lastGpuWasZooming && !m_window->isZooming())
        || (m_measureShown && m_measurePending && m_measureClock.elapsed() >= 200);
}

bool WaveformView::displayFrame(quint64 serial)
{
    if (!isVisible()) return false;
    m_window->beginPresentationFrame(serial);
    if (!needsFrame()) return false;
    m_lastRefreshTotal = m_store->totalFrames();
    m_displayRange = m_window->currentRange();
    m_frameDirty = false;
    m_countFramePending = true;
    QWidget::update();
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
        if (needsFrame()) QWidget::update();
        m_lastRefreshTotal = m_store->totalFrames();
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

void WaveformView::drawHint(QPainter &painter, const QString &text)
{
    painter.setPen(axisText());
    painter.drawText(rect(), Qt::AlignCenter, text);
}

QStringList WaveformView::measurementFieldKeys()
{
    static const QStringList keys{QStringLiteral("peakToPeak"), QStringLiteral("max"), QStringLiteral("min"),
                                  QStringLiteral("mean"), QStringLiteral("rms"), QStringLiteral("frequency"),
                                  QStringLiteral("duty"), QStringLiteral("integral"), QStringLiteral("absoluteIntegral"),
                                  QStringLiteral("stddev"), QStringLiteral("absolutePeak")};
    return keys;
}

QStringList WaveformView::defaultMeasurementFields()
{
    return measurementFieldKeys().mid(0, 7); // 老布局与新控件保持原来的默认项目。
}

QString WaveformView::measurementFieldLabel(const QString &key)
{
    switch (measurementFieldKeys().indexOf(key)) {
    case 0: return tr("峰峰值");
    case 1: return tr("最大值");
    case 2: return tr("最小值");
    case 3: return tr("平均值");
    case 4: return tr("有效值");
    case 5: return tr("频率 / 周期");
    case 6: return tr("占空比");
    case 7: return tr("积分");
    case 8: return tr("绝对积分");
    case 9: return tr("标准差");
    case 10: return tr("绝对峰值");
    default: return {};
    }
}

void WaveformView::setMeasurementFields(const QStringList &fields)
{
    QStringList normalized;
    for (const auto &key : measurementFieldKeys())
        if (fields.contains(key)) normalized.append(key);
    if (normalized == m_measureFields) return;
    m_measureFields = normalized;
    invalidateMeasurements(); // 扩展项目改变后必须重算。
    requestVisualFrame();
}

void WaveformView::setMeasureShown(bool shown)
{
    if (shown && m_measureFields.isEmpty()) m_measureFields = defaultMeasurementFields();
    m_measureShown = shown;
    invalidateMeasurements();
    requestVisualFrame();
}

void WaveformView::invalidateMeasurements()
{
    m_measureAnalysis->invalidate();
    m_measureRequested.reset();
    m_measureRows.clear();
    m_measureApplied.reset();
    m_measurePending = false;
}

const Measure::Result *WaveformView::measurement(int channel) const
{
    for (const auto &row : m_measureRows)
        if (row.channel == channel) return &row.result;
    return nullptr;
}

QJsonObject WaveformView::measurementReport() const
{
    if (!m_measureApplied || m_measureRows.empty()) return {};
    const auto &key = *m_measureApplied;
    QJsonObject labels;
    const double dt = m_window->hasFrameInterval() ? m_window->secondsOfFrame(1.0) : 0;
    for (const auto &field : key.fields)
        labels.insert(field, field == "frequency" && dt <= 0 ? tr("周期") : measurementFieldLabel(field));
    QJsonArray channels;
    for (const auto &row : m_measureRows) {
        if (row.channel >= m_store->count()) continue;
        const auto &channel = m_store->channel(row.channel);
        const auto &r = row.result;
        QJsonObject values, units;
        for (const auto &field : key.fields) {
            double value = std::numeric_limits<double>::quiet_NaN();
            QString unit = channel.unit;
            if (field == "peakToPeak") value = r.peakToPeak();
            else if (field == "max") value = r.max;
            else if (field == "min") value = r.min;
            else if (field == "mean") value = r.mean;
            else if (field == "rms") value = r.rms;
            else if (field == "stddev") value = r.standardDeviation;
            else if (field == "absolutePeak") value = r.absolutePeak();
            else if (field == "frequency") {
                if (r.hasPeriod()) value = dt > 0 ? 1.0 / (r.periodFrames * dt) : r.periodFrames;
                unit = dt > 0 ? "Hz" : tr("帧");
            } else if (field == "duty") { value = r.duty * 100; unit = "%"; }
            else if (field == "integral" || field == "absoluteIntegral") {
                if (r.integratedIntervals > 0) value = (field == "integral" ? r.integralFrames : r.absoluteIntegralFrames) * (dt > 0 ? dt : 1.0);
                if (!unit.isEmpty()) unit += QChar(0x00b7);
                unit += dt > 0 ? QStringLiteral("s") : tr("帧");
            }
            values.insert(field, r.count > 0 && std::isfinite(value) ? QJsonValue(value) : QJsonValue());
            units.insert(field, unit);
        }
        channels.append(QJsonObject{{"index", row.channel}, {"name", channel.name}, {"validSamples", r.count}, {"values", values}, {"units", units}});
    }
    return {{"version", 1}, {"exportedAt", QDateTime::currentDateTime().toString(Qt::ISODateWithMs)},
            {"fromFrame", key.from}, {"toFrame", key.to}, {"yMin", key.low}, {"yMax", key.high},
            {"frameIntervalUs", m_window->frameIntervalUs()}, {"fields", QJsonArray::fromStringList(key.fields)}, {"labels", labels}, {"channels", channels}};
}

QJsonObject WaveformView::measurementPanelSettings() const
{
    auto save = [](const FloatingPanel &panel) {
        return QJsonObject{{"x", panel.anchor.x()}, {"y", panel.anchor.y()}, {"collapsed", panel.collapsed}};
    };
    return QJsonObject{{"cursor", save(m_cursorPanel)}, {"measure", save(m_measurePanel)}};
}

void WaveformView::setMeasurementPanelSettings(const QJsonObject &settings)
{
    auto read = [](const QJsonObject &json, const QPointF &fallback) {
        FloatingPanel panel(fallback);
        const double x = json.value("x").toDouble(fallback.x());
        const double y = json.value("y").toDouble(fallback.y());
        panel.anchor = QPointF(std::isfinite(x) ? qBound(0.0, x, 1.0) : fallback.x(),
                               std::isfinite(y) ? qBound(0.0, y, 1.0) : fallback.y());
        panel.collapsed = json.value("collapsed").toBool(false);
        return panel;
    };
    m_cursorPanel = read(settings.value("cursor").toObject(), QPointF(1.0, 0.0));
    m_measurePanel = read(settings.value("measure").toObject(), QPointF(1.0, 1.0));
    m_dragPanel = nullptr;
    requestVisualFrame();
}

QRectF WaveformView::panelBounds() const
{
    const QRectF plot = plotRect();
    QRectF bounds = plot.adjusted(10, 10, -10, -10);
    const QFontMetricsF metrics(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    double top = plot.top() + metrics.height() + 16;
    if (m_closeControl) {
        const QPoint corner = mapFromGlobal(m_closeControl->mapToGlobal(QPoint()));
        top = std::max(top, double(corner.y() + m_closeControl->height() + 4));
    }
    bounds.setTop(std::min(top, bounds.bottom() - std::min(bounds.height(), metrics.height() + 8)));
    const auto &trigger = m_window->trigger();
    if (trigger.enabled && trigger.channel >= 0 && trigger.channel < m_store->count() && isChannelShown(trigger.channel))
        bounds.setRight(std::max(bounds.left() + 1, triggerHandleRight() - 18 - 6));
    return bounds;
}

WaveformView::FloatingPanel *WaveformView::panelAt(const QPointF &pos)
{
    if (m_measureShown && m_measurePanel.rect.contains(pos)) return &m_measurePanel;
    if (m_window->cursorsShown() && m_cursorPanel.rect.contains(pos)) return &m_cursorPanel;
    return nullptr;
}

QRectF WaveformView::drawPanel(QPainter &painter, FloatingPanel &panel, const QString &title, const QSizeF &bodySize)
{
    const QFontMetricsF metrics(painter.font());
    const double barHeight = metrics.height() + 8;
    const QRectF bounds = panelBounds();
    const double compactWidth = metrics.horizontalAdvance(&panel == &m_cursorPanel
                                                             ? tr("游标 A/B · Δt -99999.999 ms") : tr("自动测量 · 12 项")) + 30;
    const double width = std::min(bounds.width(), panel.collapsed ? compactWidth : std::max(bodySize.width(), compactWidth));
    const double height = std::min(bounds.height(), panel.collapsed ? barHeight : bodySize.height());
    panel.rect = QRectF(bounds.left() + (bounds.width() - width) * panel.anchor.x(),
                        bounds.top() + (bounds.height() - height) * panel.anchor.y(), width, height);
    panel.foldRect = QRectF(panel.rect.left() + 2, panel.rect.top() + 3, 18, std::min(barHeight, height) - 4);
    painter.setPen(Qt::NoPen);
    painter.setBrush(overlayBackground());
    painter.drawRoundedRect(panel.rect, 4, 4);
    painter.setPen(legendText());
    painter.drawText(panel.foldRect, Qt::AlignCenter, panel.collapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
    if (panel.collapsed) {
        QRectF caption(panel.rect.left() + 26, panel.rect.top(), std::max(0.0, width - 32), height);
        painter.drawText(caption, Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(title, Qt::ElideRight, caption.width()));
        return {};
    }
    return panel.rect; // 展开时直接复用原表头，不额外增加标题栏高度。
}

void WaveformView::movePanel(FloatingPanel &panel, const QPointF &topLeft)
{
    const QRectF bounds = panelBounds();
    const double travelX = std::max(0.0, bounds.width() - panel.rect.width());
    const double travelY = std::max(0.0, bounds.height() - panel.rect.height());
    auto anchor = [](double position, double start, double travel, double previous) {
        if (travel < 1.0) return previous;
        double offset = qBound(0.0, position - start, travel);
        if (offset < 12) offset = 0;
        else if (travel - offset < 12) offset = travel;
        return offset / travel;
    };
    panel.anchor = QPointF(anchor(topLeft.x(), bounds.left(), travelX, panel.anchor.x()),
                           anchor(topLeft.y(), bounds.top(), travelY, panel.anchor.y()));
    requestVisualFrame();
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
    return plot.left() + (double(frame - range.firstFrameNumber) + range.fraction) * plot.width()
                             / double(qMax<qsizetype>(1, range.count - 1));
}

// 反过来：横坐标 x 离哪一帧最近。超出两头就算最边上那一帧
qint64 WaveformView::frameAtX(const TimeWindow::Range &range, double x) const
{
    const QRectF plot = plotRect();
    const double index = (x - plot.left()) * double(qMax<qsizetype>(1, range.count - 1)) / plot.width() - range.fraction;
    return range.firstFrameNumber + qBound<qint64>(0, std::llround(index), qMax<qsizetype>(0, range.count - 1));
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
        const double framesPerPixel = double(qMax<qsizetype>(1, displayedRange().count - 1)) / plot.width();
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
    if (event->type() == QEvent::DevicePixelRatioChange && isVisible()) m_gpuWarmupTimer->start(0);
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

void WaveformView::paintEvent(QPaintEvent *)
{
    QElapsedTimer paintClock; paintClock.start();
    bool usedGpu=false;
    double gpuRenderMs=0;
    WaveformGpuRenderer::Timings gpuTimings;
    auto recordGpuTimings = [&] {
        const auto part = m_gpuRenderer->lastTimings();
        gpuTimings.context += part.context; gpuTimings.allocation += part.allocation;
        gpuTimings.drawing += part.drawing; gpuTimings.resolve += part.resolve; gpuTimings.readback += part.readback;
    };
    const auto previousPoints = m_rasterPointPreparationCount;
    const auto previousBlocks = m_rasterPreparationCount;
    const auto reportSlowFrame = qScopeGuard([this, &paintClock, &usedGpu, &gpuRenderMs, &gpuTimings, previousPoints, previousBlocks] {
        const double elapsed = paintClock.nsecsElapsed() / 1e6;
        auto &reportClock = usedGpu ? m_slowGpuReportClock : m_slowReportClock;
        if (elapsed < 40 || (reportClock.isValid() && reportClock.elapsed() < 10000)) return;
        reportClock.start();
        QString message = tr("波形慢帧：绘制 %1 ms · 窗口 %2 点 × %3 通道 · DPR %4 · 转换 %5 点 · 重画 %6 块 · %7")
            .arg(elapsed, 0, 'f', 1).arg(m_window->size()).arg(m_showAll ? m_store->count() : m_shown.size())
            .arg(devicePixelRatioF()).arg(m_rasterPointPreparationCount - previousPoints)
            .arg(m_rasterPreparationCount - previousBlocks).arg(m_window->isPaused() ? tr("暂停") : tr("滚动"));
        if (usedGpu) message+=tr(" · GPU 绘制/读回 %1 ms（上下文 %2 / 分配 %3 / 描线 %4 / 合成 %5 / 读回 %6）")
            .arg(gpuRenderMs,0,'f',1).arg(gpuTimings.context,0,'f',1).arg(gpuTimings.allocation,0,'f',1)
            .arg(gpuTimings.drawing,0,'f',1).arg(gpuTimings.resolve,0,'f',1).arg(gpuTimings.readback,0,'f',1);
        // 排队到绘制结束后记录，避免日志通知在绘图调用栈里再次请求背景刷新。
        QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
    });
    const bool advanceAnimation = !m_displayClock || m_countFramePending;
    if (!m_displayClock) m_frameDirty = false;
    if (advanceAnimation) ++m_paintsThisSecond;
    m_countFramePending = false; // 背景、遮挡恢复及鼠标重绘不冒充新的波形帧。
    countFrameRate();

    QPainter painter(this);
    painter.fillRect(rect(), background(this));
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    const QRectF plot = plotRect();
    if (advanceAnimation) m_yAnimating = false; // 背景重绘沿用上一帧坐标轴，不能额外推进动画。

    // ---- 1. 这次画哪一段：由共用的时间窗口决定，几个图画的是同一段 ----
    const TimeWindow::Range range = displayedRange();
    const qsizetype first = range.first;
    const qsizetype count = range.count;
    const qint64 firstFrameNumber = range.firstFrameNumber;
    const bool horizontalChanged = m_lastWindowSize>0 && m_lastWindowSize!=m_window->size();
    m_lastWindowSize = m_window->size();
    m_lastGpuWasZooming = m_window->isZooming();
    m_lastPresentedEnd = double(range.firstFrameNumber + range.count) - range.fraction;

    if (plot.width() < 20 || plot.height() < 20) { m_yAnimating = false; return; }
    if (count < 2) {
        m_yAnimating = false;
        m_cursorPanel.rect = m_measurePanel.rect = QRectF();
        invalidateMeasurements();
        m_ySmoother.reset();  // 数据清空了：下次有数据直接到位，不从清空前的范围滑过来
        drawHint(painter, m_window->isPaused() ? tr("显示已暂停\n点击底部「继续」查看数据")
                                              : tr("等待数据…\n连接后自动识别 JustFloat / FireWater / 文字"));
        return;
    }

    // ---- 2. 取出每个可见通道的数据，同时找出纵轴范围(手动纵轴时找出来也不用) ----
    const double dpr = devicePixelRatioF();
    const double physicalWidth = qMax(1.0, plot.width() * dpr);
    const int columns = int(std::ceil(physicalWidth));
    const bool decimate = count > qsizetype(columns) * 2;  // 点比像素多很多才降采样
    // 拖动时不足一帧的零头：整体右移 fraction 帧，左边用前一帧补齐并裁切
    const double fraction = range.fraction;
    const qsizetype extra = fraction > 0.0 && first > 0 ? 1 : 0;
    // 降采样按物理像素分组，每组画最小到最大。分组按数据的绝对帧号定(第 a 帧在第 floor(a / 每组帧数) 组)，
    // 不按画面左边数：画面平移时每组里还是那些点，曲线整体平滑地挪，不会闪、不会一像素一像素地跳。
    // 组的位置按组中间那一帧算横坐标(带小数)，最左、最右两组可能只露出一部分，画在图外面的被裁掉
    const double framesPerColumn = double(count - 1) / physicalWidth;
    const double firstColumn = std::floor(double(range.firstFrameNumber) / framesPerColumn);
    const int columnCount = columns + 2;  // 两头各多一组：左边露半组、右边露半组
    std::vector<double> columnX;
    if (decimate && m_pointsOnly) {
        // 每组正好一物理像素宽：只算第一组的位置，对齐到屏幕像素(高分屏按物理像素)，后面每组严格加一个物理像素。
        // 每组各算各的小数再各自取整的话，个别组会因为浮点误差取整到隔壁像素，画面里随机地左右跳，看着在闪
        const double centerFrame = (firstColumn + 0.5) * framesPerColumn;
        const double x0 = plot.left() + (centerFrame - double(range.firstFrameNumber) + fraction)
                                            * plot.width() / double(count - 1);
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
        if (!m_showAll && !m_shown.isEmpty()) {
            // 选了通道，只是这些通道现在还没有(设备没连、还没发到这么多路)：说清楚在等哪个
            QStringList waiting;
            for (int channel : shownChannels())
                waiting << QStringLiteral("CH%1").arg(channel);
            if (waiting.size() > 3)
                waiting = waiting.mid(0, 3) << tr("…");
            drawHint(painter, tr("等待 %1 的数据…\n设备发来这个通道就会画出来").arg(waiting.join(tr("、"))));
        } else {
            drawHint(painter, tr("这个图还没有选择通道\n右键选「通道」，勾上要显示的通道"));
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
            const float padding = (yMax - yMin) * 0.05f;
            // 算出来的是目标范围，显示的范围往它滑过去，来了个很大的数也不会一下跳过去。
            // 两次重画之间最多按 50 ms 算：数据停了一阵再来，也照样滑过去，不会因为隔得久直接跳到位
            if (!m_ySmoothClock.isValid())
                m_ySmoothClock.start();
            const double elapsed = double(std::min<qint64>(m_ySmoothClock.restart(), 50));
            m_yAnimating = m_ySmoother.step(double(yMin - padding), double(yMax + padding), elapsed);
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
    const bool verticalChanged = m_havePaintedY && (m_lastPaintedYMin!=m_yMin || m_lastPaintedYMax!=m_yMax);
    m_havePaintedY=true;
    m_lastPaintedYMin=m_yMin; m_lastPaintedYMax=m_yMax;
    const double yLow = m_yMin;
    const double yHigh = m_yMax;

    auto mapX = [&](double index) { return plot.left() + (index + fraction) * plot.width() / double(count - 1); };
    auto mapY = [&](double v) { return plot.bottom() - (v - yLow) * plot.height() / (yHigh - yLow); };
    // 所有连线统一吸附整个时间原点(最多半个物理像素)，避免滚动时抗锯齿覆盖率逐列闪动。
    // 组内点仍使用真实采样时刻，不再压到同一列上。
    const double xScale = plot.width() / double(count - 1);
    const double denseOrigin = std::round((plot.left() - (double(firstFrameNumber) - fraction) * xScale) * dpr) / dpr;

    // ---- 3. 网格和刻度 ----
    painter.setPen(QPen(grid(), 0));
    painter.drawRect(plot);

    const double yStep = niceStep(yHigh - yLow, qBound(2, int(plot.height() / 28), 5));  // 矮的图上少几个刻度
    // 有效数字位数跟着刻度间隔走：放大很多倍时 1.0001 和 1.0002 也要能分清
    const double magnitude = qMax(std::abs(yLow), std::abs(yHigh));
    const int digits = qBound(3, int(std::ceil(std::log10(magnitude / yStep))) + 2, 12);
    // 网格线先画；刻度数字等曲线画完再画(见第 5 步)，压在曲线上面才看得清
    std::vector<std::pair<double, QString>> yLabels;
    for (double y = std::ceil(yLow / yStep) * yStep; y <= yHigh; y += yStep) {
        const double py = mapY(y);
        painter.setPen(QPen(grid(), 0));
        painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py));
        yLabels.emplace_back(py, QString::number(std::abs(y) < yStep * 1e-6 ? 0.0 : y, 'g', digits));
    }

    if (m_window->hasFrameInterval()) {
        // 设了 Δt：刻度按时间取整(0、0.5 ms、1 ms……)，再换回帧号算位置。刻度不一定正好落在某一帧上
        const double dt = m_window->secondsOfFrame(1.0);  // 一帧多少秒
        const double tStep = niceStep(double(count) * dt, 6);
        const double tFirst = double(firstFrameNumber) * dt;
        const double tLast = double(firstFrameNumber + count - 1) * dt;
        for (double t = std::ceil(tFirst / tStep) * tStep; t <= tLast + tStep * 1e-9; t += tStep) {
            const double px = mapX(t / dt - double(firstFrameNumber));
            if (px > plot.right() + 0.5)  // 往右挪了零点几帧：最右边那个刻度可能挪出去了
                continue;
            painter.setPen(QPen(grid(), 0));
            painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
            drawXLabel(painter, px, plot.bottom() + 4, FrameTime::format(t, tStep), 0, width());
        }
    } else {
        const double xStep = niceStep(double(count), 6);
        for (double x = std::ceil(firstFrameNumber / xStep) * xStep; x < firstFrameNumber + count; x += xStep) {
            const double px = mapX(x - firstFrameNumber);
            if (px > plot.right() + 0.5)
                continue;
            painter.setPen(QPen(grid(), 0));
            painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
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
    painter.setRenderHint(QPainter::Antialiasing, !m_pointsOnly);
    painter.setOpacity(m_window->transitionOpacity());  // 继续时离最新很远：曲线淡入
    // 缓存固定绝对横坐标的透明小块，实时滚动只重画右端新数据。
    // 每块仍绘制原来的全部线段；不简化、不平滑数据。轴/颜色/采样变化会使几何比较失效。
    // SVG/QPicture 导出保留矢量路径，不使用位图；每个控件最多约 64 MiB，超出时走原绘制路径。
    // 几何持续变化时改用硬件逐帧精绘；停手后由硬件图像预热原来的滚动缓存。
    const bool useGpu = !m_pointsOnly && count>=1024 && m_window->transitionOpacity()==1.0
        && painter.paintEngine()->type()==QPaintEngine::Raster && (m_gpuActive || m_window->isZooming() || horizontalChanged
            || m_yZoom.isActive() || m_yAnimating || verticalChanged || m_dragAxis==DragAxis::Vertical)
        && m_gpuRenderer->initialize();
    usedGpu=useGpu;
    if (useGpu) {
        if (m_autoY && verticalChanged) m_gpuSettleTimer->start();
        m_gpuActive = true;
        if (!m_gpuReported) {
            m_gpuReported = true;
            const QString message = tr("波形缩放硬件绘制：%1").arg(m_gpuRenderer->description());
            QMetaObject::invokeMethod(this,[message] { qInfo().noquote()<<message; },Qt::QueuedConnection);
        }
    }
    QVector<WaveformGpuRenderer::Stroke> gpuStrokes;
    constexpr int blockWidth = 32;
    const int padding = int(std::ceil(dpr * 0.5)) + 1; // 覆盖线宽与抗锯齿边缘，包括更高的缩放比例。
    const int rasterHeight = int(std::ceil(plot.height() * dpr)) + 2 * padding;
    const qint64 bytesPerChannel = qint64(std::ceil(physicalWidth / blockWidth) + 2)
        * (blockWidth + 2 * padding) * rasterHeight * 4;
    int cacheAllowance = int((64 * 1024 * 1024) / qMax<qint64>(1, bytesPerChannel));
    // 收包初期窗口仍在变宽、纵轴/横轴正在缩放时，每帧几何都会变化，直接描线更省。
    const bool stableGeometry = (count == m_window->size() || m_window->isPaused())
        && !m_yAnimating && !m_window->isZooming()
        && (!useGpu || (!m_yZoom.isActive() && m_dragAxis!=DragAxis::Vertical));
    // 连续尖峰会让自动纵轴反复短暂“到位”。等量程稳定一小段时间再交回，
    // 避免每次微调都分通道读回全图、重建所有历史图块。
    const bool automaticRangeSettled = !m_autoY || !m_gpuSettleTimer->isActive();
    const bool handoffGpu = useGpu && stableGeometry && automaticRangeSettled && int(traces.size())<=cacheAllowance
        && std::abs(plot.top()*dpr-std::round(plot.top()*dpr))<1e-6;
    const bool rasterEnabled = (handoffGpu || !useGpu) && !m_pointsOnly && stableGeometry && m_window->transitionOpacity() == 1.0
        && painter.paintEngine()->type() == QPaintEngine::Raster;
    m_rasterCache.resize(size_t(m_store->count()));
    for (int c = 0; c < m_store->count(); ++c)
        if (!isChannelShown(c) || !rasterEnabled) m_rasterCache[size_t(c)].clear();
    for (const Trace &trace : traces) {
        QImage seed;
        if (useGpu) {
            QVector<QLineF> segments;
            segments.reserve(int(decimate ? trace.envelope.size() : trace.lo.size()));
            QPointF previous; bool down=false;
            auto add = [&](qint64 frame,float value) {
                ++m_rasterPointPreparationCount;
                if (!std::isfinite(value)) { down=false; return; }
                const QPointF point(denseOrigin+double(frame)*xScale,mapY(value));
                if (down) segments.append(QLineF(previous,point));
                previous=point; down=true;
            };
            if (decimate) for (const auto &point : trace.envelope) add(firstFrameNumber-extra+point.offset,point.value);
            else for (size_t i=0;i<trace.lo.size();++i) add(firstFrameNumber-extra+qint64(i),trace.lo[i]);
            if (!handoffGpu) {
                gpuStrokes.append({trace.color,std::move(segments)});
                continue;
            }
            // 缓存还需要图块边缘的抗锯齿像素；这里不按绘图区裁掉边缘，显示时仍由 plot 裁切。
            QElapsedTimer gpuClock; gpuClock.start();
            seed=m_gpuRenderer->render(size()*dpr,dpr,QRectF(rect()),{{trace.color,std::move(segments)}});
            gpuRenderMs+=gpuClock.nsecsElapsed()/1e6;
            recordGpuTimings();
        }
        auto &blocks = m_rasterCache[size_t(trace.channel)];
        if (rasterEnabled && cacheAllowance-- > 0) {
            const double origin = std::round(denseOrigin * dpr);
            const qint64 firstBlock = qint64(std::floor((plot.left() * dpr - origin) / blockWidth));
            const qint64 lastBlock = qint64(std::floor((plot.right() * dpr - origin) / blockWidth));
            std::vector<RasterBlock> next(size_t(lastBlock - firstBlock + 1));
            std::vector<bool> reused(next.size(), false);
            const auto &samples = m_store->channel(trace.channel).samples;
            const qint64 oldest = firstFrameNumber - first;
            for (size_t i = 0; i < next.size(); ++i) {
                auto &block = next[i];
                block.column = firstBlock + qint64(i);
                block.framesPerColumn = framesPerColumn;
                block.low = m_yMin; block.high = m_yMax;
                block.physicalHeight = plot.height() * dpr;
                // 包含相邻分组及线宽边缘。首尾未封闭图块继续走逐线比较，保留窗口裁切语义。
                const qint64 from = qint64(std::floor((block.column * blockWidth - padding - 3) * framesPerColumn));
                const qint64 until = qint64(std::ceil(((block.column + 1) * blockWidth + padding + 3) * framesPerColumn)) + 1;
                block.sealed = decimate && from >= firstFrameNumber - extra && until <= firstFrameNumber + count;
                if (block.sealed) block.revision = samples.rangeRevision(from - oldest, until - from);
                const qint64 oldIndex = blocks.empty() ? -1 : block.column - blocks.front().column;
                if (block.sealed && oldIndex >= 0 && oldIndex < qint64(blocks.size())) {
                    auto &old = blocks[size_t(oldIndex)];
                    if (old.sealed && old.revision == block.revision && old.framesPerColumn == framesPerColumn
                        && old.low == m_yMin && old.high == m_yMax && old.physicalHeight == block.physicalHeight
                        && old.color == trace.color && old.image.devicePixelRatio() == dpr) {
                        block = std::move(old);
                        reused[i] = true;
                    }
                }
            }
            QPointF previous;
            bool penDown = false;
            auto addRasterPoint = [&](qint64 frame, float value) {
                ++m_rasterPointPreparationCount;
                if (!std::isfinite(value)) { penDown = false; return; }
                const QPointF current(double(frame) / framesPerColumn,
                    (m_yMax - double(value)) * plot.height() * dpr / (m_yMax - m_yMin));
                if (penDown) {
                    const qint64 left = qMax(firstBlock, qint64(std::floor((previous.x() - padding) / blockWidth)));
                    const qint64 right = qMin(lastBlock, qint64(std::floor((current.x() + padding) / blockWidth)));
                    for (qint64 column = left; column <= right; ++column) {
                        const size_t index = size_t(column - firstBlock);
                        if (reused[index]) continue;
                        const QPointF offset(double(column * blockWidth - padding), -padding);
                        next[index].lines.append(QLineF(previous - offset, current - offset));
                    }
                }
                previous = current; penDown = true;
            };
            if (decimate) {
                // 只遍历需要生成线段的连续图块，封闭历史连坐标转换也跳过。
                // 两端各取一个相邻点，确保跨图块的连线与完整绘制一致。
                const qint64 baseFrame = firstFrameNumber - extra;
                for (size_t i = 0; i < next.size();) {
                    if (reused[i]) { ++i; continue; }
                    const size_t beginBlock = i;
                    while (i + 1 < next.size() && !reused[i + 1]) ++i;
                    const double from = (next[beginBlock].column * blockWidth - padding - 3) * framesPerColumn - baseFrame;
                    const double until = ((next[i].column + 1) * blockWidth + padding + 3) * framesPerColumn - baseFrame;
                    auto begin = std::lower_bound(trace.envelope.begin(), trace.envelope.end(), from,
                        [](const Binning::EnvelopePoint &point, double frame) { return point.offset < frame; });
                    auto end = std::upper_bound(begin, trace.envelope.end(), until,
                        [](double frame, const Binning::EnvelopePoint &point) { return frame < point.offset; });
                    if (begin != trace.envelope.begin()) --begin;
                    if (end != trace.envelope.end()) ++end;
                    penDown = false;
                    for (auto point = begin; point != end; ++point) addRasterPoint(baseFrame + point->offset, point->value);
                    ++i;
                }
            } else {
                for (size_t i = 0; i < trace.lo.size(); ++i)
                    addRasterPoint(firstFrameNumber - extra + qint64(i), trace.lo[i]);
            }
            for (auto &block : next) {
                if (reused[size_t(block.column - firstBlock)]) {
                    const double left = (origin + double(block.column * blockWidth)) / dpr;
                    painter.drawImage(QPointF(left, plot.top() + (block.top - padding) / dpr), block.image);
                    continue;
                }
                const qint64 oldIndex = blocks.empty() ? -1 : block.column - blocks.front().column;
                const RasterBlock *old = oldIndex >= 0 && oldIndex < qint64(blocks.size())
                    ? &blocks[size_t(oldIndex)] : nullptr;
                double top = rasterHeight - 1, bottom = 0;
                for (const auto &line : block.lines) {
                    top = std::min(top, std::min(line.y1(), line.y2()) - padding);
                    bottom = std::max(bottom, std::max(line.y1(), line.y2()) + padding);
                }
                block.top = int(qBound(0.0, std::floor(top), double(rasterHeight - 1)));
                const int end = int(qBound(double(block.top + 1), std::ceil(bottom), double(rasterHeight)));
                const QSize size(blockWidth, end - block.top);
                if (!seed.isNull()) {
                    const int x=int(std::round(origin+double(block.column*blockWidth)));
                    const int y=int(std::round(plot.top()*dpr))+block.top-padding;
                    block.image=seed.copy(x,y,blockWidth,size.height());
                    block.image.setDevicePixelRatio(dpr);
                    ++m_rasterPreparationCount;
                } else if (old && old->image.size() == size && old->image.devicePixelRatio() == dpr
                    && old->top == block.top && old->color == trace.color && old->lines == block.lines) {
                    block.image = old->image; // QImage 隐式共享，不复制像素。
                } else {
                    // 滚动通常只改变边缘块的一两列；保留完全相同的线段覆盖的像素。
                    // 仍用原来的全部线段修补脏列，删除/新增线段都计入范围，NaN 断线也不会留下残影。
                    QRect dirty(0, 0, blockWidth, size.height());
                    const bool repair = old && old->image.width() == blockWidth && old->image.devicePixelRatio() == dpr
                        && old->color == trace.color && old->framesPerColumn == framesPerColumn
                        && old->low == m_yMin && old->high == m_yMax && old->physicalHeight == plot.height() * dpr;
                    auto copyOldPixels = [&] {
                        if (old->top == block.top && old->image.size() == size) return old->image.copy();
                        // 极值改变了裁切高度时对齐旧像素，不为多/少一行像素重描整块密集曲线。
                        QImage aligned(size, QImage::Format_ARGB32_Premultiplied);
                        aligned.fill(Qt::transparent);
                        QImage previousImage = old->image;
                        previousImage.setDevicePixelRatio(1);
                        QPainter copy(&aligned);
                        copy.setCompositionMode(QPainter::CompositionMode_Source);
                        copy.drawImage(QPoint(0, old->top - block.top), previousImage);
                        copy.end();
                        return aligned;
                    };
                    if (repair) {
                        int begin = 0;
                        const int common = int(qMin(old->lines.size(), block.lines.size()));
                        while (begin < common && old->lines[begin] == block.lines[begin]) ++begin;
                        qsizetype oldEnd = old->lines.size(), newEnd = block.lines.size();
                        while (oldEnd > begin && newEnd > begin && old->lines[oldEnd - 1] == block.lines[newEnd - 1]) {
                            --oldEnd; --newEnd;
                        }
                        double left = blockWidth, right = 0;
                        auto include = [&](const QVector<QLineF> &lines, qsizetype end) {
                            for (qsizetype i = begin; i < end; ++i) {
                                left = std::min(left, std::min(lines[i].x1(), lines[i].x2()) - 2 * padding);
                                right = std::max(right, std::max(lines[i].x1(), lines[i].x2()));
                            }
                        };
                        include(old->lines, oldEnd); include(block.lines, newEnd);
                        const int x = qBound(0, int(std::floor(left)), blockWidth);
                        const int endX = qBound(x, int(std::ceil(right)) + 1, blockWidth);
                        dirty = QRect(x, 0, endX - x, size.height());
                    }
                    if (repair && dirty.isEmpty()) {
                        block.image = copyOldPixels();
                        block.image.setDevicePixelRatio(dpr);
                    } else {
                        // 留出和整块绘制相同的抗锯齿边缘，再裁去边缘；直接在脏列边界
                        // 裁剪描线会改变边界列的覆盖率，导致与原画面产生细小差异。
                        const QRect part = repair ? dirty : QRect(0, 0, blockWidth, size.height());
                        QImage patch(QSize(part.width() + 2 * padding, size.height()), QImage::Format_ARGB32_Premultiplied);
                        patch.fill(Qt::transparent);
                        {
                            QPainter raster(&patch);
                            raster.translate(-part.left(), -block.top);
                            raster.setRenderHint(QPainter::Antialiasing);
                            QPen pen(trace.color, dpr); pen.setCapStyle(Qt::FlatCap);
                            raster.setPen(pen);
                            raster.drawLines(block.lines);
                        }
                        patch = patch.copy(padding, 0, part.width(), size.height());
                        if (repair) {
                            block.image = copyOldPixels();
                            block.image.setDevicePixelRatio(1);
                            QPainter composite(&block.image);
                            composite.setCompositionMode(QPainter::CompositionMode_Source);
                            composite.drawImage(part.topLeft(), patch);
                        } else {
                            block.image = std::move(patch);
                        }
                        block.image.setDevicePixelRatio(dpr);
                    }
                    ++m_rasterPreparationCount;
                }
                block.color = trace.color;
                const double left = (origin + double(block.column * blockWidth)) / dpr;
                painter.drawImage(QPointF(left, plot.top() + (block.top - padding) / dpr), block.image);
            }
            blocks = std::move(next);
            continue;
        }
        blocks.clear();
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
        // 按线段批量绘制，避免整条宽路径描边产生大量相交轮廓。
        // 一个逻辑像素在 Retina 上覆盖两个物理像素，陡斜线不会细碎。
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
    if (useGpu && !handoffGpu) {
        QElapsedTimer gpuClock; gpuClock.start();
        const QImage image = m_gpuRenderer->render(size()*dpr,dpr,plot,gpuStrokes);
        gpuRenderMs+=gpuClock.nsecsElapsed()/1e6;
        recordGpuTimings();
        if (!image.isNull()) painter.drawImage(QPointF(0,0),image);
        else {
            m_gpuActive = false;
            for (const auto &stroke : gpuStrokes) {
                QPen pen(stroke.color,1); pen.setCapStyle(Qt::FlatCap); painter.setPen(pen);
                painter.drawLines(stroke.lines);
            }
        }
    }
    if (handoffGpu) {
        m_gpuActive=false;
        m_gpuSettleTimer->stop();
        // 页面可见时保留已预热的缓冲。突变可能相隔很久，空闲定时释放会让
        // 下一次阶跃再次承担大画布分配 / 驱动准备的长帧；隐藏时统一释放。
    }
    painter.restore();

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

    if (m_infoVisible) {
        const QString info = tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(count).arg(traces.size());
        const double width = metrics.horizontalAdvance(info) + 12;
        const auto &trigger = m_window->trigger();
        const bool hasTrigger = trigger.enabled && trigger.channel >= 0 && trigger.channel < m_store->count()
                                && isChannelShown(trigger.channel);
        const double right = hasTrigger ? triggerHandleRight() - 18.0 - 6.0 : plot.right() - 6.0;
        QRectF box(right - width, tagTop, width, tagHeight);
        if (box.left() < x)  // 图太窄，跟左边的提示撞上了：挪到下一行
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

// 测量游标：两条竖线 + 底下的 A / B 小标签，右上角一张表列出两处的帧号、各通道的值和差(B - A)
void WaveformView::drawCursors(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels)
{
    const QRectF plot = plotRect();
    const QFontMetricsF metrics(painter.font());
    const qint64 frames[2] = {m_window->cursorFrame(TimeWindow::CursorA), m_window->cursorFrame(TimeWindow::CursorB)};
    const qint64 lastFrame = range.firstFrameNumber + range.count - 1;
    const QString names[2] = {QStringLiteral("A"), QStringLiteral("B")};

    // 竖线：在画面里才画。最后点过的那条颜色实一点，另一条淡一点，← / → 挪的是实的那条。
    // 都画实线：鼠标十字线是虚线，两种线一眼分得开
    for (int i = 0; i < 2; ++i) {
        if (frames[i] < range.firstFrameNumber || frames[i] > lastFrame)
            continue;
        const double x = xOfFrame(range, frames[i]);
        QColor color = measureCursor();
        if (i != m_activeCursor)
            color.setAlphaF(color.alphaF() * 0.5f);
        painter.setPen(QPen(color, 0));
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));

        const QRectF tag(x - 9, plot.bottom() - metrics.height() - 6, 18, metrics.height() + 2);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(tag, 3, 3);
        painter.setPen(background(this));  // 实心标签上的字用背景色，正好反过来
        painter.drawText(tag, Qt::AlignCenter, names[i]);
    }

    const double delta = double(frames[1] - frames[0]);
    const QString title = m_window->hasFrameInterval()
                              ? tr("游标 A/B · Δt %1").arg(FrameTime::format(m_window->secondsOfFrame(delta), m_window->secondsOfFrame(1)))
                              : tr("游标 A/B · Δ %1 帧").arg(QString::number(delta, 'g', 7));
    if (m_cursorPanel.collapsed) {
        drawPanel(painter, m_cursorPanel, title, QSizeF());
        return;
    }

    // 表格：第一行是表头，第二行帧号，下面每个通道一行。游标在画面外时表头加个箭头，告诉用户它在哪边
    auto header = [&](int i) {
        if (frames[i] < range.firstFrameNumber)
            return QStringLiteral("◀ ") + names[i];
        if (frames[i] > lastFrame)
            return names[i] + QStringLiteral(" ▶");
        return names[i];
    };
    struct Row
    {
        QColor color;  // 通道颜色；无效(帧号、表头那行)就不画色块
        QString cells[4];
    };
    std::vector<Row> rows;
    rows.push_back({QColor(), {tr("游标"), header(0), header(1), QStringLiteral("B − A")}});
    rows.push_back({QColor(), {tr("帧"), QString::number(frames[0]), QString::number(frames[1]),
                               formatDelta(double(frames[0]), double(frames[1]))}});
    if (m_window->hasFrameInterval()) {
        // 设了 Δt：再加时间一行；B − A 那一格是两处相隔多久，再加一行换算成频率(量一个周期就知道多少 Hz)
        const double dt = m_window->secondsOfFrame(1.0);
        const double ta = m_window->secondsOfFrame(double(frames[0]));
        const double tb = m_window->secondsOfFrame(double(frames[1]));
        rows.push_back({QColor(), {tr("时间"), FrameTime::format(ta, dt), FrameTime::format(tb, dt),
                                   FrameTime::format(tb - ta, dt)}});
        if (frames[0] != frames[1]) {
            const double hz = 1.0 / std::abs(tb - ta);
            rows.push_back({QColor(), {tr("1 / Δ"), QString(), QString(),
                                       QStringLiteral("%1 Hz").arg(QString::number(hz, 'g', 5))}});
        }
    }
    for (int i = 0; i < channels.size() && i < kMaxListedChannels; ++i) {
        const int c = channels[i];
        const double a = double(m_store->valueAt(c, frames[0]));
        const double b = double(m_store->valueAt(c, frames[1]));
        rows.push_back({m_store->channel(c).color,
                        {m_store->channel(c).name, formatValue(a), formatValue(b), formatDelta(a, b)}});
    }
    if (channels.size() > kMaxListedChannels)
        rows.push_back({QColor(), {tr("…共 %1 个").arg(channels.size()), QString(), QString(), QString()}});

    const double swatch = metrics.height() * 0.6;  // 通道颜色小方块
    const double valueWidth = metrics.horizontalAdvance(QStringLiteral("-999999.999 ms"));
    double widths[4] = {0, valueWidth, valueWidth, valueWidth};
    for (const Row &row : rows) {
        for (int col = 0; col < 4; ++col) {
            double w = metrics.horizontalAdvance(row.cells[col]);
            if (col == 0 && row.color.isValid())
                w += swatch + 4;
            widths[col] = std::max(widths[col], w);
        }
    }
    widths[0] = std::max(widths[0], metrics.horizontalAdvance(rows.front().cells[0]) + 20);
    constexpr double kPad = 6.0;
    constexpr double kGap = 14.0;
    const double lineHeight = metrics.height() + 2;
    const double tableWidth = widths[0] + widths[1] + widths[2] + widths[3] + 3 * kGap + 2 * kPad;
    const QRectF box = drawPanel(painter, m_cursorPanel, title,
                                 QSizeF(tableWidth, lineHeight * double(rows.size()) + 2 * kPad - 2));
    painter.save();
    painter.setClipRect(box, Qt::IntersectClip);

    double y = box.top() + kPad;
    for (size_t r = 0; r < rows.size(); ++r) {
        const Row &row = rows[r];
        double x = box.left() + kPad;
        for (int col = 0; col < 4; ++col) {
            QRectF cell(x, y, widths[col], lineHeight);
            if (col == 0 && row.color.isValid()) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(row.color);
                painter.drawRoundedRect(QRectF(x, y + (lineHeight - swatch) / 2, swatch, swatch), 2, 2);
                cell.setLeft(x + swatch + 4);
            }
            if (r == 0 && col == 0) cell.setLeft(x + 20);
            // 表头和差那一列用主要文字色，其他用次要文字色，一眼看到要的数
            painter.setPen(r == 0 || col == 3 ? legendText() : axisText());
            painter.drawText(cell, (col == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, row.cells[col]);
            x += widths[col] + kGap;
        }
        y += lineHeight;
    }
    painter.restore();
}

void WaveformView::setReference(Reference reference)
{
    m_reference = std::move(reference);
    requestVisualFrame();
}

void WaveformView::clearReference()
{
    m_reference = Reference();
    requestVisualFrame();
}

void WaveformView::alignReferenceToView()
{
    m_reference.anchor = displayedRange().firstFrameNumber;
    requestVisualFrame();
}

std::vector<WaveformView::ReferenceTrace> WaveformView::referenceTraces(const TimeWindow::Range &range,
                                                                         const QList<int> &channels) const
{
    std::vector<ReferenceTrace> result;
    if (m_reference.isEmpty() || range.count < 2)
        return result;
    const QRectF plot = plotRect();

    // 参考的哪几个通道要画：跟这个图上的通道同名的用那个通道的颜色；一个都对不上就全画，用灰色
    QList<QPair<int, QColor>> picked;
    for (int r = 0; r < m_reference.names.size(); ++r) {
        for (int channel : channels) {
            const ChannelStore::Channel &c = m_store->channel(channel);
            if (c.name == m_reference.names.at(r) || c.deviceName == m_reference.names.at(r)) {
                picked.append({r, c.color});
                break;
            }
        }
    }
    if (picked.isEmpty()) {
        for (int r = 0; r < m_reference.names.size(); ++r)
            picked.append({r, axisText()});
    }

    // 现在的第 frame 帧对应参考的第几帧(带小数)：两边都有 Δt 而且不一样时按时间换算
    const double windowDt = m_window->frameIntervalUs();
    const double scale = windowDt > 0.0 && m_reference.intervalUs > 0.0 ? windowDt / m_reference.intervalUs : 1.0;
    auto referenceIndex = [&](double frame) { return (frame - double(m_reference.anchor)) * scale; };
    const double firstFrame = double(range.firstFrameNumber) - range.fraction;
    const double framesPerPixel = double(range.count - 1) / plot.width();
    const double referencePerPixel = framesPerPixel * scale / devicePixelRatioF();
    const double dpr = devicePixelRatioF();
    const double denseOrigin = std::round((plot.left() - firstFrame / framesPerPixel) * dpr) / dpr;
    const qsizetype total = m_reference.frames();

    for (const auto &[index, color] : picked) {
        const std::vector<float> &samples = m_reference.data[size_t(index)];
        ReferenceTrace trace;
        trace.color = color;
        if (referencePerPixel <= 2.0) {
            // 点不多：每个点一个，连成线
            const qsizetype from = qMax<qsizetype>(0, qsizetype(std::floor(referenceIndex(firstFrame))) - 1);
            const qsizetype to = qMin<qsizetype>(total - 1, qsizetype(std::ceil(referenceIndex(firstFrame + double(range.count)))) + 1);
            for (qsizetype k = from; k <= to; ++k) {
                const double frame = double(k) / scale + double(m_reference.anchor);
                trace.points.append(QPointF(plot.left() + (frame - firstFrame) / framesPerPixel, double(samples[size_t(k)])));
            }
        } else {
            const qsizetype from = qMax<qsizetype>(0, qsizetype(std::floor(referenceIndex(firstFrame))) - 1);
            const qsizetype to = qMin<qsizetype>(total - 1, qsizetype(std::ceil(referenceIndex(firstFrame + double(range.count)))) + 1);
            const auto envelope = Binning::orderedEnvelope(samples, from, to - from + 1, from, referencePerPixel);
            for (const auto &point : envelope) {
                const double frame = double(from + point.offset) / scale + double(m_reference.anchor);
                trace.points.append(QPointF(denseOrigin + frame / framesPerPixel, double(point.value)));
            }
        }
        result.push_back(std::move(trace));
    }
    return result;
}

double WaveformView::triggerHandleRight() const
{
    double right = plotRect().right() - 4.0;
    if (m_closeControl) {
        const QPoint corner = mapFromGlobal(m_closeControl->mapToGlobal(QPoint()));
        const QRect reserved(corner, m_closeControl->size());
        if (reserved.intersects(rect()))
            right = qMin(right, double(reserved.left()) - 4.0);
    }
    return qMax(plotRect().left() + 18.0, right);
}

// 触发：顶上的小三角标出触发点；触发通道画在这个图上时，再画一条触发电平虚线，右边的「T」可以上下拖
void WaveformView::drawTrigger(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels)
{
    m_triggerHandle = QRectF();
    const TimeWindow::Trigger &trigger = m_window->trigger();
    if (!trigger.enabled)
        return;
    const QRectF plot = plotRect();
    const bool known = trigger.channel >= 0 && trigger.channel < m_store->count();
    const QColor color = known ? m_store->channel(trigger.channel).color : measureCursor();

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const double marker = m_window->triggerMarkerFrame();
    if (std::isfinite(marker)) {
        const double x = plot.left() + (marker - double(range.firstFrameNumber) + range.fraction) * plot.width()
                                           / double(qMax<qsizetype>(1, range.count - 1));
        if (x >= plot.left() - 0.5 && x <= plot.right() + 0.5) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawPolygon(QPolygonF({{x - 5.0, plot.top()}, {x + 5.0, plot.top()}, {x, plot.top() + 7.0}}));
        }
    }
    if (channels.contains(trigger.channel)) {
        const double y = yOfValue(trigger.level);
        const bool inside = y >= plot.top() && y <= plot.bottom();
        if (inside) {
            QColor line = color;
            line.setAlphaF(line.alphaF() * 0.75f);
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setPen(QPen(line, 0, Qt::DashLine));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setRenderHint(QPainter::Antialiasing);
        }
        // 电平在画面外(纵轴手动时)：「T」贴在上边 / 下边，换成箭头，照样能抓住拖回来
        const double center = qBound(plot.top() + kTriggerInset, y, plot.bottom() - kTriggerInset);
        m_triggerHandle = QRectF(triggerHandleRight() - 18.0, center - 8.0, 18.0, 16.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(m_triggerHandle, 3, 3);
        painter.setPen(background(this));  // 实心标签上的字用背景色，跟测量游标的 A / B 一样
        painter.drawText(m_triggerHandle, Qt::AlignCenter,
                         inside ? QStringLiteral("T") : (y < plot.top() ? QStringLiteral("▲") : QStringLiteral("▼")));
    }
    painter.restore();
}

WaveformView::MeasureKey WaveformView::measureKey(const TimeWindow::Range &range, const QList<int> &channels) const
{
    MeasureKey key;
    key.from = range.firstFrameNumber;
    key.to = range.firstFrameNumber + range.count - 1 - (range.fraction > 0.0 ? 1 : 0);
    if (m_window->cursorsShown()) {
        const auto a = m_window->cursorFrame(TimeWindow::CursorA);
        const auto b = m_window->cursorFrame(TimeWindow::CursorB);
        if (a != b) {
            key.from = std::max(key.from, std::min(a, b));
            key.to = std::min(key.to, std::max(a, b));
        }
    }
    key.from = std::max(key.from, m_store->totalFrames() - m_store->bufferedFrames());
    key.to = std::min(key.to, m_store->totalFrames() - 1);
    key.low = m_yMin; key.high = m_yMax;
    key.channels = channels.mid(0, kMaxListedChannels);
    const qint64 oldest = m_store->totalFrames() - m_store->bufferedFrames();
    for (int channel : key.channels)
        key.revisions.append(m_store->channel(channel).samples.rangeRevision(qsizetype(key.from - oldest),
                                                                          qsizetype(key.to - key.from + 1)));
    key.fields = m_measureFields;
    return key;
}

void WaveformView::applyMeasurements(Measurement result)
{
    QList<int> channels;
    for (int c = 0; c < m_store->count(); ++c)
        if (isChannelShown(c)) channels.append(c);
    const auto current = measureKey(displayedRange(), channels);
    if (!m_measureShown || m_measurePanel.collapsed || current.channels != result.key.channels
        || current.fields != result.key.fields || (m_window->isPaused() && !(current == result.key))) {
        requestVisualFrame();
        return;
    }
    m_measureApplied = result.key;
    m_measureRows = std::move(result.rows);
    m_measurePending = false;
    requestVisualFrame();
    emit measurementsReady();
}

// 自动测量：只统计横轴时间段和纵轴范围内的采样；开游标时再与 A、B 区间取交集
void WaveformView::drawMeasurements(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels)
{
    const QString title = tr("自动测量 · %1 项").arg(m_measureFields.size());
    if (m_measurePanel.collapsed) {
        if (m_measureRequested) {
            m_measureAnalysis->invalidate();
            m_measureRequested.reset();
        }
        m_measurePending = false;
        drawPanel(painter, m_measurePanel, title, QSizeF());
        return;
    }
    const auto key = measureKey(range, channels);
    const bool betweenCursors = m_window->cursorsShown()
        && m_window->cursorFrame(TimeWindow::CursorA) != m_window->cursorFrame(TimeWindow::CursorB);
    const bool upToDate = m_measureApplied && key == *m_measureApplied;
    // 已提交的同一窗口不重复拷贝；大窗口的统计在后台完成，绘图只读取上次完整结果。
    m_measurePending = !upToDate && (!m_measureRequested || !(key == *m_measureRequested));
    if (!m_measureClock.isValid()) m_measureClock.start();
    if (m_measurePending && (!m_measureRequested || key.channels != m_measureRequested->channels
        || m_measureClock.elapsed() >= 200)) {
        if (!m_measureRequested || m_window->isPaused() || key.channels != m_measureRequested->channels)
            m_measureAnalysis->invalidate();
        m_measureRequested = key;
        const qint64 oldest = m_store->totalFrames() - m_store->bufferedFrames();
        std::vector<std::vector<float>> inputs;
        inputs.reserve(size_t(key.channels.size()));
        for (int channel : key.channels) {
            inputs.emplace_back();
            auto &samples = inputs.back();
            if (key.to >= key.from) {
                samples.reserve(size_t(key.to - key.from + 1));
                m_store->channel(channel).samples.forEach(qsizetype(key.from - oldest), qsizetype(key.to - key.from + 1),
                                                        [&](float value) { samples.push_back(value); });
            }
        }
        auto calculate = [key, inputs = std::move(inputs)]() mutable {
            Measurement result;
            result.key = key;
            const bool extended = key.fields.contains(QStringLiteral("integral"))
                || key.fields.contains(QStringLiteral("absoluteIntegral")) || key.fields.contains(QStringLiteral("stddev"));
            for (size_t i = 0; i < inputs.size(); ++i) {
                auto &samples = inputs[i];
                // 留下 NaN 占位，不压缩时间，积分与周期仍按原始帧号计算。
                for (float &value : samples)
                    if (!std::isfinite(value) || value < key.low || value > key.high) value = kNaN;
                result.rows.push_back({key.channels[qsizetype(i)], Measure::compute(samples, extended)});
            }
            return result;
        };
        m_measureClock.restart();
        m_measurePending = false;
        if (std::max<qint64>(0, key.to - key.from + 1) * key.channels.size() <= 4096)
            applyMeasurements(calculate()); // 小窗口即时完成，保留原有的即时反馈。
        else m_measureAnalysis->submit(std::move(calculate));
    }

    // 测量值 5 位有效数字就够了：7 位的话末尾几位一直在跳，表也太宽
    // scale：这个通道数值的大小。比它小一百万倍的就是浮点误差(正弦的平均值算出来 3.8e-15)，写成 0
    auto number = [](double value, double scale = 0.0) {
        if (!std::isfinite(value))
            return QStringLiteral("—");
        if (std::abs(value) < scale * 1e-6)
            value = 0.0;
        return QString::number(value, 'g', 5);
    };
    const bool timed = m_window->hasFrameInterval();
    constexpr int kColumns = 12;
    struct Row
    {
        QColor color;
        QString cells[kColumns];
    };
    std::vector<Row> rows;
    rows.push_back({QColor(), {betweenCursors ? tr("测量 A ~ B") : tr("测量"), tr("峰峰值"), tr("最大"), tr("最小"),
                               tr("平均"), tr("有效值"), timed ? tr("频率") : tr("周期"), tr("占空比"),
                               tr("积分"), tr("绝对积分"), tr("标准差"), tr("绝对峰值")}});
    double integralUnitWidth = 0.0;
    const QFontMetricsF measureMetrics(painter.font());
    for (const MeasureRow &measured : m_measureRows) {
        if (measured.channel >= m_store->count())
            continue;
        const Measure::Result &r = measured.result;
        Row row;
        row.color = m_store->channel(measured.channel).color;
        row.cells[0] = m_store->channel(measured.channel).name;
        const QString none = QStringLiteral("—");
        QString unit = m_store->channel(measured.channel).unit;
        if (!unit.isEmpty()) unit += QChar(0x00b7);
        unit += timed ? QStringLiteral("s") : tr("帧");
        integralUnitWidth = std::max(integralUnitWidth, measureMetrics.horizontalAdvance(QLatin1Char(' ') + unit));
        if (r.count == 0) {
            for (int col = 1; col < kColumns; ++col)
                row.cells[col] = none;
        } else {
            const double scale = std::max(std::abs(r.max), std::abs(r.min));
            row.cells[1] = number(r.peakToPeak(), scale);
            row.cells[2] = number(r.max);
            row.cells[3] = number(r.min);
            row.cells[4] = number(r.mean, scale);
            row.cells[5] = number(r.rms);
            if (!r.hasPeriod()) {
                row.cells[6] = none;
            } else if (timed) {
                const double hz = 1.0 / m_window->secondsOfFrame(r.periodFrames);
                row.cells[6] = hz >= 1000.0 ? tr("%1 kHz").arg(number(hz / 1000.0)) : tr("%1 Hz").arg(number(hz));
            } else {
                row.cells[6] = tr("%1 帧").arg(number(r.periodFrames));
            }
            row.cells[7] = std::isfinite(r.duty) ? QStringLiteral("%1 %").arg(r.duty * 100.0, 0, 'f', 1) : none;
            const double step = timed ? m_window->secondsOfFrame(1.0) : 1.0;
            const double areaScale = scale * r.integratedIntervals * step;
            row.cells[8] = r.integratedIntervals > 0
                               ? number(r.integralFrames * step, areaScale) + QLatin1Char(' ') + unit : none;
            row.cells[9] = r.integratedIntervals > 0
                               ? number(r.absoluteIntegralFrames * step) + QLatin1Char(' ') + unit : none;
            row.cells[10] = number(r.standardDeviation);
            row.cells[11] = number(r.absolutePeak());
        }
        rows.push_back(row);
    }
    if (channels.size() > kMaxListedChannels) {
        Row more;
        more.cells[0] = tr("…共 %1 个").arg(channels.size());
        rows.push_back(more);
    }

    const QFontMetricsF metrics(painter.font());
    const double swatch = metrics.height() * 0.6;
    double widths[kColumns] = {};
    // 5 位有效数字最宽可能用到符号、尾数和三位指数，预留完整宽度。
    // 不再拿当前数值撑开列宽，数值跨量级时表格和列的位置都保持不变。
    const double numberWidth = metrics.horizontalAdvance(QStringLiteral("-1.2345e-308"));
    for (int col = 0; col < kColumns; ++col)
        widths[col] = metrics.horizontalAdvance(rows.front().cells[col]);
    for (int col = 1; col < kColumns; ++col)
        widths[col] = std::max(widths[col], numberWidth);
    widths[6] = std::max(widths[6], numberWidth + std::max(metrics.horizontalAdvance(tr(" kHz")),
                                                        metrics.horizontalAdvance(tr(" 帧"))));
    widths[7] = std::max(metrics.horizontalAdvance(rows.front().cells[7]), metrics.horizontalAdvance(QStringLiteral("100.0 %")));
    for (int col : {8, 9}) widths[col] = std::max(widths[col], numberWidth + integralUnitWidth);
    for (const Row &row : rows) {
        double w = metrics.horizontalAdvance(row.cells[0]);
        if (row.color.isValid()) w += swatch + 4;
        widths[0] = std::max(widths[0], w);
    }
    widths[0] = std::max(widths[0], metrics.horizontalAdvance(rows.front().cells[0]) + 20);
    constexpr double kPad = 6.0;
    constexpr double kGap = 14.0;
    QList<int> selected{0}; // 通道名称常驻，其余列按用户选择显示。
    const auto keys = measurementFieldKeys();
    for (int i = 0; i < keys.size(); ++i)
        if (m_measureFields.contains(keys[i])) selected.append(i + 1);
    if (selected.size() < 2) return;
    // 选中的项目都保留；窄控件按组换行，避免新增积分后被静默隐藏。
    auto tableWidth = [&](const QList<int> &columns) {
        double width = 2 * kPad + (columns.size() - 1) * kGap;
        for (int col : columns) width += widths[col];
        return width;
    };
    QList<QList<int>> groups;
    QList<int> group{0};
    for (int i = 1; i < selected.size(); ++i) {
        auto next = group;
        next.append(selected[i]);
        if (group.size() > 1 && tableWidth(next) > panelBounds().width()) {
            groups.append(group);
            group = QList<int>{0};
        }
        group.append(selected[i]);
    }
    groups.append(group);
    const double lineHeight = metrics.height() + 2;
    const double blockHeight = lineHeight * double(rows.size()) + 2 * kPad - 2;
    double width = 0.0;
    for (const auto &columns : groups) width = std::max(width, tableWidth(columns));
    const double height = groups.size() * blockHeight + (groups.size() - 1) * 6.0;
    const QRectF box = drawPanel(painter, m_measurePanel, title, QSizeF(width, height));
    painter.save();
    painter.setClipRect(box, Qt::IntersectClip);
    double blockTop = box.top();
    for (const auto &columns : groups) {
        double y = blockTop + kPad;
        for (size_t r = 0; r < rows.size(); ++r) {
            const Row &row = rows[r];
            double x = box.left() + kPad;
            for (int col : columns) {
                QRectF cell(x, y, widths[col], lineHeight);
                if (col == 0 && row.color.isValid()) {
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(row.color);
                    painter.drawRoundedRect(QRectF(x, y + (lineHeight - swatch) / 2, swatch, swatch), 2, 2);
                    cell.setLeft(x + swatch + 4);
                }
                if (r == 0 && col == 0) cell.setLeft(x + 20);
                painter.setPen(r == 0 || col == 0 ? axisText() : legendText());
                painter.drawText(cell, (col == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, row.cells[col]);
                x += widths[col] + kGap;
            }
            y += lineHeight;
        }
        blockTop += blockHeight + 6;
    }
    painter.restore();
}

// 鼠标悬停：十字虚线 + 鼠标处的纵轴值(左边) + 离鼠标最近那一帧各通道的值(鼠标旁边)。
// 值是从缓冲区里按帧号直接取的原始数据：20 万点挤在一千个像素里时，画出来的是每列的最大最小值，
// 读数照样是那一帧准确的值
void WaveformView::drawHover(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels)
{
    const QRectF plot = plotRect();
    const QFontMetricsF metrics(painter.font());
    const qint64 frame = frameAtX(range, m_hoverPos.x());
    const double x = xOfFrame(range, frame);  // 竖线吸到这一帧上，不是鼠标的位置
    const double mouseY = m_hoverPos.y();

    painter.setPen(QPen(crosshair(), 0, Qt::DashLine));
    painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    painter.drawLine(QPointF(plot.left(), mouseY), QPointF(plot.right(), mouseY));

    // 鼠标那一高度的纵轴值，贴着左边画，盖住那里的刻度数字
    const QString yText = formatValue(valueAtY(mouseY));
    const double labelHeight = metrics.height() + 2;
    QRectF yBox(plot.left() + 4, mouseY - labelHeight / 2, metrics.horizontalAdvance(yText) + 10, labelHeight);
    painter.setPen(QPen(crosshair(), 0));
    painter.setBrush(overlayBackground());
    painter.drawRoundedRect(yBox, 3, 3);
    painter.setPen(legendText());
    painter.drawText(yBox, Qt::AlignCenter, yText);

    // 每条曲线在这一帧的位置画个小圆点
    painter.setRenderHint(QPainter::Antialiasing);
    for (int c : channels) {
        const double v = double(m_store->valueAt(c, frame));
        if (!std::isfinite(v))
            continue;
        painter.setPen(QPen(background(this), 1.5));
        painter.setBrush(m_store->channel(c).color);
        painter.drawEllipse(QPointF(x, yOfValue(v)), 3.5, 3.5);
    }
    painter.setRenderHint(QPainter::Antialiasing, false);

    // 读数框：第一行帧号，下面每个通道"色块 名字 值"
    // 设了 Δt 先写时间："12.35 ms · 第 1235 帧"
    QStringList names{m_window->hasFrameInterval()
                          ? tr("%1 · 第 %2 帧").arg(FrameTime::format(m_window->secondsOfFrame(double(frame)),
                                                                     m_window->secondsOfFrame(1.0)))
                                .arg(frame)
                          : tr("第 %1 帧").arg(frame)};
    QStringList values{QString()};
    QList<QColor> colors{QColor()};
    for (int i = 0; i < channels.size() && i < kMaxListedChannels; ++i) {
        const int c = channels[i];
        names << m_store->channel(c).name;
        values << formatValue(double(m_store->valueAt(c, frame)));
        colors << m_store->channel(c).color;
    }
    const double swatch = metrics.height() * 0.6;
    double nameWidth = 0;
    double valueWidth = 0;
    for (int i = 0; i < names.size(); ++i) {
        // 第一行(帧号)没有值那一列，可以占满整行，不算进名字那一列的宽度
        if (i == 0)
            continue;
        nameWidth = std::max(nameWidth, metrics.horizontalAdvance(names[i]) + swatch + 4);
        valueWidth = std::max(valueWidth, metrics.horizontalAdvance(values[i]));
    }
    constexpr double kPad = 6.0;
    constexpr double kGap = 14.0;
    const double lineHeight = metrics.height() + 2;
    const double width = std::max(metrics.horizontalAdvance(names[0]), nameWidth + kGap + valueWidth) + 2 * kPad;
    const double height = lineHeight * double(names.size()) + 2 * kPad - 2;

    // 放在鼠标右下方；右边、下边放不下就翻到另一边，不跑出绘图区
    QRectF box(x + 12, mouseY + 12, width, height);
    if (box.right() > plot.right() - 2)
        box.moveRight(x - 12);
    if (box.bottom() > plot.bottom() - 2)
        box.moveBottom(mouseY - 12);
    if (box.top() < plot.top() + 2)
        box.moveTop(plot.top() + 2);

    painter.setPen(QPen(crosshair(), 0));
    painter.setBrush(overlayBackground());
    painter.drawRoundedRect(box, 4, 4);

    double y = box.top() + kPad;
    for (int i = 0; i < names.size(); ++i) {
        double left = box.left() + kPad;
        if (colors[i].isValid()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(colors[i]);
            painter.drawRoundedRect(QRectF(left, y + (lineHeight - swatch) / 2, swatch, swatch), 2, 2);
            left += swatch + 4;
        }
        painter.setPen(i == 0 ? axisText() : legendText());
        painter.drawText(QRectF(left, y, box.right() - kPad - left, lineHeight), Qt::AlignLeft | Qt::AlignVCenter,
                         names[i]);
        painter.drawText(QRectF(box.left() + kPad, y, width - 2 * kPad, lineHeight), Qt::AlignRight | Qt::AlignVCenter,
                         values[i]);
        y += lineHeight;
    }
}
