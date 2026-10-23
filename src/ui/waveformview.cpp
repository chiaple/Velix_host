#include "ui/waveformview.h"

#include <QFontDatabase>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "data/channelstore.h"

namespace {

// 颜色跟 dark.qss 的配色一致
const QColor kBackground(0x14, 0x15, 0x18);
const QColor kGrid(0x24, 0x27, 0x2c);
const QColor kAxisText(0x8a, 0x90, 0x99);
const QColor kPausedText(0xf5, 0xa5, 0x24);

// 绘图区四周留给坐标轴文字的空间
constexpr int kMarginLeft = 64;
constexpr int kMarginRight = 12;
constexpr int kMarginTop = 24;
constexpr int kMarginBottom = 24;

constexpr int kRefreshIntervalMs = 16;  // 约 60 帧/秒

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

// 一个"好看"的刻度间隔：1、2、5 乘以 10 的整数次方，比如 0.2、50、1000
double niceStep(double range, int targetTicks)
{
    const double raw = range / targetTicks;
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    const double normalized = raw / magnitude;
    double nice = 10.0;
    if (normalized < 1.5)
        nice = 1.0;
    else if (normalized < 3.0)
        nice = 2.0;
    else if (normalized < 7.0)
        nice = 5.0;
    return nice * magnitude;
}

// 一个通道这次要画的数据。降采样时 lo/hi 是每个像素列的最小/最大值；不降采样时 lo 就是原始点
struct Trace
{
    QColor color;
    std::vector<float> lo;
    std::vector<float> hi;
};

} // namespace

WaveformView::WaveformView(ChannelStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
{
    setMinimumSize(300, 160);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &WaveformView::onTick);
    timer->start(kRefreshIntervalMs);

    // 勾选/取消通道、清空数据时马上重画
    connect(m_store, &ChannelStore::channelsChanged, this, qOverload<>(&QWidget::update));

    m_fpsClock.start();
}

void WaveformView::setWindowSize(qsizetype frames)
{
    m_windowSize = qMax<qsizetype>(2, frames);
    update();
}

void WaveformView::setPaused(bool paused)
{
    m_paused = paused;
    m_pausedTotal = m_store->totalFrames();
    update();
}

// 定时器到了：有新数据才重画。update() 只是"预约"一次重画，Qt 会合并多次预约，在合适的时候调 paintEvent
void WaveformView::onTick()
{
    if (!m_paused && m_store->totalFrames() != m_lastPaintedTotal)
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

void WaveformView::paintEvent(QPaintEvent *)
{
    ++m_paintsThisSecond;
    countFrameRate();

    QPainter painter(this);
    painter.fillRect(rect(), kBackground);
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    const QRectF plot = QRectF(rect()).adjusted(kMarginLeft, kMarginTop, -kMarginRight, -kMarginBottom);

    // ---- 1. 算出这次要画哪一段：缓冲区里最新的 windowSize 帧，暂停时停在暂停那一刻 ----
    const qint64 total = m_store->totalFrames();
    const qsizetype buffered = m_store->bufferedFrames();
    m_lastPaintedTotal = total;

    // 暂停之后又来了多少帧(暂停时点了清空，total 会比暂停时还小，按 0 算)
    const qint64 lag = m_paused ? qMax<qint64>(0, total - m_pausedTotal) : 0;
    const qsizetype end = qsizetype(qMax<qint64>(0, buffered - lag));  // 这一段的末尾在缓冲区里的位置
    const qsizetype count = qMin(m_windowSize, end);
    const qsizetype first = end - count;
    const qint64 firstFrameNumber = total - buffered + first;   // 这一段第一帧的编号，横轴刻度用

    if (count < 2 || plot.width() < 20 || plot.height() < 20) {
        painter.setPen(kAxisText);
        painter.drawText(rect(), Qt::AlignCenter,
                         tr("等待数据…\n连接后自动识别 JustFloat / FireWater / 文字"));
        return;
    }

    // ---- 2. 取出每个可见通道的数据，同时找出纵轴范围 ----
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
        const ChannelStore::Channel &channel = m_store->channel(c);
        if (!channel.visible)
            continue;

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

    if (yMin > yMax) {  // 没有可见通道，或者全是 NaN
        yMin = -1.0f;
        yMax = 1.0f;
    }
    if (yMax - yMin < 1e-9f) {  // 一条水平直线：上下各留一点
        yMin -= 1.0f;
        yMax += 1.0f;
    }
    const float padding = (yMax - yMin) * 0.05f;
    yMin -= padding;
    yMax += padding;

    auto mapX = [&](double index) { return plot.left() + index * plot.width() / double(count - 1); };
    auto mapY = [&](float v) { return plot.bottom() - double(v - yMin) * plot.height() / double(yMax - yMin); };

    // ---- 3. 网格和刻度 ----
    painter.setPen(QPen(kGrid, 0));
    painter.drawRect(plot);

    const double yStep = niceStep(yMax - yMin, 5);
    for (double y = std::ceil(yMin / yStep) * yStep; y <= yMax; y += yStep) {
        const double py = mapY(float(y));
        painter.setPen(QPen(kGrid, 0));
        painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py));
        painter.setPen(kAxisText);
        painter.drawText(QRectF(0, py - 8, kMarginLeft - 8, 16), Qt::AlignRight | Qt::AlignVCenter,
                         QString::number(std::abs(y) < yStep * 1e-6 ? 0.0 : y, 'g', 5));
    }

    const double xStep = niceStep(double(count), 6);
    for (double x = std::ceil(firstFrameNumber / xStep) * xStep; x < firstFrameNumber + count; x += xStep) {
        const double px = mapX(x - firstFrameNumber);
        painter.setPen(QPen(kGrid, 0));
        painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()));
        painter.setPen(kAxisText);
        painter.drawText(QRectF(px - 50, plot.bottom() + 4, 100, 16), Qt::AlignHCenter | Qt::AlignTop,
                         QString::number(qint64(x)));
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
            const QPointF point(px, mapY(v));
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

    // ---- 5. 右上角：刷新率和点数；左上角：暂停提示 ----
    painter.setPen(kAxisText);
    painter.drawText(QRectF(plot.left(), 2, plot.width(), kMarginTop - 4), Qt::AlignRight | Qt::AlignVCenter,
                     tr("%1 FPS · %2 点 × %3 通道").arg(m_fps).arg(count).arg(traces.size()));
    if (m_paused) {
        painter.setPen(kPausedText);
        painter.drawText(QRectF(plot.left(), 2, plot.width(), kMarginTop - 4), Qt::AlignLeft | Qt::AlignVCenter,
                         tr("已暂停"));
    }
}
