#include "ui/trajectorytile.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "analysis/axissmoother.h"
#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {
constexpr int kTrailBuckets = 12;

QString formatValue(double value)
{
    return QString::number(value, 'g', 4);
}
}

// 3D 画布：X 通道值向右、Y 通道值向上、时间往屏幕里。用透视投影画轨迹和坐标框
class TrajectoryView : public QWidget
{
public:
    enum class ViewMode { Perspective, XY, Time };

    explicit TrajectoryView(ChannelStore *store, FrameRateMeter *rateMeter, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_store(store)
        , m_rateMeter(rateMeter)
    {
        setCursor(Qt::OpenHandCursor);
        m_paintClock.start();
    }

    int xChannel = 0;
    int yChannel = 1;
    int sampleCount = 2000;

    double cameraYaw = 35.0;
    double cameraPitch = 20.0;
    double cameraDistance = 7.0;
    ViewMode viewMode = ViewMode::Perspective;

    void resetCamera()
    {
        viewMode = ViewMode::Perspective;
        cameraYaw = 35.0;
        cameraPitch = 20.0;
        cameraDistance = 7.0;
        m_orthoZoom = 1.0;
        update();
    }

    void setViewXY()
    {
        viewMode = ViewMode::XY;
        cameraYaw = 0.0;
        cameraPitch = 0.0;
        m_orthoZoom = 1.0;
        update();
    }

    void setViewTime()
    {
        viewMode = ViewMode::Time;
        cameraYaw = -90.0;
        cameraPitch = 0.0;
        m_orthoZoom = 1.0;
        update();
    }

    void resetAutoRange()
    {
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

        const ChannelStore::Channel *xInfo = channelInfo(xChannel);
        const ChannelStore::Channel *yInfo = channelInfo(yChannel);
        if (!xInfo || !yInfo) {
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        const qsizetype count = std::min({xInfo->samples.size(), yInfo->samples.size(),
                                          qsizetype(sampleCount)});
        if (count < 1) {
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        const qsizetype xStart = xInfo->samples.size() - count;
        const qsizetype yStart = yInfo->samples.size() - count;
        std::vector<Model3D::Vec3> points;
        points.reserve(size_t(count));
        double xMin = std::numeric_limits<double>::max();
        double xMax = std::numeric_limits<double>::lowest();
        double yMin = std::numeric_limits<double>::max();
        double yMax = std::numeric_limits<double>::lowest();
        for (qsizetype i = 0; i < count; ++i) {
            const float x = xInfo->samples.at(xStart + i);
            const float y = yInfo->samples.at(yStart + i);
            const double time = count > 1 ? double(i) / double(count - 1) : 1.0;
            if (std::isfinite(x) && std::isfinite(y)) {
                points.push_back({double(x), double(y), time * 2.0 - 1.0});
                xMin = std::min(xMin, double(x));
                xMax = std::max(xMax, double(x));
                yMin = std::min(yMin, double(y));
                yMax = std::max(yMax, double(y));
            } else {
                points.push_back({std::numeric_limits<double>::quiet_NaN(),
                                  std::numeric_limits<double>::quiet_NaN(), 0.0});
            }
        }
        if (xMin > xMax || yMin > yMax) {
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        const qint64 elapsed = m_paintClock.isValid() ? m_paintClock.restart() : 16;
        auto padRange = [](double low, double high, double *targetLow, double *targetHigh) {
            if (high - low < 1e-9) {
                low -= 0.5;
                high += 0.5;
            }
            const double padding = (high - low) * 0.08;
            *targetLow = low - padding;
            *targetHigh = high + padding;
        };
        double xLow = 0;
        double xHigh = 1;
        double yLow = 0;
        double yHigh = 1;
        padRange(xMin, xMax, &xLow, &xHigh);
        padRange(yMin, yMax, &yLow, &yHigh);
        m_xSmoother.step(xLow, xHigh, elapsed);
        m_ySmoother.step(yLow, yHigh, elapsed);
        xLow = m_xSmoother.low();
        xHigh = m_xSmoother.high();
        yLow = m_ySmoother.low();
        yHigh = m_ySmoother.high();
        if (!(xHigh > xLow) || !(yHigh > yLow))
            return;

        const QPointF center(width() / 2.0, height() / 2.0);
        const double focal = std::min(width(), height()) * 1.25;
        const Model3D::Camera camera = Model3D::cameraFor(cameraYaw, cameraPitch, cameraDistance,
                                                          Model3D::Vec3{0, 0, 0});
        const bool orthographic = viewMode != ViewMode::Perspective;
        auto project = [&](const Model3D::Vec3 &point, QPointF *screen) {
            if (orthographic) {
                const Model3D::Vec3 relative = point - camera.position;
                if (Model3D::dot(relative, camera.forward) <= 0.05)
                    return false;
                const double scale = std::min(width(), height()) * 0.32 * m_orthoZoom;
                *screen = QPointF(center.x() + Model3D::dot(relative, camera.right) * scale,
                                  center.y() - Model3D::dot(relative, camera.up) * scale);
                return true;
            }
            double x = 0;
            double y = 0;
            double z = 0;
            if (!Model3D::project(camera, point, focal, center.x(), center.y(), &x, &y, &z))
                return false;
            *screen = QPointF(x, y);
            return true;
        };
        auto normalized = [&](const Model3D::Vec3 &point) {
            const double x = (point.x - xLow) / (xHigh - xLow) * 2.0 - 1.0;
            const double y = (point.y - yLow) / (yHigh - yLow) * 2.0 - 1.0;
            return Model3D::Vec3{x, y, point.z};
        };

        // 网格 / 坐标框 / 坐标轴。3D 透视和两个正交视角画法不同
        auto drawLine = [&](const Model3D::Vec3 &a, const Model3D::Vec3 &b, const QColor &color,
                            double width) {
            QPointF pa;
            QPointF pb;
            if (!project(a, &pa) || !project(b, &pb))
                return;
            painter.setPen(QPen(color, width));
            painter.drawLine(pa, pb);
        };

        QColor grid = PlotStyle::grid();
        grid.setAlpha(140);
        QColor box = PlotStyle::grid();
        box.setAlpha(70);
        const QColor axisColor = PlotStyle::axisText();
        QColor axisSoft = axisColor;
        axisSoft.setAlpha(150);
        const double ground = -1.0;

        QFont font = painter.font();
        font.setPixelSize(qBound(8, int(height() * 0.032), 11));
        painter.setFont(font);
        auto drawLabel = [&](const Model3D::Vec3 &point, const QString &text, const QColor &color,
                             const QPointF &offset) {
            QPointF screen;
            if (!project(point, &screen))
                return;
            painter.setPen(color);
            painter.drawText(screen + offset, text);
        };

        if (viewMode == ViewMode::Perspective) {
            // 地面网格（X-时间平面，y=-1）和框线，给 3D 一点参照
            for (int i = 0; i <= 4; ++i) {
                const double v = -1.0 + i * 0.5;
                drawLine({-1, ground, v}, {1, ground, v}, grid, 1.0);
                drawLine({v, ground, -1}, {v, ground, 1}, grid, 1.0);
            }
            for (const double x : {-1.0, 1.0}) {
                for (const double y : {-1.0, 1.0}) {
                    drawLine({x, y, -1}, {x, y, 1}, box, 1.0);
                    drawLine({x, -1, y}, {x, 1, y}, box, 1.0);
                }
            }
            for (const double z : {-1.0, 1.0}) {
                for (const double y : {-1.0, 1.0})
                    drawLine({-1, y, z}, {1, y, z}, box, 1.0);
                for (const double x : {-1.0, 1.0})
                    drawLine({x, -1, z}, {x, 1, z}, box, 1.0);
            }

            // 坐标轴：X、Y、时间
            drawLine({-1, -1, -1}, {1, -1, -1}, axisColor, 1.6);  // X
            drawLine({-1, -1, -1}, {-1, 1, -1}, axisColor, 1.6);  // Y
            drawLine({1, -1, -1}, {1, -1, 1}, axisColor, 1.6);    // 时间

            drawLabel({1.08, -1, -1}, tr("X"), xInfo->color, QPointF(2, 2));
            drawLabel({-1, 1.08, -1}, tr("Y"), yInfo->color, QPointF(2, -2));
            drawLabel({1.08, -1, 1.0}, tr("时间"), PlotStyle::manualText(), QPointF(2, 2));
            drawLabel({1.02, -1.08, -1}, formatValue(xMax), PlotStyle::axisText(), QPointF(0, 8));
            drawLabel({-1.08, 1.02, -1}, formatValue(yMax), PlotStyle::axisText(), QPointF(-30, -4));
        } else if (viewMode == ViewMode::XY) {
            // XY 正视：时间方向压扁，只画 X-Y 网格和两根轴
            for (int i = 0; i <= 4; ++i) {
                const double v = -1.0 + i * 0.5;
                drawLine({v, -1, -1}, {v, 1, -1}, grid, 1.0);
                drawLine({-1, v, -1}, {1, v, -1}, grid, 1.0);
            }
            if (xLow < 0 && xHigh > 0)
                drawLine({0, -1, -1}, {0, 1, -1}, axisSoft, 1.2);
            if (yLow < 0 && yHigh > 0)
                drawLine({-1, 0, -1}, {1, 0, -1}, axisSoft, 1.2);
            drawLine({-1, -1, -1}, {1, -1, -1}, axisColor, 1.6);
            drawLine({-1, -1, -1}, {-1, 1, -1}, axisColor, 1.6);

            drawLabel({1.08, -1, -1}, tr("X"), xInfo->color, QPointF(2, 2));
            drawLabel({-1, 1.08, -1}, tr("Y"), yInfo->color, QPointF(2, -2));
            drawLabel({1.02, -1.08, -1}, formatValue(xMax), PlotStyle::axisText(), QPointF(0, 8));
            drawLabel({-1.08, 1.02, -1}, formatValue(yMax), PlotStyle::axisText(), QPointF(-30, -4));
        } else {
            // 时间轴视角：时间横过来，Y 仍竖向；X 方向变成深度
            for (int i = 0; i <= 4; ++i) {
                const double v = -1.0 + i * 0.5;
                drawLine({-1, -1, v}, {-1, 1, v}, grid, 1.0);
                drawLine({-1, v, -1}, {-1, v, 1}, grid, 1.0);
            }
            if (yLow < 0 && yHigh > 0)
                drawLine({-1, 0, -1}, {-1, 0, 1}, axisSoft, 1.2);
            drawLine({-1, -1, -1}, {-1, -1, 1}, axisColor, 1.6);  // 时间
            drawLine({-1, -1, -1}, {-1, 1, -1}, axisColor, 1.6);  // Y

            drawLabel({-1, -1, 1.08}, tr("时间"), PlotStyle::manualText(), QPointF(2, 2));
            drawLabel({-1, 1.08, -1}, tr("Y"), yInfo->color, QPointF(2, -2));
            drawLabel({-1.08, 1.02, -1}, formatValue(yMax), PlotStyle::axisText(), QPointF(-30, -4));
        }

        const double duration = (m_rateMeter && m_rateMeter->rate() > 1.0)
                                    ? double(count - 1) / m_rateMeter->rate()
                                    : -1.0;
        const QString newestText = duration >= 0.0 ? tr("%1 s").arg(duration, 0, 'f', 2)
                                                   : tr("%1 帧").arg(count - 1);

        // 轨迹：X/Y 归一化到 [-1,1]，时间已经是 [-1,1]
        std::vector<QPointF> screenPoints(points.size());
        std::vector<bool> visible(points.size(), false);
        for (size_t i = 0; i < points.size(); ++i) {
            if (!std::isfinite(points[i].x))
                continue;
            visible[i] = project(normalized(points[i]), &screenPoints[i]);
        }

        // 地面上的影子，帮助看出时间深度；正交视角里时间已经压扁，不画
        if (viewMode == ViewMode::Perspective) {
            QPainterPath shadow;
            bool shadowStarted = false;
            for (size_t i = 0; i < points.size(); ++i) {
                if (!std::isfinite(points[i].x))
                    continue;
                QPointF p;
                const Model3D::Vec3 n = normalized(points[i]);
                if (!project({n.x, ground, n.z}, &p))
                    continue;
                if (!shadowStarted) {
                    shadow.moveTo(p);
                    shadowStarted = true;
                } else {
                    shadow.lineTo(p);
                }
            }
            QColor shadowColor = PlotStyle::axisText();
            shadowColor.setAlpha(45);
            painter.setPen(QPen(shadowColor, 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(shadow);
        }

        std::array<QPainterPath, kTrailBuckets> paths;
        for (size_t i = 1; i < points.size(); ++i) {
            if (!visible[i] || !visible[i - 1])
                continue;
            const int age = int(points.size() - 1 - i);
            const int bucket = std::min(kTrailBuckets - 1,
                                        age * kTrailBuckets / qMax(1, int(points.size())));
            paths[bucket].moveTo(screenPoints[i - 1]);
            paths[bucket].lineTo(screenPoints[i]);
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

        for (qsizetype i = qsizetype(points.size()) - 1; i >= 0; --i) {
            if (!visible[size_t(i)])
                continue;
            QColor glow = PlotStyle::manualText();
            glow.setAlpha(60);
            painter.setPen(Qt::NoPen);
            painter.setBrush(glow);
            painter.drawEllipse(screenPoints[size_t(i)], 7, 7);
            glow.setAlpha(240);
            painter.setBrush(glow);
            painter.drawEllipse(screenPoints[size_t(i)], 3, 3);
            break;
        }

        drawLegend(painter, xInfo, yInfo, newestText);
        drawHintText(painter);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_dragging = true;
            m_lastMouse = event->position();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_dragging) {
            QWidget::mouseMoveEvent(event);
            return;
        }
        const QPointF delta = event->position() - m_lastMouse;
        m_lastMouse = event->position();
        viewMode = ViewMode::Perspective;
        cameraYaw -= delta.x() * 0.45;
        cameraPitch = qBound(-80.0, cameraPitch + delta.y() * 0.45, 80.0);
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && m_dragging) {
            m_dragging = false;
            setCursor(Qt::OpenHandCursor);
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            resetCamera();
            event->accept();
            return;
        }
        QWidget::mouseDoubleClickEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const int delta = event->angleDelta().y();
        if (delta == 0) {
            event->ignore();
            return;
        }
        if (viewMode == ViewMode::Perspective)
            cameraDistance = qBound(3.5, cameraDistance * std::exp(-delta / 900.0), 15.0);
        else
            m_orthoZoom = qBound(0.5, m_orthoZoom * std::exp(delta / 900.0), 2.5);
        update();
        event->accept();
    }

private:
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
        painter.setPen(Theme::color(QStringLiteral("mutedText")));
        painter.drawText(rect(), Qt::AlignCenter, text);
    }

    void drawHintText(QPainter &painter)
    {
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        QColor hint = Theme::color(QStringLiteral("mutedText"));
        hint.setAlpha(170);
        painter.setPen(hint);
        painter.drawText(QRectF(6, height() - 20, width() - 12, 16),
                         Qt::AlignRight | Qt::AlignBottom,
                         tr("拖动旋转 · 滚轮缩放 · 双击复位"));
    }

    void drawLegend(QPainter &painter, const ChannelStore::Channel *xInfo,
                    const ChannelStore::Channel *yInfo, const QString &timeText)
    {
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const QString xText = QStringLiteral("X  %1%2").arg(xInfo->name,
                                                             xInfo->unit.isEmpty() ? QString()
                                                                                   : QStringLiteral(" [%1]").arg(xInfo->unit));
        const QString yText = QStringLiteral("Y  %1%2").arg(yInfo->name,
                                                             yInfo->unit.isEmpty() ? QString()
                                                                                   : QStringLiteral(" [%1]").arg(yInfo->unit));
        const QString timeLine = tr("时间  %1").arg(timeText);
        const double width = std::max({metrics.horizontalAdvance(xText),
                                       metrics.horizontalAdvance(yText),
                                       metrics.horizontalAdvance(timeLine)}) + 14;
        const double height = metrics.height() * 3 + 10;
        const QRectF box(6, 4, width, height);
        painter.setPen(Qt::NoPen);
        painter.setBrush(PlotStyle::overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(xInfo->color);
        painter.drawText(QRectF(box.left() + 7, box.top() + 3, box.width() - 10, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, xText);
        painter.setPen(yInfo->color);
        painter.drawText(QRectF(box.left() + 7, box.top() + 3 + metrics.height(), box.width() - 10,
                                metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, yText);
        painter.setPen(PlotStyle::axisText());
        painter.drawText(QRectF(box.left() + 7, box.top() + 3 + metrics.height() * 2, box.width() - 10,
                                metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, timeLine);
    }

    ChannelStore *m_store;
    FrameRateMeter *m_rateMeter;
    AxisSmoother m_xSmoother;
    AxisSmoother m_ySmoother;
    QElapsedTimer m_paintClock;
    double m_orthoZoom = 1.0;
    bool m_dragging = false;
    QPointF m_lastMouse;
};

TrajectoryTile::TrajectoryTile(const QString &title, ChannelStore *store, FrameRateMeter *rateMeter,
                               QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_rateMeter(rateMeter)
    , m_view(new TrajectoryView(store, rateMeter, this))
{
    enableSettings();

    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *bar = new QWidget(content);
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(6, 4, 6, 0);
    barLayout->setSpacing(6);

    auto *xyButton = new QPushButton(tr("XY 视角"), bar);
    auto *timeButton = new QPushButton(tr("时间轴视角"), bar);
    for (QPushButton *button : {xyButton, timeButton}) {
        button->setFixedHeight(26);
        button->setCursor(Qt::PointingHandCursor);
        barLayout->addWidget(button);
    }
    barLayout->addStretch();
    xyButton->setToolTip(tr("正对 X-Y 平面，时间方向压扁"));
    timeButton->setToolTip(tr("时间横向、Y 竖向；X 方向变成深度"));
    connect(xyButton, &QPushButton::clicked, this, [this] { m_view->setViewXY(); });
    connect(timeButton, &QPushButton::clicked, this, [this] { m_view->setViewTime(); });

    layout->addWidget(bar);
    layout->addWidget(m_view, 1);
    setContent(content);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (isVisible())
            m_view->update();
    });
    timer->start(16);
}

void TrajectoryTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("3D 轨迹设置"));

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

    auto *hint = new QLabel(tr("X/Y 自动范围；时间轴用最近 N 帧，按实测帧率换算成秒。\n"
                               "鼠标拖动旋转视角，滚轮缩放，双击复位。"), &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(tr("时间点数"), points);
    form->addRow(hint);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->xChannel = xBox->currentData().toInt();
    m_view->yChannel = yBox->currentData().toInt();
    m_view->sampleCount = points->value();
    m_view->resetAutoRange();
}

QJsonObject TrajectoryTile::saveSettings() const
{
    return {{"x", m_view->xChannel},
            {"y", m_view->yChannel},
            {"points", m_view->sampleCount}};
}

void TrajectoryTile::loadSettings(const QJsonObject &settings)
{
    m_view->xChannel = qMax(0, settings.value("x").toInt(0));
    m_view->yChannel = qMax(0, settings.value("y").toInt(1));
    m_view->sampleCount = qBound(100, settings.value("points").toInt(2000), 20000);
    m_view->resetAutoRange();
}
