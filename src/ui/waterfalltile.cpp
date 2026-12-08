#include "ui/waterfalltile.h"
#include "ui/latestcomputation.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "analysis/spectrum.h"
#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/helptext.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

using namespace PlotStyle;

namespace {
constexpr int kIntervalMs = 50;      // 多久算一行
constexpr double kFloorDb = -200.0;  // 幅值是 0 时算多少 dB(log 0 是负无穷)
const int kPointChoices[] = {256, 512, 1024, 2048, 4096, 8192};
} // namespace

// ---------- 绘图区 ----------

WaterfallView::WaterfallView(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(120, 80);
}

void WaterfallView::addRow(Row row)
{
    if (std::isnan(row.maxDb)) {
        float m = -std::numeric_limits<float>::infinity();
        for (float db : row.decibels)
            m = std::max(m, db);
        row.maxDb = m;
    }
    m_rows.push_front(std::move(row));
    while (m_rows.size() > size_t(kMaxRows))
        m_rows.pop_back();
    if (m_pendingShifts >= 0)
        ++m_pendingShifts;
    update();
}

void WaterfallView::clear()
{
    m_rows.clear();
    m_image = QImage();
    m_pendingShifts = -1;
    update();
}

QRectF WaterfallView::plotRect() const
{
    return QRectF(rect()).adjusted(kMarginLeft, kMarginTop, -kMarginRight, -kMarginBottom);
}

QColor WaterfallView::colorOf(double ratio) const
{
    static const QString keys[] = {QStringLiteral("waterfall0"), QStringLiteral("waterfall1"),
                                   QStringLiteral("waterfall2"), QStringLiteral("waterfall3"),
                                   QStringLiteral("waterfall4")};
    ratio = std::clamp(ratio, 0.0, 1.0) * 4.0;
    const int low = std::min(3, int(ratio));
    const double t = ratio - low;
    const QColor a = Theme::color(keys[low]);
    const QColor b = Theme::color(keys[low + 1]);
    return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                            float(a.blueF() + (b.blueF() - a.blueF()) * t));
}

void WaterfallView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), background());
    painter.setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const QRectF plot = plotRect();
    if (plot.width() < 20 || plot.height() < 20)
        return;
    if (m_rows.empty()) {
        painter.setPen(axisText());
        painter.drawText(rect(), Qt::AlignCenter, m_hint.isEmpty() ? tr("等待数据…") : m_hint);
        return;
    }

    // 颜色范围：看得见的这些行里最强的那个点是最亮的颜色，往下 m_rangeDb 是最暗的
    const int visible = std::min<int>(int(m_rows.size()), int(plot.height()) / kRowPixels + 1);
    float top = -std::numeric_limits<float>::infinity();
    for (int r = 0; r < visible; ++r)
        top = std::max(top, m_rows[size_t(r)].maxDb);
    const double bottom = double(top) - m_rangeDb;
    const double invRange = m_rangeDb > 0.0 ? 255.0 / m_rangeDb : 0.0;

    // 仅在主题渐变色变化时重算 256 级颜色表
    static const QString stopKeys[5] = {QStringLiteral("waterfall0"), QStringLiteral("waterfall1"),
                                        QStringLiteral("waterfall2"), QStringLiteral("waterfall3"),
                                        QStringLiteral("waterfall4")};
    std::array<QRgb, 5> stops{};
    for (int i = 0; i < 5; ++i)
        stops[size_t(i)] = Theme::color(stopKeys[i]).rgb();
    const bool lutChanged = !m_lutValid || stops != m_lutStops;
    if (lutChanged) {
        m_lutStops = stops;
        m_lutValid = true;
        for (int i = 0; i < 256; ++i)
            m_lut[size_t(i)] = colorOf(i / 255.0).rgb();
    }

    const Row &newest = m_rows.front();
    const int bins = int(newest.decibels.size());
    const QRgb bgRgb = background().rgb();
    auto fillRow = [&](int r) {
        const Row &row = m_rows[size_t(r)];
        auto *line = reinterpret_cast<QRgb *>(m_image.scanLine(r));
        const int count = std::min<int>(bins, int(row.decibels.size()));
        for (int k = 0; k < count; ++k) {
            const double scaled = (double(row.decibels[size_t(k)]) - bottom) * invRange;
            line[k] = m_lut[size_t(std::clamp(int(scaled), 0, 255))];
        }
        if (count < bins)
            std::fill_n(line + count, bins - count, bgRgb);
    };

    const bool cacheCompatible = !lutChanged && bins > 0 && !m_image.isNull()
                                 && m_image.width() == bins && m_image.height() == visible
                                 && top == m_cachedTop && m_rangeDb == m_cachedRangeDb;
    if (cacheCompatible && m_pendingShifts == 0) {
        // 悬停或十字线重绘：直接复用缓存图像
    } else if (cacheCompatible && m_pendingShifts > 0 && m_pendingShifts < visible) {
        for (int r = visible - 1; r >= m_pendingShifts; --r) {
            const auto *src = reinterpret_cast<const QRgb *>(m_image.constScanLine(r - m_pendingShifts));
            auto *dst = reinterpret_cast<QRgb *>(m_image.scanLine(r));
            std::copy_n(src, bins, dst);
        }
        for (int r = 0; r < m_pendingShifts; ++r)
            fillRow(r);
    } else if (bins > 0) {
        if (m_image.isNull() || m_image.width() != bins || m_image.height() != visible
            || m_image.format() != QImage::Format_RGB32) {
            m_image = QImage(bins, visible, QImage::Format_RGB32);
        }
        for (int r = 0; r < visible; ++r)
            fillRow(r);
    } else {
        m_image = QImage();
    }
    m_pendingShifts = 0;
    m_cachedTop = top;
    m_cachedRangeDb = m_rangeDb;

    if (!m_image.isNull())
        painter.drawImage(QRectF(plot.left(), plot.top(), plot.width(), double(visible * kRowPixels)), m_image);

    // 横轴：频率
    const double maxHz = newest.binHz * double(std::max(1, bins - 1));
    painter.setPen(QPen(grid(), 0));
    painter.drawRect(plot);
    const double step = niceStep(maxHz, qBound(2, int(plot.width() / 90), 8));
    for (double f = 0.0; f <= maxHz + step * 1e-9; f += step) {
        const double x = plot.left() + f / maxHz * plot.width();
        QString label = QString::number(f, 'g', 6);
        if (f + step > maxHz)
            label += QStringLiteral(" Hz");
        drawXLabel(painter, x, plot.bottom() + 4, label, 0, width());
    }

    // 纵轴：多久以前(按每行算的时间，最上面是最新的)
    const double spanSeconds = double(newest.msecs - m_rows[size_t(visible - 1)].msecs) / 1000.0;
    if (spanSeconds > 0.0) {
        const double tStep = niceStep(spanSeconds, qBound(2, int(plot.height() / 50), 6));
        int r = 0;
        for (double t = tStep; t <= spanSeconds; t += tStep) {
            while (r < visible - 1 && double(newest.msecs - m_rows[size_t(r)].msecs) / 1000.0 < t)
                ++r;
            const double y = plot.top() + r * kRowPixels;
            painter.setPen(QPen(grid(), 0, Qt::DotLine));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            drawYLabel(painter, plot, y, QStringLiteral("-%1 s").arg(QString::number(t, 'g', 4)), QRectF());
        }
    }

    const QFontMetricsF metrics(painter.font());
    if (!m_info.isEmpty()) {
        const double w = metrics.horizontalAdvance(m_info) + 12;
        const QRectF box(plot.right() - 6 - w, plot.top() + 6, w, metrics.height() + 4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(axisText());
        painter.drawText(box, Qt::AlignCenter, m_info);
    }

    // 鼠标悬停：那里的频率、多少 dB、多久以前
    if (plot.contains(m_hover)) {
        const int r = int((m_hover.y() - plot.top()) / kRowPixels);
        const int k = int(std::lround((m_hover.x() - plot.left()) / plot.width() * double(bins - 1)));
        if (r >= 0 && r < visible && k >= 0 && k < int(m_rows[size_t(r)].decibels.size())) {
            const Row &row = m_rows[size_t(r)];
            const QString text = tr("%1 Hz  %2 dB  %3 s 前")
                                     .arg(QString::number(double(k) * row.binHz, 'f', row.binHz < 1.0 ? 2 : 1))
                                     .arg(double(row.decibels[size_t(k)]), 0, 'f', 1)
                                     .arg(double(newest.msecs - row.msecs) / 1000.0, 0, 'f', 2);
            painter.setPen(QPen(crosshair(), 0, Qt::DashLine));
            painter.drawLine(QPointF(m_hover.x(), plot.top()), QPointF(m_hover.x(), plot.bottom()));
            const double w = metrics.horizontalAdvance(text) + 12;
            QRectF box(m_hover.x() + 10, m_hover.y() + 10, w, metrics.height() + 4);
            if (box.right() > plot.right())
                box.moveRight(m_hover.x() - 10);
            if (box.bottom() > plot.bottom())
                box.moveBottom(m_hover.y() - 10);
            painter.setPen(Qt::NoPen);
            painter.setBrush(overlayBackground());
            painter.drawRoundedRect(box, 4, 4);
            painter.setPen(legendText());
            painter.drawText(box, Qt::AlignCenter, text);
        }
    }
}

void WaterfallView::mouseMoveEvent(QMouseEvent *event)
{
    m_hover = event->position();
    update();
}

void WaterfallView::leaveEvent(QEvent *event)
{
    m_hover = QPointF(-1, -1);
    update();
    QWidget::leaveEvent(event);
}

// ---------- 控件 ----------

WaterfallTile::WaterfallTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                             QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_window(window)
    , m_meter(meter)
    , m_view(new WaterfallView(this))
{
    m_clock.start();
    m_analysis = new LatestComputation<Analysis>(this, [this](Analysis result) {
        if (!m_window->isPaused() && !result.row.decibels.empty()) {
            m_completedTotal = result.total;
            m_view->addRow(std::move(result.row));
        }
    });
    connect(m_window, &TimeWindow::changed, this, [this] {
        if (m_window->isPaused() && m_analysis->isRunning()) {
            m_analysis->invalidate();
            m_lastTotal = m_completedTotal;
        }
    });
    enableSettings();
    setContent(m_view);
    m_view->setToolTip(tr("一行是一次频谱，最新的在最上面往下流，越亮越强。可右键「设置…」选择通道、点数、颜色范围"));

    m_timer = new QTimer(this);
    m_timer->setInterval(kIntervalMs);
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            captureRow();
    });
    // 数据清空了 / 换了数据源：以前的行跟现在的数据对不上了
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        if (m_store->totalFrames() == 0) {
            m_analysis->invalidate();
            m_view->clear();
            m_lastTotal = m_completedTotal = -1;
        }
        refreshInfo();
    });
    refreshInfo();
}

void WaterfallTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    if (m_timer)
        m_timer->start();
}

void WaterfallTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

double WaterfallTile::sampleRate() const
{
    if (m_manualRate > 0.0)
        return m_manualRate;
    if (m_window->hasFrameInterval())
        return 1e6 / m_window->frameIntervalUs();
    return m_meter ? m_meter->rate() : 0.0;
}

bool WaterfallTile::captureRow()
{
    // 暂停了就不往下流(跟波形一起停)，方便细看
    if (m_window->isPaused() || m_channel < 0 || m_channel >= m_store->count())
        return false;
    const qint64 total = m_store->totalFrames();
    if (total == m_lastTotal)
        return false;  // 没新数据
    const double rate = sampleRate();
    if (!(rate > 0.0)) {
        m_view->setHint(tr("正在测量采样率…\n也可以右键「设置…」手动填"));
        return false;
    }
    const qsizetype buffered = m_store->bufferedFrames();
    const qsizetype count = std::min<qsizetype>(buffered, m_points);
    if (count < 64) {
        m_view->setHint(tr("数据太少"));
        return false;
    }
    std::vector<float> samples;
    samples.reserve(size_t(count));
    m_store->channel(m_channel).samples.forEach(buffered - count, count, [&](float v) { samples.push_back(v); });
    m_lastTotal = total;
    m_analysis->submit([samples = std::move(samples), rate, total, msecs = m_clock.elapsed()] {
        Analysis result;
        result.total = total;
        const auto spectrum = Spectrum::compute(samples, rate);
        if (spectrum.sampleCount == 0) return result;
        result.row.binHz = spectrum.binHz;
        result.row.msecs = msecs;
        result.row.decibels.reserve(spectrum.amplitude.size());
        float maxDb = -std::numeric_limits<float>::infinity();
        for (float a : spectrum.amplitude) {
            const float db = a > 0.0f ? float(20.0 * std::log10(double(a))) : float(kFloorDb);
            maxDb = std::max(maxDb, db);
            result.row.decibels.push_back(db);
        }
        result.row.maxDb = maxDb;
        return result;
    });
    return true;
}

void WaterfallTile::refreshInfo()
{
    const QString name = m_channel >= 0 && m_channel < m_store->count() ? m_store->channel(m_channel).name
                                                                        : QStringLiteral("CH%1").arg(m_channel);
    m_view->setInfo(tr("%1 · %2 点 · %3 dB").arg(name).arg(m_points).arg(m_rangeDb, 0, 'f', 0));
    m_view->setRange(m_rangeDb);
}

void WaterfallTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("清空"), this, [this] {
        m_analysis->invalidate();
        m_view->clear();
    });
}

void WaterfallTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("瀑布图设置"));

    auto *channel = new QComboBox(&dialog);
    const int count = qMax(m_store->count(), m_channel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        channel->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    channel->setCurrentIndex(qMax(0, channel->findData(m_channel)));

    auto *points = new QComboBox(&dialog);
    for (int choice : kPointChoices)
        points->addItem(tr("%1 点").arg(choice), choice);
    points->setCurrentIndex(qMax(0, points->findData(m_points)));
    points->setToolTip(tr("一次 FFT 用最近多少个点。越多频率分得越细，但反应越慢"));

    auto *range = new QDoubleSpinBox(&dialog);
    range->setRange(10.0, 160.0);
    range->setDecimals(0);
    range->setSingleStep(10.0);
    range->setSuffix(tr(" dB"));
    range->setValue(m_rangeDb);
    range->setToolTip(tr("最亮的颜色对应画面中最强的点，向下此 dB 数对应最暗的颜色。调大后较弱的谐波也可见"));

    auto *rate = new QDoubleSpinBox(&dialog);
    rate->setRange(0.0, 100e6);
    rate->setDecimals(2);
    rate->setSuffix(tr(" Hz"));
    rate->setSpecialValueText(tr("自动(优先使用 1/Δt，否则使用实测帧率)"));
    rate->setValue(m_manualRate);
    rate->setMinimumWidth(220);

    auto *note = new QLabel(tr("每 50 ms 对该通道最近的数据做一次 FFT 并绘制为一行，最新的在最上方。暂停时停止滚动"), &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("通道"), channel);
    form->addRow(tr("FFT 点数"), points);
    form->addRow(tr("颜色范围"), range);
    form->addRow(tr("采样率"), rate);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_analysis->invalidate();

    const int newChannel = channel->currentData().toInt();
    const int newPoints = points->currentData().toInt();
    if (newChannel != m_channel || newPoints != m_points || rate->value() != m_manualRate)
        m_view->clear();  // 换了通道、点数、采样率：老的行跟新的对不上
    m_channel = newChannel;
    m_points = newPoints;
    m_rangeDb = range->value();
    m_manualRate = rate->value();
    m_lastTotal = m_completedTotal = -1;
    refreshInfo();
}

// 保存：{"channel": 6, "points": 1024, "rangeDb": 60, "sampleRate": 0}
QJsonObject WaterfallTile::saveSettings() const
{
    return {{"channel", m_channel}, {"points", m_points}, {"rangeDb", m_rangeDb}, {"sampleRate", m_manualRate}};
}

void WaterfallTile::loadSettings(const QJsonObject &settings)
{
    m_analysis->invalidate();
    m_channel = qMax(0, settings.value("channel").toInt(0));
    m_points = settings.value("points").toInt(1024);
    if (std::find(std::begin(kPointChoices), std::end(kPointChoices), m_points) == std::end(kPointChoices))
        m_points = 1024;
    m_rangeDb = qBound(10.0, settings.value("rangeDb").toDouble(60.0), 160.0);
    m_manualRate = qMax(0.0, settings.value("sampleRate").toDouble(0.0));
    m_view->clear();
    m_lastTotal = m_completedTotal = -1;
    refreshInfo();
}

// 删了 / 插了一个 function 通道：看的通道编号跟着挪；正好是被删的那个就换成第 0 个
void WaterfallTile::channelRemoved(int index)
{
    m_analysis->invalidate();
    m_lastTotal = m_completedTotal = -1;
    m_channel = afterRemoval(m_channel, index, 0);
    refreshInfo();
}

void WaterfallTile::channelInserted(int index)
{
    m_analysis->invalidate();
    m_lastTotal = m_completedTotal = -1;
    m_channel = afterInsertion(m_channel, index);
    refreshInfo();
}
