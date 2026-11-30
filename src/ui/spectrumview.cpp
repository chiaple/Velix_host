#include "ui/smoothing.h"
#include "ui/spectrumview.h"

#include <QFontDatabase>
#include <QFontMetrics>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/plotstyle.h"
#include "ui/latestcomputation.h"

using namespace PlotStyle;

namespace {

constexpr int kRefreshIntervalMs = 100;     // 频谱每秒更新 10 次就够看了，FFT 比画波形费劲
constexpr qsizetype kMaxPoints = 65536;     // 一次 FFT 最多用多少个点，再多就只算最近的这么多
constexpr int kMaxLegendLines = 6;          // 左上角最多列几个通道的峰值
constexpr double kDecibelRange = 100.0;     // dB 模式纵轴显示多大的范围
constexpr double kMinAmplitude = 1e-12;     // dB 模式里 0 换算成这个，免得 log(0)


// 频率显示几位小数：分辨率越细，小数越多
int frequencyDecimals(double resolutionHz)
{
    if (!(resolutionHz > 0.0))
        return 1;
    return qBound(0, int(std::ceil(-std::log10(resolutionHz))) + 1, 4);
}

} // namespace

SpectrumView::SpectrumView(ChannelStore *store, TimeWindow *window, FrameRateMeter *meter, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_window(window)
    , m_meter(meter)
{
    // 纵轴平滑跟着「设置」里的总开关
    setYSmoothing(Smoothing::axis());
    connect(Smoothing::notifier(), &Smoothing::Notifier::changed, this, [this] { setYSmoothing(Smoothing::axis()); });

    setMinimumSize(200, 80);
    setMouseTracking(true);  // 不按鼠标键移动也收到 mouseMoveEvent，悬停读数要用
    setToolTip(tr("频谱：上面示波器正在显示的那一段数据\n"
                  "滚轮：缩放频率轴；左右拖动：平移；双击：显示全部频率\n"
                  "左上角的峰值是当前显示的频率范围里最高的那个"));

    m_timer = new QTimer(this);
    m_timer->setObjectName(QStringLiteral("spectrumRefresh"));
    connect(m_timer, &QTimer::timeout, this, &SpectrumView::onTick);
    m_timer->setInterval(kRefreshIntervalMs);
    m_analysis = new LatestComputation<Analysis>(this, [this](Analysis result) {
        const auto range = m_window->currentRange();
        QList<int> channels;
        for (int c = 0; c < m_store->count(); ++c)
            if (m_filter && m_filter(c)) channels.append(c);
        const double rate = sampleRate();
        if (!isVisible() || channels != result.channels
            || ((m_manualRate > 0 || m_window->hasFrameInterval())
                && std::abs(rate - result.rate) > 1e-3 * std::max(rate, result.rate))
            || (m_window->isPaused() && (range.firstFrameNumber != result.firstFrame
                || range.count != result.rangePoints || inputRevisions(channels) != result.revisions))) {
            m_dirty = true;
            return;
        }
        m_traces = std::move(result.traces);
        m_rangePoints = result.rangePoints;
        m_usedPoints = result.usedPoints;
        update();
        emit analysisReady();
    });

    // 通道变了、数据清空了：马上丢掉旧结果再重算。换数据源时通道会全删掉，
    // 旧结果里的通道编号可能已经不存在了，留到下次定时器再算的话，中间重画一次就越界
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_traces.clear();
        m_ySmoother.reset();  // 通道换了：新数据的纵轴直接到位
        m_dirty = true;
        onTick();
    });
}

void SpectrumView::setChannelFilter(ChannelFilter filter)
{
    m_analysis->invalidate();
    m_filter = std::move(filter);
    m_dirty = true;
}

void SpectrumView::setManualSampleRate(double hz)
{
    m_analysis->invalidate();
    m_manualRate = hz > 0.0 ? hz : 0.0;
    m_dirty = true;
    update();
}

void SpectrumView::setDecibel(bool decibel)
{
    m_decibel = decibel;
    m_ySmoother.reset();  // 单位变了(幅值 ↔ dB)，从一种范围滑到另一种没有意义，直接到位
    update();
}

// 采样率按这个顺序取：频谱 ⚙ 里手填的 → 工作台设的 Δt(1 / Δt) → 实测帧率
double SpectrumView::sampleRate() const
{
    if (m_manualRate > 0.0)
        return m_manualRate;
    if (m_window->hasFrameInterval())
        return 1e6 / m_window->frameIntervalUs();
    return m_meter->rate();
}

double SpectrumView::maxFrequency() const
{
    return sampleRate() / 2.0;
}

// 刚显示出来：马上算一次，不用等定时器
void SpectrumView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    m_dirty = true;
    onTick();
    m_timer->start();
}

void SpectrumView::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    m_analysis->invalidate();
    QWidget::hideEvent(event);
}

// 定时器到了：看要不要重算。藏起来的时候什么都不做，不占 CPU
void SpectrumView::onTick()
{
    if (!isVisible())
        return;

    const TimeWindow::Range range = m_window->currentRange();
    QList<int> channels;
    for (int c = 0; c < m_store->count(); ++c) {
        if (m_filter && m_filter(c))
            channels.append(c);
    }
    const double rate = sampleRate();
    const auto revisions = inputRevisions(channels);

    // 实测帧率每次都会有一点点变化，变化不到千分之一不算变
    const bool rateChanged = std::abs(rate - m_lastRate) > 1e-3 * std::max(rate, m_lastRate);
    if (!m_dirty && !rateChanged && range.firstFrameNumber == m_lastFirstFrame && range.count == m_lastCount
        && channels == m_lastChannels && revisions == m_lastRevisions) {
        if (m_yAnimating)
            update();  // 数据没变，但纵轴还在往新范围滑：接着画
        return;
    }

    // 自动实测帧率会小幅波动，允许当前快照完成，再用下一份快照跟上；
    // 持续取消正在计算的结果，会使高负载下的频谱一直等不到可显示的一帧。
    if (m_dirty || (rateChanged && (m_manualRate > 0 || m_window->hasFrameInterval()))
        || channels != m_lastChannels || (m_window->isPaused()
        && (range.firstFrameNumber != m_lastFirstFrame || range.count != m_lastCount)))
        m_analysis->invalidate();
    m_dirty = false;
    m_lastFirstFrame = range.firstFrameNumber;
    m_lastCount = range.count;
    m_lastChannels = channels;
    m_lastRevisions = revisions;
    m_lastRate = rate;
    recompute();
    update();
}

void SpectrumView::recompute()
{
    const TimeWindow::Range range = m_window->currentRange();
    const double rate = sampleRate();
    const qsizetype used = std::min(range.count, kMaxPoints);
    if (rate <= 0.0 || used < 8 || m_lastChannels.isEmpty()) {
        m_analysis->invalidate();
        m_traces.clear();
        m_rangePoints = range.count;
        m_usedPoints = used;
        update();
        return;
    }

    // 点太多时只算这一段最右边(最新)的部分
    const qsizetype from = range.first + range.count - used;
    std::vector<std::pair<int, std::vector<float>>> inputs;
    inputs.reserve(size_t(m_lastChannels.size()));
    for (int c : m_lastChannels) {
        inputs.emplace_back(c, std::vector<float>());
        auto &samples = inputs.back().second;
        samples.reserve(size_t(used));
        m_store->channel(c).samples.forEach(from, used, [&](float v) { samples.push_back(v); });
    }
    m_analysis->submit([inputs = std::move(inputs), rate, first = range.firstFrameNumber, count = range.count, used,
                        channels = m_lastChannels, revisions = m_lastRevisions] {
        Analysis result;
        result.firstFrame = first;
        result.rangePoints = count;
        result.usedPoints = used;
        result.rate = rate;
        result.channels = channels;
        result.revisions = revisions;
        for (const auto &input : inputs) {
            Trace trace;
            trace.channel = input.first;
            trace.spectrum = Spectrum::compute(input.second, rate);
            if (trace.spectrum.sampleCount > 0) result.traces.push_back(std::move(trace));
        }
        return result;
    });
}

QList<quint64> SpectrumView::inputRevisions(const QList<int> &channels) const
{
    const auto range = m_window->currentRange();
    const auto used = std::min(range.count, kMaxPoints);
    QList<quint64> revisions;
    for (int c : channels)
        revisions.append(m_store->channel(c).samples.rangeRevision(range.first + range.count - used, used));
    return revisions;
}

const Spectrum::Result *SpectrumView::spectrum(int channel) const
{
    for (const auto &trace : m_traces)
        if (trace.channel == channel) return &trace.spectrum;
    return nullptr;
}

void SpectrumView::setInfoVisible(bool visible)
{
    if (m_infoVisible == visible)
        return;
    m_infoVisible = visible;
    update();
}

QRectF SpectrumView::plotRect() const
{
    return QRectF(rect()).adjusted(kMarginLeft, kMarginTop, -kMarginRight, -kMarginBottom);
}

void SpectrumView::viewRange(double &low, double &high) const
{
    const double top = maxFrequency();
    if (m_fullRange) {
        low = 0.0;
        high = top;
    } else {
        high = std::min(m_high, top);
        low = std::clamp(m_low, 0.0, high);
    }
}

void SpectrumView::setViewRange(double low, double high)
{
    const double top = maxFrequency();
    if (!(top > 0.0))
        return;

    // 最多放大到几个频点宽，再放大也只是把同一根线拉长
    double minSpan = top * 1e-4;
    if (!m_traces.empty())
        minSpan = std::max(minSpan, m_traces.front().spectrum.binHz * 4.0);

    double span = std::max(high - low, minSpan);
    if (span >= top) {  // 缩小到比全部还大：就是全部
        m_fullRange = true;
        update();
        return;
    }
    low = std::clamp(low, 0.0, top - span);  // 不超出 0 ~ 最高频率，挪回来而不是截短
    m_fullRange = false;
    m_low = low;
    m_high = low + span;
    update();
}

double SpectrumView::toDisplay(float amplitude) const
{
    if (!m_decibel)
        return double(amplitude);
    return 20.0 * std::log10(std::max(double(amplitude), kMinAmplitude));
}

// ---------- 鼠标 ----------

void SpectrumView::wheelEvent(QWheelEvent *event)
{
    const QRectF plot = plotRect();
    if (!(maxFrequency() > 0.0) || plot.width() < 1.0) {
        event->ignore();
        return;
    }
    double low = 0.0;
    double high = 0.0;
    viewRange(low, high);

    // 以鼠标处的频率为中心缩放：缩放前后，鼠标下面还是同一个频率
    const double ratio = std::clamp((event->position().x() - plot.left()) / plot.width(), 0.0, 1.0);
    const double anchor = low + ratio * (high - low);
    const double factor = std::pow(kZoomPerNotch, -event->angleDelta().y() / kNotch);
    const double span = (high - low) * factor;
    setViewRange(anchor - ratio * span, anchor - ratio * span + span);
    event->accept();
}

void SpectrumView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_dragging = true;
    m_dragStartX = event->position().x();
    viewRange(m_dragStartLow, m_dragStartHigh);
}

void SpectrumView::mouseMoveEvent(QMouseEvent *event)
{
    const QRectF plot = plotRect();
    const double x = event->position().x();
    m_hoverX = plot.contains(event->position()) ? x : -1.0;

    if (m_dragging && std::abs(x - m_dragStartX) >= kDragThreshold && plot.width() >= 1.0) {
        setCursor(Qt::SizeHorCursor);
        // 往右拖，看到的是更低的频率：跟拖动地图一样，手往哪拖，图就往哪走
        const double shift = (x - m_dragStartX) / plot.width() * (m_dragStartHigh - m_dragStartLow);
        setViewRange(m_dragStartLow - shift, m_dragStartHigh - shift);
    }
    update();
}

void SpectrumView::mouseReleaseEvent(QMouseEvent *event)
{
    m_dragging = false;
    unsetCursor();
    QWidget::mouseReleaseEvent(event);
}

void SpectrumView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_fullRange = true;
        update();
    }
}

void SpectrumView::leaveEvent(QEvent *event)
{
    m_hoverX = -1.0;
    update();
    QWidget::leaveEvent(event);
}

// ---------- 绘制 ----------

void SpectrumView::drawHint(QPainter &painter, const QString &text)
{
    painter.setPen(axisText());
    painter.drawText(rect(), Qt::AlignCenter, text);
}

// 谐波表：每个通道一列(最多 3 个，再多放不下)，每次谐波一行，写幅值和占基波的百分比；最下面一行 THD
QRectF SpectrumView::drawHarmonics(QPainter &painter, const QRectF &plot)
{
    constexpr int kMaxColumns = 3;
    constexpr int kMaxOrder = 10;
    const QFontMetricsF metrics(painter.font());
    const double lineHeight = metrics.height() + 2;
    constexpr double kPad = 6.0;
    constexpr double kGap = 14.0;

    struct Column
    {
        QColor color;
        QString name;
        Spectrum::Harmonics harmonics;
    };
    std::vector<Column> columns;
    size_t orders = 0;
    for (const Trace &trace : m_traces) {
        if (int(columns.size()) == kMaxColumns)
            break;
        const ChannelStore::Channel &channel = m_store->channel(trace.channel);
        Column column{channel.color, channel.name, Spectrum::harmonics(trace.spectrum, m_fundamentalHz, kMaxOrder)};
        orders = std::max(orders, column.harmonics.orders.size());
        columns.push_back(std::move(column));
    }
    if (columns.empty())
        return {};
    // 图矮放不下：少列几次(表头、基波频率、THD 三行一定要有)
    const int room = int((plot.height() - 12 - 2 * kPad) / lineHeight) - 3;
    if (room < 1)
        return {};
    orders = std::min(orders, size_t(room));

    // rows[r][c]：第 0 列是行名，后面每个通道一列
    std::vector<QStringList> rows;
    QStringList header{tr("谐波")};
    QStringList base{m_fundamentalHz > 0.0 ? tr("基波(手动)") : tr("基波")};
    QStringList thd{tr("THD")};
    for (const Column &column : columns) {
        header << column.name;
        if (!column.harmonics.isValid()) {
            base << QStringLiteral("—");
            thd << QStringLiteral("—");
            continue;
        }
        base << tr("%1 Hz").arg(QString::number(column.harmonics.orders.front().frequency, 'g', 5));
        thd << QStringLiteral("%1 %").arg(column.harmonics.thd * 100.0, 0, 'f', 2);
    }
    rows.push_back(header);
    rows.push_back(base);
    for (size_t order = 0; order < orders; ++order) {
        QStringList row{tr("%1 次").arg(order + 1)};
        for (const Column &column : columns) {
            const auto &list = column.harmonics.orders;
            if (!column.harmonics.isValid() || order >= list.size()) {
                row << QStringLiteral("—");
                continue;
            }
            // 不到基波百万分之一的是计算误差，写成 0，不写 2.3e-07 这种
            const double amplitude = list[order].amplitude < list.front().amplitude * 1e-6 ? 0.0 : list[order].amplitude;
            const double percent = amplitude / list.front().amplitude * 100.0;
            row << QStringLiteral("%1  %2 %").arg(QString::number(amplitude, 'g', 4)).arg(percent, 6, 'f', 2);
        }
        rows.push_back(row);
    }
    rows.push_back(thd);

    const double swatch = metrics.height() * 0.6;
    std::vector<double> widths(columns.size() + 1, 0.0);
    for (size_t r = 0; r < rows.size(); ++r) {
        for (qsizetype c = 0; c < rows[r].size(); ++c) {
            double w = metrics.horizontalAdvance(rows[r][c]);
            if (r == 0 && c > 0)
                w += swatch + 4;
            widths[size_t(c)] = std::max(widths[size_t(c)], w);
        }
    }
    // 图窄放不下：从右边去掉通道，最少留一个
    size_t shown = widths.size();
    auto tableWidth = [&] {
        double width = 2 * kPad + double(shown - 1) * kGap;
        for (size_t c = 0; c < shown; ++c)
            width += widths[c];
        return width;
    };
    while (shown > 2 && tableWidth() > plot.width() - 12)
        --shown;
    if (tableWidth() > plot.width() - 12)
        return {};

    const QRectF box(plot.right() - 6 - tableWidth(), plot.top() + 6, tableWidth(),
                     lineHeight * double(rows.size()) + 2 * kPad - 2);
    painter.setPen(Qt::NoPen);
    painter.setBrush(overlayBackground());
    painter.drawRoundedRect(box, 4, 4);
    double y = box.top() + kPad;
    for (size_t r = 0; r < rows.size(); ++r) {
        double x = box.left() + kPad;
        for (size_t c = 0; c < shown; ++c) {
            QRectF cell(x, y, widths[c], lineHeight);
            QString text = rows[r][qsizetype(c)];
            if (r == 0 && c > 0) {
                // 表头：通道颜色的小方块 + 名字，靠右对齐(跟下面的数字对齐)
                const double textWidth = metrics.horizontalAdvance(text);
                painter.setPen(Qt::NoPen);
                painter.setBrush(columns[c - 1].color);
                painter.drawRoundedRect(QRectF(cell.right() - textWidth - swatch - 4, y + (lineHeight - swatch) / 2,
                                               swatch, swatch), 2, 2);
            }
            // 行名、表头淡一点；数字醒目，THD 那一行是结论，也醒目
            painter.setPen(r == 0 || c == 0 ? axisText() : legendText());
            painter.drawText(cell, (c == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter, text);
            x += widths[c] + kGap;
        }
        y += lineHeight;
    }
    return box;
}

void SpectrumView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), background(this));
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    const QRectF plot = plotRect();
    m_yAnimating = false;  // 先当成不用接着画；画到纵轴那一步再按平滑器的结果改。中途画不了提前返回时就不会一直重画
    if (plot.width() < 20 || plot.height() < 20)
        return;

    // ---- 1. 算不出来的情况：说清楚为什么 ----
    const double rate = sampleRate();
    if (!(rate > 0.0)) {
        drawHint(painter, tr("频谱：正在测量采样率…\n也可以右键「设置…」手动填"));
        return;
    }
    if (m_lastChannels.isEmpty()) {
        drawHint(painter, tr("频谱：上面的示波器还没有选择通道"));
        return;
    }
    if (m_traces.empty()) {
        drawHint(painter, tr("频谱：数据太少"));
        return;
    }

    double low = 0.0;
    double high = 0.0;
    viewRange(low, high);
    if (!(high > low))
        return;

    // ---- 2. 纵轴范围：看得见的频率范围里最高的那个点 ----
    float visibleMax = 0.0f;
    for (const Trace &trace : m_traces) {
        const std::vector<float> &a = trace.spectrum.amplitude;
        const auto first = size_t(std::floor(low / trace.spectrum.binHz));
        const auto last = std::min(a.size() - 1, size_t(std::ceil(high / trace.spectrum.binHz)));
        for (size_t k = std::max<size_t>(first, 1); k <= last; ++k)  // 0 Hz 已经减掉了，不算
            visibleMax = std::max(visibleMax, a[k]);
    }
    double yLow = 0.0;
    double yHigh = 0.0;
    if (m_decibel) {
        yHigh = std::ceil((toDisplay(visibleMax) + 3.0) / 10.0) * 10.0;  // 往上取整到 10 dB
        yLow = yHigh - kDecibelRange;
    } else {
        yHigh = visibleMax > 0.0f ? double(visibleMax) * 1.1 : 1.0;
    }
    // 上面算的是目标范围，显示的范围往它滑过去(两次重画之间最多按 50 ms 算，见波形图里同样的写法)
    if (!m_ySmoothClock.isValid())
        m_ySmoothClock.start();
    m_yAnimating = m_ySmoother.step(yLow, yHigh, double(std::min<qint64>(m_ySmoothClock.restart(), 50)));
    yLow = m_ySmoother.low();
    yHigh = m_ySmoother.high();

    auto mapX = [&](double f) { return plot.left() + (f - low) * plot.width() / (high - low); };
    auto mapY = [&](double v) {
        return plot.bottom() - (std::clamp(v, yLow, yHigh) - yLow) * plot.height() / (yHigh - yLow);
    };

    // ---- 3. 网格和刻度 ----
    painter.setPen(QPen(grid(), 0));
    painter.drawRect(plot);

    const double yStep = niceStep(yHigh - yLow, qBound(2, int(plot.height() / 28), 5));  // 矮的图上少几个刻度
    const int yDigits = qBound(3, int(std::ceil(std::log10(std::max(std::abs(yLow), std::abs(yHigh)) / yStep))) + 2, 12);
    // 网格线先画；刻度数字等曲线、图例画完再画(见第 5 步)，压在曲线上面，又不跟图例撞
    std::vector<std::pair<double, QString>> yLabels;
    for (double y = std::ceil(yLow / yStep) * yStep; y <= yHigh; y += yStep) {
        const double py = mapY(y);
        painter.setPen(QPen(grid(), 0));
        painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py));
        QString label = QString::number(std::abs(y) < yStep * 1e-6 ? 0.0 : y, 'g', yDigits);
        if (m_decibel)
            label += QStringLiteral(" dB");  // 上面不留单独一行了，单位直接跟在刻度数字后面
        yLabels.emplace_back(py, label);
    }

    // 横轴刻度数跟着宽度走，窄的图上数字不会挤在一起
    const double xStep = niceStep(high - low, qBound(2, int(plot.width() / 90), 8));
    const int xDigits = qBound(3, int(std::ceil(std::log10(std::max(high, 1e-9) / xStep))) + 2, 12);
    for (double f = std::ceil(low / xStep) * xStep; f <= high; f += xStep) {
        const double px = mapX(f);
        painter.setPen(QPen(grid(), 0));
        painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
        // 横轴单位跟在最后一个刻度数字后面(左边不留白了，原来写在左下角的地方没有了)
        QString label = QString::number(f, 'g', xDigits);
        if (f + xStep > high)
            label += QStringLiteral(" Hz");
        drawXLabel(painter, px, plot.bottom() + 4, label, 0, width());
    }

    // ---- 4. 画曲线：频点比像素多时，每个像素列取这一列里最高的频点，尖峰不会丢 ----
    painter.save();
    painter.setClipRect(plot);
    for (const Trace &trace : m_traces) {
        const std::vector<float> &a = trace.spectrum.amplitude;
        const double binHz = trace.spectrum.binHz;
        const double firstBin = low / binHz;
        const double binsPerPixel = (high - low) / binHz / plot.width();

        QPainterPath path;
        bool started = false;
        auto addPoint = [&](double px, float amplitude) {
            const QPointF point(px, mapY(toDisplay(amplitude)));
            if (started) {
                path.lineTo(point);
            } else {
                path.moveTo(point);
                started = true;
            }
        };

        if (binsPerPixel > 2.0) {
            const int columns = int(plot.width());
            for (int column = 0; column < columns; ++column) {
                const auto from = size_t(firstBin + column * binsPerPixel);
                if (from >= a.size())
                    break;
                const auto to = std::min(a.size(), std::max(from + 1, size_t(firstBin + (column + 1) * binsPerPixel)));
                addPoint(plot.left() + column + 0.5, *std::max_element(a.begin() + qsizetype(from), a.begin() + qsizetype(to)));
            }
        } else {
            const auto first = size_t(std::max(0.0, std::floor(firstBin)));
            const auto last = std::min(a.size() - 1, size_t(std::ceil(high / binHz)));
            for (size_t k = first; k <= last; ++k)
                addPoint(mapX(double(k) * binHz), a[k]);
        }

        painter.setPen(QPen(m_store->channel(trace.channel).color, 0));
        painter.drawPath(path);
    }
    painter.restore();

    const QFontMetrics metrics = painter.fontMetrics();
    const Spectrum::Result &first = m_traces.front().spectrum;
    const int decimals = frequencyDecimals(first.resolutionHz);

    // ---- 5. 左上角图例：每个通道在看得见的频率范围里最高的峰。最多占绘图区六成高，不把曲线全盖住 ----
    const int lineHeight = metrics.height();
    const int maxLines = std::min(kMaxLegendLines + 1, int((plot.height() * 0.6 - 8) / lineHeight));
    struct LegendLine
    {
        QString text;
        QColor color;  // 无效颜色(没设置)就不画色块
    };
    QList<LegendLine> lines;
    for (size_t i = 0; i < m_traces.size() && lines.size() < maxLines; ++i) {
        const Trace &trace = m_traces[i];
        const int remaining = int(m_traces.size() - i);  // 包括这个在内还剩几个没列
        if (remaining > 1 && maxLines > 1 && lines.size() == maxLines - 1) {
            lines.append({tr("…还有 %1 个通道").arg(remaining), QColor()});
            break;
        }
        const ChannelStore::Channel &channel = m_store->channel(trace.channel);
        const Spectrum::Peak peak = Spectrum::findPeak(trace.spectrum, low, high);
        if (!(peak.amplitude > 0.0)) {
            lines.append({tr("%1  没有峰").arg(channel.name), channel.color});
            continue;
        }
        QString amplitude = m_decibel ? tr("%1 dB").arg(toDisplay(float(peak.amplitude)), 0, 'f', 1)
                                      : QString::number(peak.amplitude, 'g', 4);
        if (!m_decibel && !channel.unit.isEmpty())
            amplitude += QLatin1Char(' ') + channel.unit;
        lines.append({tr("%1  %2 Hz  %3").arg(channel.name, QString::number(peak.frequency, 'f', decimals), amplitude),
                      channel.color});
    }

    int legendWidth = 0;
    for (const LegendLine &line : lines)
        legendWidth = std::max(legendWidth, metrics.horizontalAdvance(line.text));
    const QRectF legend(plot.left() + 6, plot.top() + 6, legendWidth + 24, lineHeight * lines.size() + 8);
    painter.setPen(Qt::NoPen);
    painter.setBrush(overlayBackground());
    if (!lines.isEmpty())
        painter.drawRoundedRect(legend, 4, 4);
    for (int i = 0; i < lines.size(); ++i) {
        const LegendLine &line = lines.at(i);
        const double y = legend.top() + 4 + i * lineHeight;
        if (line.color.isValid()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(line.color);
            painter.drawRoundedRect(QRectF(legend.left() + 6, y + lineHeight / 2.0 - 4, 8, 8), 2, 2);
        }
        painter.setPen(line.color.isValid() ? legendText() : axisText());
        painter.drawText(QRectF(legend.left() + 18, y, legendWidth + 4, lineHeight), Qt::AlignLeft | Qt::AlignVCenter,
                         line.text);
    }

    // 纵轴刻度数字：在绘图区里面的左边，跟图例撞上的不画
    for (const auto &[py, text] : yLabels)  // 结构化绑定：把 pair 的两个成员拆成两个变量
        drawYLabel(painter, plot, py, text, lines.isEmpty() ? QRectF() : legend.adjusted(0, -2, 0, 2));

    const QRectF harmonicsBox = m_harmonicsShown ? drawHarmonics(painter, plot) : QRectF();

    // ---- 6. 右上角：采样率、分辨率(鼠标在控件上时才画)。图窄的时候从长到短挑一个放得下的 ----
    if (m_infoVisible) {
        const QString rateText = tr("%1 Hz(%2)").arg(QLocale().toString(rate, 'f', rate >= 100.0 ? 0 : 2),
                                                     m_manualRate > 0.0            ? tr("手动")
                                                     : m_window->hasFrameInterval() ? tr("按 Δt")
                                                                                    : tr("实测"));
        const QString full = tr("采样率 %1 · 分辨率 %2 Hz").arg(rateText, QString::number(first.resolutionHz, 'f', decimals));
        const QStringList candidates = {
            m_usedPoints < m_rangePoints ? full + tr(" · 只算最近 %L1 点").arg(m_usedPoints) : full,
            full,
            tr("采样率 %1").arg(rateText),
            rateText,
        };
        for (const QString &info : candidates) {
            const double width = metrics.horizontalAdvance(info) + 12;
            if (width > plot.width() - 12)
                continue;
            QRectF box(plot.right() - 6 - width, plot.top() + 6, width, lineHeight + 4);
            // 跟图例或谐波表撞上了：放到右下角
            if ((!lines.isEmpty() && box.intersects(legend)) || box.intersects(harmonicsBox))
                box.moveBottom(plot.bottom() - 6);
            if (box.intersects(harmonicsBox))  // 谐波表一直占到底：不画了
                break;
            painter.setPen(Qt::NoPen);
            painter.setBrush(overlayBackground());
            painter.drawRoundedRect(box, 4, 4);
            painter.setPen(axisText());
            painter.drawText(box, Qt::AlignCenter, info);
            break;
        }
    }

    // ---- 7. 鼠标悬停：竖线和那里的频率 ----
    if (m_hoverX >= plot.left() && m_hoverX <= plot.right() && !m_dragging) {
        const double f = low + (m_hoverX - plot.left()) / plot.width() * (high - low);
        painter.setPen(QPen(axisText(), 0, Qt::DashLine));
        painter.drawLine(QPointF(m_hoverX, plot.top()), QPointF(m_hoverX, plot.bottom()));

        const QString text = tr("%1 Hz").arg(f, 0, 'f', decimals);
        const double width = metrics.horizontalAdvance(text) + 12;
        // 靠右边时标签放到竖线左边，免得超出去
        const double x = m_hoverX + width + 4 > plot.right() ? m_hoverX - width - 4 : m_hoverX + 4;
        const QRectF label(x, plot.bottom() - lineHeight - 8, width, lineHeight + 4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(overlayBackground());
        painter.drawRoundedRect(label, 4, 4);
        painter.setPen(legendText());
        painter.drawText(label, Qt::AlignCenter, text);
    }
}
