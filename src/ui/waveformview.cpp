#include "ui/waveformview.h"

#include <QFontDatabase>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "data/channelstore.h"
#include "data/timewindow.h"
#include "ui/plotstyle.h"

using namespace PlotStyle;  // 配色、留白、刻度间隔，跟频谱图共用

namespace {

// 每秒重画几次跟着屏幕刷新率走(60 Hz 屏 60 次，144 Hz 屏 144 次)，再快屏幕也显示不出来。
// 读不到刷新率时按 60；限制在 30 ~ 240，免得读到怪数
constexpr double kDefaultRefreshRate = 60.0;
constexpr double kMinRefreshRate = 30.0;
constexpr double kMaxRefreshRate = 240.0;

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

// 一个通道这次要画的数据。降采样时 lo/hi 是每个像素列的最小/最大值；不降采样时 lo 就是原始点
struct Trace
{
    QColor color;
    std::vector<float> lo;
    std::vector<float> hi;
};

} // namespace

WaveformView::WaveformView(ChannelStore *store, TimeWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
{
    setMinimumSize(200, 60);  // 不能比 3 行高的控件能给的地方大，不然横轴会被挤出去
    setToolTip(tr("滚轮：缩放横轴(所有波形图一起)\n"
                  "左侧刻度上滚轮，或按住 ⌥ / ⌘ 滚轮：缩放纵轴\n"
                  "上下拖动：平移纵轴；暂停时左右拖动：往回翻看\n"
                  "双击：纵轴恢复自适应"));

    // PreciseTimer：精确定时。默认的 CoarseTimer 为了省电允许 5% 误差，还会跟别的定时器凑到一起触发，
    // 16 ms 一次实际只有 50 次左右；精确定时才能稳在屏幕刷新率上
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &WaveformView::onTick);
    updateRefreshRate();

    // 通道名称变了、数据清空了、显示点数或暂停状态变了：马上重画
    connect(m_store, &ChannelStore::channelsChanged, this, qOverload<>(&QWidget::update));
    connect(m_window, &TimeWindow::changed, this, qOverload<>(&QWidget::update));

    m_fpsClock.start();
}

void WaveformView::setShowAllChannels(bool showAll)
{
    m_showAll = showAll;
    m_shown.clear();
    update();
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
    if (!m_autoY)
        m_ySmoother.setCurrent(m_yMin, m_yMax);  // 从手动时看到的范围滑到自动算出的范围
    m_autoY = true;
    update();
}

void WaveformView::setManualYRange(double min, double max)
{
    // 范围太小(放大过头)或者不合法就不改。!(a > b) 的写法也能挡住 NaN：NaN 跟谁比都是 false
    if (!(max - min > 1e-9 * qMax(1.0, qMax(std::abs(min), std::abs(max)))))
        return;
    m_autoY = false;
    m_yMin = min;
    m_yMax = max;
    update();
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
    update();
    emit shownChannelsChanged();
}

// 按所在屏幕的刷新率设重画间隔
void WaveformView::updateRefreshRate()
{
    const QScreen *s = screen();
    const double rate = s && s->refreshRate() > 1.0 ? s->refreshRate() : kDefaultRefreshRate;
    const double clamped = qBound(kMinRefreshRate, rate, kMaxRefreshRate);
    m_timer->start(qMax(1, qRound(1000.0 / clamped)));  // 已经在跑的定时器再 start 会按新间隔重新开始
}

// 刚显示出来时才有窗口句柄(QWindow)，这时接上"换了屏幕"的信号：窗口拖到另一块屏上，按那块屏的刷新率重新设
void WaveformView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (QWindow *handle = window()->windowHandle())
        connect(handle, &QWindow::screenChanged, this, &WaveformView::updateRefreshRate, Qt::UniqueConnection);
    updateRefreshRate();
}

// 定时器到了：有新数据才重画。update() 只是"预约"一次重画，Qt 会合并多次预约，在合适的时候调 paintEvent
void WaveformView::onTick()
{
    // 纵轴还在往新范围滑：没有新数据(或者暂停了)也接着画，一直画到滑到位
    if (m_yAnimating || (!m_window->isPaused() && m_store->totalFrames() != m_lastPaintedTotal))
        update();

    // 没有新数据时也要让 FPS 读数归零
    if (m_fpsClock.elapsed() >= 1000)
        countFrameRate();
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

void WaveformView::setInfoVisible(bool visible)
{
    if (m_infoVisible == visible)
        return;
    m_infoVisible = visible;
    update();
}

void WaveformView::setTitleReserve(int width)
{
    m_titleReserve = width;
    update();
}

QRectF WaveformView::plotRect() const
{
    return QRectF(rect()).adjusted(kMarginLeft, kMarginTop, -kMarginRight, -kMarginBottom);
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
        m_window->setSize(qsizetype(std::llround(double(m_window->size()) * factor)));

    event->accept();  // 吃掉滚轮事件，不然外面的页面也会跟着滚
}

void WaveformView::zoomY(double factor, double y)
{
    const QRectF plot = plotRect();
    const double py = qBound(plot.top(), y, plot.bottom());
    const double center = m_yMax - (py - plot.top()) / plot.height() * (m_yMax - m_yMin);  // 鼠标处的值

    // 鼠标处的值不动，上下两边按比例缩放
    setManualYRange(center - (center - m_yMin) * factor, center + (m_yMax - center) * factor);
}

void WaveformView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !plotRect().contains(event->position())) {
        QWidget::mousePressEvent(event);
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
    if (m_dragAxis == DragAxis::None)
        return;

    const QPointF pos = event->position();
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
    } else if (m_window->isPaused()) {
        // 往右拖看更早的数据。像素换算成帧数，不够一帧的部分留到下次
        const double framesPerPixel = double(m_window->currentRange().count) / plot.width();
        const auto frames = qint64(std::llround((pos.x() - m_dragLastX) * framesPerPixel));
        if (frames != 0) {
            m_window->scrollBy(frames);
            m_dragLastX += double(frames) / framesPerPixel;
        }
    }
}

void WaveformView::mouseReleaseEvent(QMouseEvent *event)
{
    m_dragAxis = DragAxis::None;
    unsetCursor();
    QWidget::mouseReleaseEvent(event);
}

void WaveformView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        setAutoY();
}

// ---------- 绘制 ----------

void WaveformView::paintEvent(QPaintEvent *)
{
    ++m_paintsThisSecond;
    countFrameRate();

    QPainter painter(this);
    painter.fillRect(rect(), background());
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    const QRectF plot = plotRect();
    m_yAnimating = false;  // 先当成不用接着画；画到纵轴那一步再按平滑器的结果改。中途提前返回时就不会一直重画

    // ---- 1. 这次画哪一段：由共用的时间窗口决定，几个图画的是同一段 ----
    m_lastPaintedTotal = m_store->totalFrames();
    const TimeWindow::Range range = m_window->currentRange();
    const qsizetype first = range.first;
    const qsizetype count = range.count;
    const qint64 firstFrameNumber = range.firstFrameNumber;

    if (plot.width() < 20 || plot.height() < 20)
        return;
    if (count < 2) {
        m_ySmoother.reset();  // 数据清空了：下次有数据直接到位，不从清空前的范围滑过来
        drawHint(painter, tr("等待数据…\n连接后自动识别 JustFloat / FireWater / 文字"));
        return;
    }

    // ---- 2. 取出每个可见通道的数据，同时找出纵轴范围(手动纵轴时找出来也不用) ----
    const int columns = int(plot.width());
    const bool decimate = count > qsizetype(columns) * 2;  // 点比像素多很多才降采样

    std::vector<Trace> traces;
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

        Trace trace;
        trace.color = channel.color;

        if (decimate) {
            trace.lo.assign(size_t(columns), kNaN);
            trace.hi.assign(size_t(columns), kNaN);
            qint64 i = 0;
            channel.samples.forEach(first, count, [&](float v) {
                const auto column = size_t(i++ * columns / count);  // 第 i 个点落在哪个像素列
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
            std::for_each(trace.hi.begin(), trace.hi.end(), widenRange);
        } else {
            trace.lo.reserve(size_t(count));
            channel.samples.forEach(first, count, [&](float v) { trace.lo.push_back(v); });
        }
        std::for_each(trace.lo.begin(), trace.lo.end(), widenRange);

        traces.push_back(std::move(trace));
    }

    if (traces.empty()) {
        m_ySmoother.reset();
        drawHint(painter, tr("这个图还没有选择通道\n右键选「通道」，勾上要显示的通道"));
        return;
    }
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
    } else {
        m_yAnimating = false;
    }
    const double yLow = m_yMin;
    const double yHigh = m_yMax;

    auto mapX = [&](double index) { return plot.left() + index * plot.width() / double(count - 1); };
    auto mapY = [&](double v) { return plot.bottom() - (v - yLow) * plot.height() / (yHigh - yLow); };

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

    const double xStep = niceStep(double(count), 6);
    for (double x = std::ceil(firstFrameNumber / xStep) * xStep; x < firstFrameNumber + count; x += xStep) {
        const double px = mapX(x - firstFrameNumber);
        painter.setPen(QPen(grid(), 0));
        painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
        drawXLabel(painter, px, plot.bottom() + 4, QString::number(qint64(x)), 0, width());
    }

    // ---- 4. 画曲线：遇到 NaN 断开 ----
    painter.save();
    painter.setClipRect(plot);
    for (const Trace &trace : traces) {
        QPainterPath path;
        bool penDown = false;
        auto addPoint = [&](double px, float v) {
            if (!std::isfinite(v)) {
                penDown = false;
                return;
            }
            const QPointF point(px, mapY(double(v)));
            if (penDown)
                path.lineTo(point);
            else
                path.moveTo(point);
            penDown = true;
        };

        if (decimate) {
            // 每列从最小值画到最大值，相邻两列首尾相连
            for (int c = 0; c < columns; ++c) {
                const double px = plot.left() + c;
                addPoint(px, trace.lo[size_t(c)]);
                addPoint(px, trace.hi[size_t(c)]);
            }
        } else {
            for (size_t i = 0; i < trace.lo.size(); ++i)
                addPoint(mapX(double(i)), trace.lo[i]);
        }

        painter.setPen(QPen(trace.color, 0));  // 宽度 0 = 1 像素细线，缩放也不变粗
        painter.drawPath(path);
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
    if (!m_autoY)
        drawTag(tr("纵轴手动 · 双击恢复自动"), manualText());

    if (m_infoVisible) {
        const QString info = tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(count).arg(traces.size());
        const double width = metrics.horizontalAdvance(info) + 12;
        QRectF box(plot.right() - 6 - width, tagTop, width, tagHeight);
        if (box.left() < x)  // 图太窄，跟左边的提示撞上了：挪到下一行
            box.translate(0, tagHeight + 4);
        drawOverlay(box, info, axisText());
    }
}
