#include "ui/xytile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSpinBox>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "analysis/axissmoother.h"
#include "data/channelstore.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {
constexpr int kTrailBuckets = 12;
constexpr double kZoomPerNotch = 1.25;
constexpr double kNotch = 120.0;
}

// 画布：只负责把最近 N 个 (X,Y) 点画出来，带一点余辉。
// 自动范围用 AxisSmoother 滑过去（和波形纵轴一样）；滚轮缩放、左键拖动平移、双击恢复自动。
class XYView : public QWidget
{
public:
    explicit XYView(ChannelStore *store, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_store(store)
    {
        setCursor(Qt::OpenHandCursor);
        m_paintClock.start();
    }

    int xChannel = 0;
    int yChannel = 1;
    int sampleCount = 2000;
    bool equalAspect = false;  // 默认各轴独立；量程相同（比如正弦/余弦）时独立画也还是圆

    void resetAutoRange()
    {
        m_autoRange = true;
        m_xSmoother.reset();
        m_ySmoother.reset();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), PlotStyle::background());

        const QRectF plot = plotRect();
        if (plot.isEmpty())
            return;

        const ChannelStore::Channel *xChannelInfo = channelInfo(xChannel);
        const ChannelStore::Channel *yChannelInfo = channelInfo(yChannel);
        const QString xName = channelName(xChannel);
        const QString yName = channelName(yChannel);
        const QString xUnit = xChannelInfo ? xChannelInfo->unit : QString();
        const QString yUnit = yChannelInfo ? yChannelInfo->unit : QString();

        std::vector<QPointF> points;
        double xMin = std::numeric_limits<double>::max();
        double xMax = std::numeric_limits<double>::lowest();
        double yMin = std::numeric_limits<double>::max();
        double yMax = std::numeric_limits<double>::lowest();

        if (xChannelInfo && yChannelInfo) {
            const qsizetype count = std::min({xChannelInfo->samples.size(),
                                              yChannelInfo->samples.size(),
                                              qsizetype(sampleCount)});
            const qsizetype xStart = xChannelInfo->samples.size() - count;
            const qsizetype yStart = yChannelInfo->samples.size() - count;
            points.reserve(size_t(count));
            for (qsizetype i = 0; i < count; ++i) {
                const float x = xChannelInfo->samples.at(xStart + i);
                const float y = yChannelInfo->samples.at(yStart + i);
                if (std::isfinite(x) && std::isfinite(y)) {
                    points.emplace_back(x, y);
                    xMin = std::min(xMin, double(x));
                    xMax = std::max(xMax, double(x));
                    yMin = std::min(yMin, double(y));
                    yMax = std::max(yMax, double(y));
                } else {
                    points.emplace_back(std::numeric_limits<double>::quiet_NaN(),
                                        std::numeric_limits<double>::quiet_NaN());
                }
            }
        }

        if (points.empty() || xMin > xMax || yMin > yMax) {
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        const qint64 elapsed = m_paintClock.isValid() ? m_paintClock.restart() : 16;
        const auto padRange = [](double low, double high, double *targetLow, double *targetHigh) {
            if (high - low < 1e-9) {
                low -= 0.5;
                high += 0.5;
            }
            const double padding = (high - low) * 0.08;
            *targetLow = low - padding;
            *targetHigh = high + padding;
        };

        if (m_autoRange) {
            if (equalAspect) {
                // 等比例：X/Y 各用自己数据的中心，但共用“最大跨度”。
                // 不能把两边的绝对范围并成 min/max——那样 X 是 400~550、Y 是 0~100 时会变成 0~600，
                // 数据全挤在角落里
                const double xCenter = (xMin + xMax) * 0.5;
                const double yCenter = (yMin + yMax) * 0.5;
                const double span = std::max(xMax - xMin, yMax - yMin);
                const double half = std::max(span * 0.5, 0.5) * 1.08;
                m_xSmoother.step(xCenter - half, xCenter + half, elapsed);
                m_ySmoother.step(yCenter - half, yCenter + half, elapsed);
                m_lowX = m_xSmoother.low();
                m_highX = m_xSmoother.high();
                m_lowY = m_ySmoother.low();
                m_highY = m_ySmoother.high();

                // 两个轴的平滑速度可能差一点；强制同宽，保证圆还是圆
                const double width = std::max(m_highX - m_lowX, m_highY - m_lowY);
                const double centerX = (m_lowX + m_highX) * 0.5;
                const double centerY = (m_lowY + m_highY) * 0.5;
                m_lowX = centerX - width * 0.5;
                m_highX = centerX + width * 0.5;
                m_lowY = centerY - width * 0.5;
                m_highY = centerY + width * 0.5;
            } else {
                double targetXLow = 0;
                double targetXHigh = 1;
                double targetYLow = 0;
                double targetYHigh = 1;
                padRange(xMin, xMax, &targetXLow, &targetXHigh);
                padRange(yMin, yMax, &targetYLow, &targetYHigh);
                m_xSmoother.step(targetXLow, targetXHigh, elapsed);
                m_ySmoother.step(targetYLow, targetYHigh, elapsed);
                m_lowX = m_xSmoother.low();
                m_highX = m_xSmoother.high();
                m_lowY = m_ySmoother.low();
                m_highY = m_ySmoother.high();
            }
        }

        if (!(m_highX > m_lowX) || !(m_highY > m_lowY))
            return;

        QFont font = painter.font();
        font.setPixelSize(qBound(8, int(height() * 0.035), 11));
        painter.setFont(font);

        auto mapX = [&](double value) {
            return plot.left() + (value - m_lowX) / (m_highX - m_lowX) * plot.width();
        };
        auto mapY = [&](double value) {
            return plot.bottom() - (value - m_lowY) / (m_highY - m_lowY) * plot.height();
        };

        const double stepX = PlotStyle::niceStep(m_highX - m_lowX, 5);
        const double stepY = PlotStyle::niceStep(m_highY - m_lowY, 5);

        // 网格 + 刻度数字
        const int maxTicks = 40;
        int tickCount = 0;
        for (double value = std::ceil(m_lowX / stepX) * stepX;
             value <= m_highX + stepX * 0.01 && tickCount < maxTicks; value += stepX, ++tickCount) {
            const double x = mapX(value);
            painter.setPen(QPen(PlotStyle::grid(), 1.0));
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            painter.setPen(PlotStyle::axisText());
            const QString label = QString::number(value, 'g', 4);
            painter.drawText(QRectF(x - 40, plot.bottom() + 3, 80, 16),
                             Qt::AlignHCenter | Qt::AlignTop, label);
        }
        tickCount = 0;
        for (double value = std::ceil(m_lowY / stepY) * stepY;
             value <= m_highY + stepY * 0.01 && tickCount < maxTicks; value += stepY, ++tickCount) {
            const double y = mapY(value);
            painter.setPen(QPen(PlotStyle::grid(), 1.0));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setPen(PlotStyle::axisText());
            const QString label = QString::number(value, 'g', 4);
            painter.drawText(QRectF(rect().left() + 6, y - 8, 42, 16),
                             Qt::AlignRight | Qt::AlignVCenter, label);
        }

        // 零轴稍微亮一点
        QColor zero = PlotStyle::axisText();
        zero.setAlpha(120);
        painter.setPen(QPen(zero, 1.2));
        if (m_lowX < 0 && m_highX > 0)
            painter.drawLine(QPointF(mapX(0), plot.top()), QPointF(mapX(0), plot.bottom()));
        if (m_lowY < 0 && m_highY > 0)
            painter.drawLine(QPointF(plot.left(), mapY(0)), QPointF(plot.right(), mapY(0)));

        // 轨迹余辉：按新旧分成几层，旧的点透明度低
        std::array<QPainterPath, kTrailBuckets> paths;
        for (size_t i = 1; i < points.size(); ++i) {
            const QPointF &previous = points[i - 1];
            const QPointF &current = points[i];
            if (!std::isfinite(previous.x()) || !std::isfinite(current.x()))
                continue;
            const int age = int(points.size() - 1 - i);
            const int bucket = std::min(kTrailBuckets - 1,
                                        age * kTrailBuckets / qMax(1, int(points.size())));
            paths[bucket].moveTo(mapX(previous.x()), mapY(previous.y()));
            paths[bucket].lineTo(mapX(current.x()), mapY(current.y()));
        }

        QColor trail = PlotStyle::manualText();
        for (int bucket = kTrailBuckets - 1; bucket >= 0; --bucket) {
            if (paths[bucket].isEmpty())
                continue;
            trail.setAlpha(30 + (kTrailBuckets - 1 - bucket) * 15);
            painter.setPen(QPen(trail, 1.8));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(paths[bucket]);
        }

        // 最新的点：加个小光点
        for (qsizetype i = qsizetype(points.size()) - 1; i >= 0; --i) {
            if (!std::isfinite(points[size_t(i)].x()))
                continue;
            const QPointF latest(mapX(points[size_t(i)].x()), mapY(points[size_t(i)].y()));
            QColor glow = PlotStyle::manualText();
            glow.setAlpha(60);
            painter.setPen(Qt::NoPen);
            painter.setBrush(glow);
            painter.drawEllipse(latest, 7, 7);
            glow.setAlpha(240);
            painter.setBrush(glow);
            painter.drawEllipse(latest, 3, 3);
            break;
        }

        drawLegend(painter, plot, xName, xUnit, yName, yUnit,
                   xChannelInfo ? xChannelInfo->color : PlotStyle::manualText(),
                   yChannelInfo ? yChannelInfo->color : PlotStyle::manualText());

        if (!m_autoRange)
            drawManualHint(painter, plot);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const int delta = event->angleDelta().y();
        if (delta == 0) {
            event->ignore();
            return;
        }
        const QRectF plot = plotRect();
        if (plot.isEmpty()) {
            event->ignore();
            return;
        }

        const double factor = std::pow(kZoomPerNotch, -double(delta) / kNotch);
        const double px = qBound(plot.left(), event->position().x(), plot.right());
        const double py = qBound(plot.top(), event->position().y(), plot.bottom());
        const double centerX = m_lowX + (px - plot.left()) / plot.width() * (m_highX - m_lowX);
        const double centerY = m_highY - (py - plot.top()) / plot.height() * (m_highY - m_lowY);

        m_lowX = centerX - (centerX - m_lowX) * factor;
        m_highX = centerX + (m_highX - centerX) * factor;
        m_lowY = centerY - (centerY - m_lowY) * factor;
        m_highY = centerY + (m_highY - centerY) * factor;
        m_autoRange = false;
        update();
        event->accept();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !plotRect().contains(event->position())) {
            QWidget::mousePressEvent(event);
            return;
        }
        m_panning = true;
        m_lastMouse = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_panning) {
            QWidget::mouseMoveEvent(event);
            return;
        }
        const QRectF plot = plotRect();
        if (plot.isEmpty())
            return;
        const QPointF delta = event->position() - m_lastMouse;
        m_lastMouse = event->position();
        const double scaleX = (m_highX - m_lowX) / plot.width();
        const double scaleY = (m_highY - m_lowY) / plot.height();
        m_lowX -= delta.x() * scaleX;
        m_highX -= delta.x() * scaleX;
        m_lowY += delta.y() * scaleY;
        m_highY += delta.y() * scaleY;
        m_autoRange = false;
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && m_panning) {
            m_panning = false;
            setCursor(Qt::OpenHandCursor);
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && plotRect().contains(event->position())) {
            m_autoRange = true;
            m_xSmoother.setCurrent(m_lowX, m_highX);
            m_ySmoother.setCurrent(m_lowY, m_highY);
            update();
            event->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(event);
    }

private:
    QRectF plotRect() const
    {
        const QRectF area = rect().adjusted(6, 6, -6, -6);
        if (area.width() < 100 || area.height() < 80)
            return {};
        QRectF plot(area.left() + 44, area.top() + 36,
                    area.width() - 44 - 8, area.height() - 36 - 26);
        if (plot.width() < 30 || plot.height() < 30)
            return {};
        if (equalAspect) {
            const double side = std::min(plot.width(), plot.height());
            plot = QRectF(plot.center().x() - side / 2, plot.center().y() - side / 2, side, side);
        }
        return plot;
    }

    const ChannelStore::Channel *channelInfo(int index) const
    {
        if (index < 0 || index >= m_store->count())
            return nullptr;
        return &m_store->channel(index);
    }

    QString channelName(int index) const
    {
        return index >= 0 && index < m_store->count() ? m_store->channel(index).name
                                                       : QStringLiteral("CH%1").arg(index);
    }

    void drawHint(QPainter &painter, const QString &text)
    {
        QFont font = painter.font();
        font.setPixelSize(qBound(9, int(height() * 0.04), 12));
        painter.setFont(font);
        const QRectF box(0, height() / 2.0 - 14, width(), 28);
        painter.setPen(Theme::color(QStringLiteral("mutedText")));
        painter.drawText(box, Qt::AlignCenter, text);
    }

    void drawManualHint(QPainter &painter, const QRectF &plot)
    {
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QString text = tr("手动范围 · 双击恢复自动");
        const QRectF box(plot.left() + 6, plot.top() + 6,
                         metrics.horizontalAdvance(text) + 12, metrics.height() + 6);
        painter.setPen(Qt::NoPen);
        painter.setBrush(PlotStyle::overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(PlotStyle::manualText());
        painter.drawText(box, Qt::AlignCenter, text);
    }

    void drawLegend(QPainter &painter, const QRectF &plot,
                    const QString &xName, const QString &xUnit,
                    const QString &yName, const QString &yUnit,
                    const QColor &xColor, const QColor &yColor)
    {
        if (plot.width() < 180 || plot.height() < 120)
            return;
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QString xText = QStringLiteral("X  %1%2").arg(xName,
                                                             xUnit.isEmpty() ? QString()
                                                                             : QStringLiteral(" [%1]").arg(xUnit));
        const QString yText = QStringLiteral("Y  %1%2").arg(yName,
                                                             yUnit.isEmpty() ? QString()
                                                                             : QStringLiteral(" [%1]").arg(yUnit));
        const double width = std::max(metrics.horizontalAdvance(xText),
                                      metrics.horizontalAdvance(yText)) + 14;
        const double height = metrics.height() * 2 + 8;
        const QRectF box(plot.left() + 6, rect().top() + 4, width, height);
        painter.setPen(Qt::NoPen);
        painter.setBrush(PlotStyle::overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(xColor);
        painter.drawText(QRectF(box.left() + 7, box.top() + 2, box.width() - 10, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, xText);
        painter.setPen(yColor);
        painter.drawText(QRectF(box.left() + 7, box.top() + 2 + metrics.height(), box.width() - 10,
                                metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, yText);
    }

    ChannelStore *m_store;
    bool m_autoRange = true;
    double m_lowX = 0.0;
    double m_highX = 1.0;
    double m_lowY = 0.0;
    double m_highY = 1.0;
    AxisSmoother m_xSmoother;
    AxisSmoother m_ySmoother;
    QElapsedTimer m_paintClock;
    bool m_panning = false;
    QPointF m_lastMouse;
};

XYTile::XYTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new XYView(store, this))
{
    enableSettings();
    setContent(m_view);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            m_view->update();
    });
    timer->start(16);
}

void XYTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("XY 散点设置"));

    const int maxChannel = qMax(m_view->xChannel, m_view->yChannel);
    const int count = qMax(qMax(m_store->count(), maxChannel + 1), 2);
    auto makeChannelBox = [this, count, &dialog](int current) {
        auto *box = new QComboBox(&dialog);
        for (int i = 0; i < count; ++i) {
            const QString name = i < m_store->count() ? m_store->channel(i).name
                                                       : QStringLiteral("CH%1").arg(i);
            box->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
        }
        box->setCurrentIndex(qBound(0, current, count - 1));
        return box;
    };
    auto *xBox = makeChannelBox(m_view->xChannel);
    auto *yBox = makeChannelBox(m_view->yChannel);

    auto *points = new QSpinBox(&dialog);
    points->setRange(100, 20000);
    points->setSingleStep(100);
    points->setValue(m_view->sampleCount);
    points->setSuffix(tr(" 点"));

    auto *equal = new QCheckBox(tr("等比例（X / Y 量程不同时不要勾，会留白）"), &dialog);
    equal->setChecked(m_view->equalAspect);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(tr("轨迹点数"), points);
    form->addRow(QString(), equal);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->xChannel = xBox->currentData().toInt();
    m_view->yChannel = yBox->currentData().toInt();
    m_view->sampleCount = points->value();
    m_view->equalAspect = equal->isChecked();
    m_view->resetAutoRange();
}

void XYTile::fillContextMenu(QMenu *menu)
{
    QAction *equal = menu->addAction(tr("等比例"));
    equal->setCheckable(true);
    equal->setChecked(m_view->equalAspect);
    equal->setToolTip(tr("X / Y 量程不同时关掉；量程相同（比如正弦 / 余弦）时勾上圆才是圆"));
    connect(equal, &QAction::toggled, this, [this](bool on) {
        m_view->equalAspect = on;
        m_view->resetAutoRange();
    });
}

QJsonObject XYTile::saveSettings() const
{
    return {{"x", m_view->xChannel},
            {"y", m_view->yChannel},
            {"points", m_view->sampleCount},
            {"equal", m_view->equalAspect},
            {"scaleMode", m_view->equalAspect ? QStringLiteral("equal") : QStringLiteral("separate")}};
}

void XYTile::loadSettings(const QJsonObject &settings)
{
    m_view->xChannel = qMax(0, settings.value("x").toInt(0));
    m_view->yChannel = qMax(0, settings.value("y").toInt(1));
    m_view->sampleCount = qBound(100, settings.value("points").toInt(2000), 20000);

    // 第一版所有 XY 控件默认 equal=true，老布局里多半只是默认值。
    // 有 scaleMode 的才是用户在新版本里手动选过的，按它；没有的旧布局迁移到独立坐标，
    // 免得 X/Y 量程差很多时一打开就左右一大片空白
    if (settings.contains(QStringLiteral("scaleMode")))
        m_view->equalAspect = settings.value(QStringLiteral("scaleMode")).toString() == QLatin1String("equal");
    else
        m_view->equalAspect = false;

    m_view->resetAutoRange();
}
