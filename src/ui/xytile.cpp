#include "ui/xytile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QLabel>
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
#include <functional>

#include "data/channelstore.h"
#include "ui/plotstyle.h"
#include "ui/smoothing.h"
#include "ui/theme.h"
#include "ui/helptext.h"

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
    std::function<qsizetype()> lag;  // 最新的多少帧不算(暂停时跟示波器停在同一刻)，控件设

    explicit XYView(ChannelStore *store, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_store(store)
    {
        setCursor(Qt::OpenHandCursor);
        m_paintClock.start();
        // 自动范围的平滑跟「设置」里的「纵轴平滑」总开关走(跟波形图、频谱图一样)
        auto followSetting = [this] {
            m_xSmoother.setEnabled(Smoothing::axis());
            m_ySmoother.setEnabled(Smoothing::axis());
        };
        followSetting();
        connect(Smoothing::notifier(), &Smoothing::Notifier::changed, this, followSetting);
    }

    int xChannel = 0;
    int yChannel = 1;
    int sampleCount = 2000;
    bool xAuto = true;
    bool yAuto = true;

    void resetAutoRange()
    {
        xAuto = true;
        yAuto = true;
        m_xSmoother.reset();
        m_ySmoother.reset();
        m_xZoom.stop();
        m_yZoom.stop();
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

        m_points.clear();
        double xMin = std::numeric_limits<double>::max();
        double xMax = std::numeric_limits<double>::lowest();
        double yMin = std::numeric_limits<double>::max();
        double yMax = std::numeric_limits<double>::lowest();

        if (xChannelInfo && yChannelInfo) {
            const qsizetype skip = lag ? lag() : 0;
            const qsizetype xEnd = qMax<qsizetype>(0, xChannelInfo->samples.size() - skip);
            const qsizetype yEnd = qMax<qsizetype>(0, yChannelInfo->samples.size() - skip);
            const qsizetype count = std::min({xEnd, yEnd, qsizetype(sampleCount)});
            const qsizetype xStart = xEnd - count;
            const qsizetype yStart = yEnd - count;
            m_points.reserve(size_t(count));
            for (qsizetype i = 0; i < count; ++i) {
                const float x = xChannelInfo->samples.at(xStart + i);
                const float y = yChannelInfo->samples.at(yStart + i);
                if (std::isfinite(x) && std::isfinite(y)) {
                    m_points.emplace_back(x, y);
                    xMin = std::min(xMin, double(x));
                    xMax = std::max(xMax, double(x));
                    yMin = std::min(yMin, double(y));
                    yMax = std::max(yMax, double(y));
                } else {
                    m_points.emplace_back(std::numeric_limits<double>::quiet_NaN(),
                                          std::numeric_limits<double>::quiet_NaN());
                }
            }
        }

        if (m_points.empty() || xMin > xMax || yMin > yMax) {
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

        bool animating = false;
        if (xAuto) {
            double targetLow = 0;
            double targetHigh = 1;
            padRange(xMin, xMax, &targetLow, &targetHigh);
            animating = m_xSmoother.step(targetLow, targetHigh, elapsed) || animating;
            m_lowX = m_xSmoother.low();
            m_highX = m_xSmoother.high();
        }
        if (yAuto) {
            double targetLow = 0;
            double targetHigh = 1;
            padRange(yMin, yMax, &targetLow, &targetHigh);
            animating = m_ySmoother.step(targetLow, targetHigh, elapsed) || animating;
            m_lowY = m_ySmoother.low();
            m_highY = m_ySmoother.high();
        }
        // 手动范围的滚轮缩放：往目标靠一步
        const double zoomElapsed = double(std::min<qint64>(elapsed, 50));
        if (!xAuto)
            animating = m_xZoom.step(m_lowX, m_highX, zoomElapsed) || animating;
        if (!yAuto)
            animating = m_yZoom.step(m_lowY, m_highY, zoomElapsed) || animating;
        m_animating = animating;

        if (!(m_highX > m_lowX) || !(m_highY > m_lowY))
            return;

        QFont font = painter.font();
        font.setPixelSize(qBound(8, int(height() * 0.035), 11));
        painter.setFont(font);

        const double xInvSpan = plot.width() / (m_highX - m_lowX);
        const double xOffset = plot.left() - m_lowX * xInvSpan;
        const double yInvSpan = plot.height() / (m_highY - m_lowY);
        const double yOffset = plot.bottom() + m_lowY * yInvSpan;
        auto mapX = [&](double value) { return value * xInvSpan + xOffset; };
        auto mapY = [&](double value) { return yOffset - value * yInvSpan; };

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

        // 轨迹余辉：按像素间距合并并保持同桶内折线连续
        std::array<QPainterPath, kTrailBuckets> paths;
        const size_t total = m_points.size();
        const int totalInt = qMax(1, int(total));
        QPointF lastScreen;
        bool lastValid = false;
        int prevBucket = -1;
        for (size_t i = 0; i < total; ++i) {
            const QPointF &pt = m_points[i];
            if (!std::isfinite(pt.x()) || !std::isfinite(pt.y())) {
                lastValid = false;
                prevBucket = -1;
                continue;
            }
            const QPointF curScreen(mapX(pt.x()), mapY(pt.y()));
            if (!lastValid) {
                lastScreen = curScreen;
                lastValid = true;
                prevBucket = -1;
                continue;
            }
            if (std::abs(curScreen.x() - lastScreen.x()) + std::abs(curScreen.y() - lastScreen.y()) < 0.5)
                continue;
            const int age = int(total - 1 - i);
            const int bucket = std::min(kTrailBuckets - 1, age * kTrailBuckets / totalInt);
            if (prevBucket != bucket) {
                paths[bucket].moveTo(lastScreen);
                prevBucket = bucket;
            }
            paths[bucket].lineTo(curScreen);
            lastScreen = curScreen;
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
        for (qsizetype i = qsizetype(total) - 1; i >= 0; --i) {
            if (!std::isfinite(m_points[size_t(i)].x()))
                continue;
            const QPointF latest(mapX(m_points[size_t(i)].x()), mapY(m_points[size_t(i)].y()));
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

        if (!xAuto || !yAuto)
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

        // 和波形控件一样：滚轮默认缩 X；鼠标在左侧纵轴刻度区、或按住 Alt/Ctrl 时缩 Y
        const bool onYAxis = event->position().x() < plot.left();
        const bool modifier = event->modifiers() & (Qt::AltModifier | Qt::ControlModifier);
        // 平滑缩放(ZoomSmoother)：滚一格只定目标，画的时候往目标靠；设置里关了纵轴平滑就一下到位
        const bool smooth = Smoothing::axis();
        if (onYAxis || modifier) {
            const double py = qBound(plot.top(), event->position().y(), plot.bottom());
            const double centerY = m_highY - (py - plot.top()) / plot.height() * (m_highY - m_lowY);
            if (m_yZoom.zoom(m_lowY, m_highY, centerY, factor)) {
                yAuto = false;
                if (!smooth) {
                    m_lowY = m_yZoom.targetLow();
                    m_highY = m_yZoom.targetHigh();
                    m_yZoom.stop();
                }
            }
        } else {
            const double px = qBound(plot.left(), event->position().x(), plot.right());
            const double centerX = m_lowX + (px - plot.left()) / plot.width() * (m_highX - m_lowX);
            if (m_xZoom.zoom(m_lowX, m_highX, centerX, factor)) {
                xAuto = false;
                if (!smooth) {
                    m_lowX = m_xZoom.targetLow();
                    m_highX = m_xZoom.targetHigh();
                    m_xZoom.stop();
                }
            }
        }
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
        m_xZoom.stop();  // 拖动平移直接跟手：停掉还没走完的缩放过渡
        m_yZoom.stop();
        const double scaleX = (m_highX - m_lowX) / plot.width();
        const double scaleY = (m_highY - m_lowY) / plot.height();
        m_lowX -= delta.x() * scaleX;
        m_highX -= delta.x() * scaleX;
        m_lowY += delta.y() * scaleY;
        m_highY += delta.y() * scaleY;
        xAuto = false;
        yAuto = false;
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
            xAuto = true;
            yAuto = true;
            m_xZoom.stop();
            m_yZoom.stop();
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
        const QRectF area = rect();
        if (area.width() < 100 || area.height() < 80)
            return {};
        QRectF plot(area.left(), area.top(), area.width() - 1, area.height() - 24);
        if (plot.width() < 30 || plot.height() < 30)
            return {};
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
        QString manual;
        if (!xAuto)
            manual += QStringLiteral("X");
        if (!yAuto)
            manual += QStringLiteral("Y");
        const QString text = tr("%1 手动 · 双击恢复自动").arg(manual);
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

public:
    bool needsContinuousUpdate() const
    {
        return m_animating || (!xAuto && m_xZoom.isActive()) || (!yAuto && m_yZoom.isActive());
    }

private:
    ChannelStore *m_store;
    double m_lowX = 0.0;
    double m_highX = 1.0;
    double m_lowY = 0.0;
    double m_highY = 1.0;
    AxisSmoother m_xSmoother;
    AxisSmoother m_ySmoother;
    ZoomSmoother m_xZoom;  // 滚轮缩放的平滑过渡
    ZoomSmoother m_yZoom;
    QElapsedTimer m_paintClock;
    bool m_panning = false;
    bool m_animating = false;
    QPointF m_lastMouse;
    std::vector<QPointF> m_points;
};

XYTile::XYTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new XYView(store, this))
{
    m_view->lag = [this] { return displayLag(); };
    enableSettings();
    setContent(m_view);

    m_timer = new QTimer(this);
    m_timer->setInterval(16);
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (!isVisible())
            return;
        // 画面最后一帧的编号：暂停时停在那一刻，新数据进来不变就不重画；往回翻看时跟着变
        const qint64 frames = m_store->totalFrames() - displayLag();
        const quint64 rewrite = m_store->rewriteRevision();
        if (frames == m_lastFrames && rewrite == m_lastRewrite && !m_view->needsContinuousUpdate())
            return;
        m_lastFrames = frames;
        m_lastRewrite = rewrite;
        m_view->update();
    });
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_lastFrames = -1;
        if (isVisible())
            m_view->update();
    });
}

void XYTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_lastFrames = -1;
    m_timer->start();
    m_view->update();
}

void XYTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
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

    auto *hint = new QLabel(tr("滚轮在图上缩放 X；在左侧纵轴刻度区或按住 Alt/Ctrl 缩放 Y。\n"
                               "左键拖动平移，双击恢复自动范围。"), &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(tr("轨迹点数"), points);
    form->addRow(hint);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->xChannel = xBox->currentData().toInt();
    m_view->yChannel = yBox->currentData().toInt();
    m_view->sampleCount = points->value();
    m_view->resetAutoRange();
}

QJsonObject XYTile::saveSettings() const
{
    return {{"x", m_view->xChannel},
            {"y", m_view->yChannel},
            {"points", m_view->sampleCount}};
}

void XYTile::loadSettings(const QJsonObject &settings)
{
    m_view->xChannel = qMax(0, settings.value("x").toInt(0));
    m_view->yChannel = qMax(0, settings.value("y").toInt(1));
    m_view->sampleCount = qBound(100, settings.value("points").toInt(2000), 20000);

    m_view->resetAutoRange();
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void XYTile::channelRemoved(int index)
{
    m_view->xChannel = afterRemoval(m_view->xChannel, index, m_view->xChannel);
    m_view->yChannel = afterRemoval(m_view->yChannel, index, m_view->yChannel);
    update();
}

void XYTile::channelInserted(int index)
{
    m_view->xChannel = afterInsertion(m_view->xChannel, index);
    m_view->yChannel = afterInsertion(m_view->yChannel, index);
    update();
}
