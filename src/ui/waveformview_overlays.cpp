// WaveformView 叠在曲线上的东西：测量游标、自动测量和它的浮动面板、触发电平、参考波形、鼠标悬停读数。
// 从 waveformview.cpp 分出来(那边是取数据、画曲线、鼠标操作)，免得一个文件两千行
#include "ui/smoothing.h"
#include "ui/waveformview.h"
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

QStringList WaveformView::measurementFieldKeys()
{
    static const QStringList keys{QStringLiteral("peakToPeak"), QStringLiteral("max"), QStringLiteral("min"),
                                  QStringLiteral("mean"), QStringLiteral("rms"), QStringLiteral("frequency"),
                                  QStringLiteral("duty"), QStringLiteral("integral"), QStringLiteral("absoluteIntegral"),
                                  QStringLiteral("stddev"), QStringLiteral("absolutePeak"), QStringLiteral("riseTime"),
                                  QStringLiteral("fallTime")};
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
    case 11: return tr("上升时间(10% ~ 90%)");
    case 12: return tr("下降时间(90% ~ 10%)");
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
    ++m_measureRevision;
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
        const bool reference = row.channel < 0;
        const QString channelName = reference ? row.label : m_store->channel(row.channel).name;
        const QString channelUnit = reference ? row.unit : m_store->channel(row.channel).unit;
        const auto &r = row.result;
        QJsonObject values, units;
        for (const auto &field : key.fields) {
            double value = std::numeric_limits<double>::quiet_NaN();
            QString unit = channelUnit;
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
            else if (field == "riseTime" || field == "fallTime") {
                const double frames = field == "riseTime" ? r.riseFrames : r.fallFrames;
                value = dt > 0 ? frames * dt : frames;
                unit = dt > 0 ? QStringLiteral("s") : tr("帧");
            }
            else if (field == "integral" || field == "absoluteIntegral") {
                if (r.integratedIntervals > 0) value = (field == "integral" ? r.integralFrames : r.absoluteIntegralFrames) * (dt > 0 ? dt : 1.0);
                if (!unit.isEmpty()) unit += QChar(0x00b7);
                unit += dt > 0 ? QStringLiteral("s") : tr("帧");
            }
            values.insert(field, r.count > 0 && std::isfinite(value) ? QJsonValue(value) : QJsonValue());
            units.insert(field, unit);
        }
        QJsonObject entry{{"index", row.channel}, {"name", channelName}, {"validSamples", r.count}, {"values", values}, {"units", units}};
        if (reference)
            entry.insert(QStringLiteral("reference"), true);
        channels.append(entry);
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
    const QFontMetricsF metrics(fixedFont());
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
    if ((m_window->cursorsShown() || m_yCursorsShown) && m_cursorPanel.rect.contains(pos)) return &m_cursorPanel;
    return nullptr;
}

QRectF WaveformView::drawPanel(QPainter &painter, FloatingPanel &panel, const QString &title, const QSizeF &bodySize)
{
    const QFontMetricsF metrics(painter.font());
    const double barHeight = metrics.height() + 8;
    const QRectF bounds = panelBounds();
    double compactWidth = metrics.horizontalAdvance(&panel == &m_cursorPanel
                                                             ? tr("游标 A/B · Δt -99999.999 ms") : tr("自动测量 · 12 项")) + 30;
    if (panel.collapsed && &panel == &m_cursorPanel && m_yCursorsShown)
        compactWidth = std::max(compactWidth, metrics.horizontalAdvance(title) + 34);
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

void WaveformView::drawYCursors(QPainter &painter)
{
    const QRectF plot = plotRect();
    const QFontMetricsF metrics(painter.font());
    const double h = std::min(plot.height(), metrics.height() + 4);
    const double w = metrics.horizontalAdvance(QStringLiteral("YB↑")) + 8;
    const double x = std::max(plot.left(), std::min(m_yAxisRight + 4, plot.right() - 2 * w - 4));
    for (int i = 0; i < 2; ++i) {
        const double y = yOfValue(m_yCursors[i]);
        QColor color = measureCursor();
        if (i != m_activeYCursor)
            color.setAlphaF(color.alphaF() * 0.5f);
        QString label = i == 0 ? QStringLiteral("YA") : QStringLiteral("YB");
        if (y < plot.top())
            label += QStringLiteral("↑");
        else if (y > plot.bottom())
            label += QStringLiteral("↓");
        else {
            painter.setPen(QPen(color, 0));
            painter.drawLine(QPointF(x, y), QPointF(plot.right(), y));
        }
        // 标签错开，数值相同或超出量程时仍能分别拖回。
        const QRectF tag(x + i * (w + 4), qBound(plot.top(), y - h / 2, plot.bottom() - h), w, h);
        m_yCursorTags[i] = tag;
        painter.setPen(Qt::NoPen);
        painter.setBrush(background(this));
        painter.drawRoundedRect(tag, 3, 3);
        painter.setBrush(color);
        painter.drawRoundedRect(tag, 3, 3);
        painter.setPen(background(this));
        painter.drawText(tag, Qt::AlignCenter, label);
    }
}

// 时间和纵轴游标共用读数面板。
void WaveformView::drawCursors(QPainter &painter, const TimeWindow::Range &range, const QList<int> &channels)
{
    const QRectF plot = plotRect();
    const QFontMetricsF metrics(painter.font());
    const qint64 frames[2] = {m_window->cursorFrame(TimeWindow::CursorA), m_window->cursorFrame(TimeWindow::CursorB)};
    const qint64 lastFrame = range.firstFrameNumber + range.count - 1;
    const QString names[2] = {QStringLiteral("A"), QStringLiteral("B")};

    const bool showTime = m_window->cursorsShown();
    if (m_yCursorsShown)
        drawYCursors(painter);

    // 竖线：在画面里才画。最后点过的那条颜色实一点，另一条淡一点，← / → 挪的是实的那条。
    // 都画实线：鼠标十字线是虚线，两种线一眼分得开
    for (int i = 0; showTime && i < 2; ++i) {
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

    QString title;
    if (m_cursorPanel.collapsed) {
        if (showTime) {
            const double delta = double(frames[1] - frames[0]);
            const double elapsed = m_window->timeOfFrame(frames[1]) - m_window->timeOfFrame(frames[0]);
            title = m_window->hasFrameInterval()
                ? tr("游标 A/B · Δt %1").arg(FrameTime::format(elapsed, m_window->secondsOfFrame(1)))
                : tr("游标 A/B · Δ %1 帧").arg(QString::number(delta, 'g', 7));
        }
        if (m_yCursorsShown) {
            if (showTime)
                title += QStringLiteral(" · ");
            title += QStringLiteral("ΔY ") + formatDelta(m_yCursors[0], m_yCursors[1]);
        }
        drawPanel(painter, m_cursorPanel, title, QSizeF());
        return;
    }

    // 表格：第一行是表头，第二行帧号，下面每个通道一行。游标在画面外时表头加个箭头，告诉用户它在哪边
    auto header = [&](int i) {
        if (!showTime)
            return names[i];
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
    if (m_yCursorsShown) {
        const auto [a, b] = m_yCursors;
        rows.push_back({QColor(), {tr("纵轴"), formatValue(a), formatValue(b), formatDelta(a, b)}});
    }
    if (showTime) {
        rows.push_back({QColor(), {tr("帧"), QString::number(frames[0]), QString::number(frames[1]),
                                   formatDelta(double(frames[0]), double(frames[1]))}});
        if (m_window->hasFrameInterval()) {
            // 设了 Δt：再加时间一行；B − A 那一格是两处相隔多久，再加一行换算成频率(量一个周期就知道多少 Hz)
            const double dt = m_window->secondsOfFrame(1.0);
            const double ta = m_window->timeOfFrame(double(frames[0]));
            const double tb = m_window->timeOfFrame(double(frames[1]));
            rows.push_back({QColor(), {tr("时间"), FrameTime::format(ta, dt), FrameTime::format(tb, dt),
                                       FrameTime::format(tb - ta, dt)}});
            if (tb != ta) {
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
        // 参考波形在 A、B 两处的值(画在图上的那几路)
        if (!m_reference.isEmpty()) {
            for (const auto &[r, color] : referencePicks(channels)) {
                const double a = referenceValueAt(r, double(frames[0]));
                const double b = referenceValueAt(r, double(frames[1]));
                rows.push_back({color, {QStringLiteral("REF · ") + m_reference.names.value(r), formatValue(a), formatValue(b),
                                        formatDelta(a, b)}});
            }
        }
    }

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
    ++m_referenceRevision;
    invalidateMeasurements();
    requestVisualFrame();
}

void WaveformView::clearReference()
{
    m_reference = Reference();
    ++m_referenceRevision;
    invalidateMeasurements();
    requestVisualFrame();
}

void WaveformView::alignReferenceToView()
{
    m_reference.anchor = displayedRange().firstFrameNumber;
    ++m_referenceRevision;
    invalidateMeasurements();
    requestVisualFrame();
}

QList<QPair<int, QColor>> WaveformView::referencePicks(const QList<int> &channels) const
{
    // 参考的哪几个通道：跟这个图上的通道同名的用那个通道的颜色；一个都对不上就全要，用灰色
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
    return picked;
}

double WaveformView::referenceValueAt(int r, double frame) const
{
    if (r < 0 || size_t(r) >= m_reference.data.size())
        return kNaN;
    const double windowDt = m_window->frameIntervalUs();
    const double scale = windowDt > 0.0 && m_reference.intervalUs > 0.0 ? windowDt / m_reference.intervalUs : 1.0;
    const double index = (frame - double(m_reference.anchor)) * scale;
    const std::vector<float> &samples = m_reference.data[size_t(r)];
    if (!(index >= 0.0) || index > double(samples.size()) - 1.0)
        return kNaN;
    const size_t k = size_t(index);
    const double t = index - double(k);
    if (t <= 1e-9 || k + 1 >= samples.size())
        return double(samples[k]);
    return double(samples[k]) * (1.0 - t) + double(samples[k + 1]) * t;
}

const std::vector<WaveformView::ReferenceTrace> &WaveformView::referenceTraces(const TimeWindow::Range &range,
                                                                                const QList<int> &channels) const
{
    if (m_reference.isEmpty() || range.count < 2) {
        m_refCache.clear();
        m_refCacheValid = false;
        return m_refCache;
    }
    const QRectF plot = plotRect();
    const QList<QPair<int, QColor>> picked = referencePicks(channels);
    const double windowDt = m_window->frameIntervalUs();
    const double dpr = devicePixelRatioF();

    RefCacheKey key;
    key.revision = m_referenceRevision;
    key.viewFirst = range.viewFirst();
    key.span = range.span();
    key.fraction = range.fraction;
    key.plotLeft = plot.left();
    key.plotWidth = plot.width();
    key.dpr = dpr;
    key.windowDt = windowDt;
    key.picks.reserve(picked.size());
    for (const auto &[index, color] : picked)
        key.picks.append({index, color.rgba()});
    if (m_refCacheValid && m_refCacheKey == key)
        return m_refCache;

    m_refCache.clear();
    m_refCache.reserve(size_t(picked.size()));

    // 现在的第 frame 帧对应参考的第几帧(带小数)：两边都有 Δt 而且不一样时按时间换算
    const double scale = windowDt > 0.0 && m_reference.intervalUs > 0.0 ? windowDt / m_reference.intervalUs : 1.0;
    auto referenceIndex = [&](double frame) { return (frame - double(m_reference.anchor)) * scale; };
    const double firstFrame = double(range.viewFirst()) - range.fraction;  // 画面最左边(不够一屏时左边空着)
    const double framesPerPixel = double(range.span() - 1) / plot.width();
    const double referencePerPixel = framesPerPixel * scale / dpr;
    const double denseOrigin = std::round((plot.left() - firstFrame / framesPerPixel) * dpr) / dpr;
    const qsizetype total = m_reference.frames();

    for (const auto &[index, color] : picked) {
        const std::vector<float> &samples = m_reference.data[size_t(index)];
        ReferenceTrace trace;
        trace.color = color;
        if (referencePerPixel <= 2.0) {
            // 点不多：每个点一个，连成线
            const qsizetype from = qMax<qsizetype>(0, qsizetype(std::floor(referenceIndex(firstFrame))) - 1);
            const qsizetype to = qMin<qsizetype>(total - 1, qsizetype(std::ceil(referenceIndex(firstFrame + double(range.span())))) + 1);
            trace.points.reserve(int(qMax<qsizetype>(0, to - from + 1)));
            for (qsizetype k = from; k <= to; ++k) {
                const double frame = double(k) / scale + double(m_reference.anchor);
                trace.points.append(QPointF(plot.left() + (frame - firstFrame) / framesPerPixel, double(samples[size_t(k)])));
            }
        } else {
            const qsizetype from = qMax<qsizetype>(0, qsizetype(std::floor(referenceIndex(firstFrame))) - 1);
            const qsizetype to = qMin<qsizetype>(total - 1, qsizetype(std::ceil(referenceIndex(firstFrame + double(range.span())))) + 1);
            const auto envelope = Binning::orderedEnvelope(samples, from, to - from + 1, from, referencePerPixel);
            trace.points.reserve(int(envelope.size()));
            for (const auto &point : envelope) {
                const double frame = double(from + point.offset) / scale + double(m_reference.anchor);
                trace.points.append(QPointF(denseOrigin + frame / framesPerPixel, double(point.value)));
            }
        }
        m_refCache.push_back(std::move(trace));
    }
    m_refCacheKey = std::move(key);
    m_refCacheValid = true;
    return m_refCache;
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
        const double x = xOfFrame(range, marker);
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
    key.reference = m_reference.isEmpty() ? 0 : m_referenceRevision;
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
    ++m_measureRevision;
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
        // 参考波形也量(同一段帧、同样的纵轴范围)：按现在的帧号取参考在那个位置的值，周期、上升时间都是现在的帧
        std::vector<MeasureRow> templates;
        for (int channel : key.channels)
            templates.push_back({channel, {}, {}, {}, {}});
        if (!m_reference.isEmpty() && key.to >= key.from) {
            for (const auto &[r, color] : referencePicks(key.channels)) {
                inputs.emplace_back();
                auto &samples = inputs.back();
                samples.reserve(size_t(key.to - key.from + 1));
                for (qint64 frame = key.from; frame <= key.to; ++frame)
                    samples.push_back(float(referenceValueAt(r, double(frame))));
                templates.push_back({-1 - r, {}, QStringLiteral("REF · ") + m_reference.names.value(r), color,
                                     m_reference.units.value(r)});
            }
        }
        auto calculate = [key, inputs = std::move(inputs), templates = std::move(templates)]() mutable {
            Measurement result;
            result.key = key;
            const bool extended = key.fields.contains(QStringLiteral("integral"))
                || key.fields.contains(QStringLiteral("absoluteIntegral")) || key.fields.contains(QStringLiteral("stddev"));
            for (size_t i = 0; i < inputs.size(); ++i) {
                auto &samples = inputs[i];
                // 留下 NaN 占位，不压缩时间，积分与周期仍按原始帧号计算。
                for (float &value : samples)
                    if (!std::isfinite(value) || value < key.low || value > key.high) value = kNaN;
                MeasureRow row = templates[i];
                row.result = Measure::compute(samples, extended);
                result.rows.push_back(std::move(row));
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
    constexpr int kColumns = 14;
    struct Row
    {
        QColor color;
        QString cells[kColumns];
    };
    std::vector<Row> rows;
    rows.push_back({QColor(), {betweenCursors ? tr("测量 A ~ B") : tr("测量"), tr("峰峰值"), tr("最大"), tr("最小"),
                               tr("平均"), tr("有效值"), timed ? tr("频率") : tr("周期"), tr("占空比"),
                               tr("积分"), tr("绝对积分"), tr("标准差"), tr("绝对峰值"), tr("上升时间"),
                               tr("下降时间")}});
    double integralUnitWidth = 0.0;
    const QFontMetricsF metrics(painter.font());
    for (const MeasureRow &measured : m_measureRows) {
        if (measured.channel >= m_store->count())
            continue;
        const bool reference = measured.channel < 0;
        const Measure::Result &r = measured.result;
        Row row;
        row.color = reference ? measured.color : m_store->channel(measured.channel).color;
        row.cells[0] = reference ? measured.label : m_store->channel(measured.channel).name;
        const QString none = QStringLiteral("—");
        QString unit = reference ? measured.unit : m_store->channel(measured.channel).unit;
        if (!unit.isEmpty()) unit += QChar(0x00b7);
        unit += timed ? QStringLiteral("s") : tr("帧");
        integralUnitWidth = std::max(integralUnitWidth, metrics.horizontalAdvance(QLatin1Char(' ') + unit));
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
            // 设了 Δt 按时间(自动选 µs / ms / s)，没设按帧
            auto edge = [&](double frames) {
                if (!std::isfinite(frames))
                    return none;
                return timed ? FrameTime::format(m_window->secondsOfFrame(frames), m_window->secondsOfFrame(0.1))
                             : tr("%1 帧").arg(number(frames));
            };
            row.cells[12] = edge(r.riseFrames);
            row.cells[13] = edge(r.fallFrames);
        }
        rows.push_back(row);
    }
    if (channels.size() > kMaxListedChannels) {
        Row more;
        more.cells[0] = tr("…共 %1 个").arg(channels.size());
        rows.push_back(more);
    }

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
    for (int col : {12, 13}) widths[col] = std::max(widths[col], numberWidth + metrics.horizontalAdvance(tr(" 帧")));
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
                          ? tr("%1 · 第 %2 帧").arg(FrameTime::format(m_window->timeOfFrame(double(frame)),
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
