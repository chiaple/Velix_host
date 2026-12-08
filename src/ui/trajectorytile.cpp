#include "ui/trajectorytile.h"

#include <QComboBox>
#include <QCursor>
#include <QHBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QFormLayout>
#include <QGraphicsOpacityEffect>
#include <QImage>
#include <QMenu>
#include <QGridLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#include "analysis/axissmoother.h"
#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/frametime.h"
#include "data/timewindow.h"
#include "ui/plotstyle.h"
#include "ui/smoothing.h"
#include "ui/plotvalue.h"
#include "ui/theme.h"
#include "ui/helptext.h"

namespace {
constexpr int kTrailBuckets = 12;
constexpr double kTimeZoomPerNotch = 1.25;
constexpr double kNotch = 120.0;

QString formatAxisValue(double value)
{
    return QString::number(value, 'g', 4);
}
}

// 3D 画布：X 通道值向右、Y 通道值向上、时间往屏幕里。用透视投影画轨迹和坐标框
class TrajectoryView : public QWidget
{
public:
    enum class ViewTarget { Free, XY, Time };
    enum class TimeDragAxis { None, Undecided, Horizontal, Vertical };

    explicit TrajectoryView(ChannelStore *store, TimeWindow *window, FrameRateMeter *rateMeter,
                             QWidget *parent = nullptr)
        : QWidget(parent)
        , m_store(store)
        , m_window(window)
        , m_rateMeter(rateMeter)
    {
        setCursor(Qt::ArrowCursor);
        setMouseTracking(true);
        setFocusPolicy(Qt::ClickFocus);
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

    double cameraYaw = 35.0;
    double cameraPitch = 20.0;
    double cameraDistance = 7.0;

    void resetCamera()
    {
        // 从时间视角回 3D 时先保留 viewTarget=Time，让时间刻度和测量表
        // 跟着 m_orthoMix 慢慢淡出；相机动画结束再真正切到 Free
        m_pendingFree = viewTarget == ViewTarget::Time;
        if (!m_pendingFree)
            viewTarget = ViewTarget::Free;
        axisFitted = false;
        m_yManual = false;
        m_yZoom.stop();
        m_timeDrag = TimeDragAxis::None;
        animateTo(35.0, 20.0, 0.0);
        fitView();  // 3D 双击也把相机距离/缩放拉回适应值
    }

    void setViewXY()
    {
        viewTarget = ViewTarget::XY;
        m_pendingFree = false;
        axisFitted = false;
        m_yManual = false;
        m_yZoom.stop();
        m_timeDrag = TimeDragAxis::None;
        animateTo(0.0, 0.0, 1.0);
    }

    void setViewTime()
    {
        viewTarget = ViewTarget::Time;
        m_pendingFree = false;
        axisFitted = false;
        m_yManual = false;
        m_yZoom.stop();
        m_timeDrag = TimeDragAxis::None;
        animateTo(-90.0, 0.0, 1.0);
    }

    void ensureTimeView()
    {
        if (viewTarget != ViewTarget::Time)
            setViewTime();
    }

    void resetAutoRange()
    {
        m_xSmoother.reset();
        m_ySmoother.reset();
        m_yManual = false;
        m_yZoom.stop();
        update();
    }

    bool needsContinuousUpdate() const
    {
        return m_animating || m_fitAnimating || m_autoAnimating;
    }

    bool isViewFitted() const
    {
        return !m_yManual && std::abs(m_orthoZoom - 1.0) < 0.02;
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        stepAnimation();
        stepFitAnimation();

        const ChannelStore::Channel *xInfo = channelInfo(xChannel);
        const ChannelStore::Channel *yInfo = channelInfo(yChannel);
        if (!xInfo || !yInfo) {
            painter.setRenderHint(QPainter::Antialiasing);
            painter.fillRect(rect(), PlotStyle::background());
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        // 跟波形共用同一个 TimeWindow：底部「显示 N 点」、暂停、时间滑块都从这里来
        TimeWindow::Range range;
        if (m_window) {
            range = m_window->currentRange();
        } else {
            range.count = std::min(xInfo->samples.size(), yInfo->samples.size());
            range.first = 0;
            range.firstFrameNumber = m_store->totalFrames() - range.count;
        }
        const qsizetype count = std::min({range.count, xInfo->samples.size() - range.first,
                                          yInfo->samples.size() - range.first});
        if (count < 1) {
            painter.setRenderHint(QPainter::Antialiasing);
            painter.fillRect(rect(), PlotStyle::background());
            drawHint(painter, tr("没有数据 · 右键设置通道"));
            return;
        }

        // 时间轴视角里跟波形一样：往回拖了不到一帧的零头(range.fraction)，整体往右挪这么多，
        // 左边空出来的那一点用前一帧补上(画的时候按时间轴两头裁掉)。3D / XY 视角里不挪
        const bool timeShift = viewTarget == ViewTarget::Time && m_orthoMix > 0.99 && range.fraction > 0.0
                               && range.first > 0 && count > 1;
        const double shift = timeShift ? range.fraction : 0.0;
        const qsizetype extra = timeShift ? 1 : 0;
        const qsizetype xStart = range.first - extra;
        const qsizetype yStart = range.first - extra;
        const qsizetype totalSamples = count + extra;

        const QPointF center(width() / 2.0, height() / 2.0);
        const Model3D::Camera camera = Model3D::cameraFor(cameraYaw, cameraPitch, cameraDistance,
                                                          Model3D::Vec3{0, 0, 0});

        // 焦距按"默认 3D 姿态"只算一次固定值，而不是每帧按当前角度重算。
        struct FitSpan
        {
            double x;
            double y;
        };
        static const FitSpan kFitSpan = []() -> FitSpan {
            const Model3D::Camera fitCamera = Model3D::cameraFor(35.0, 20.0, 7.0,
                                                                 Model3D::Vec3{0, 0, 0});
            double minX = std::numeric_limits<double>::max();
            double maxX = std::numeric_limits<double>::lowest();
            double minY = std::numeric_limits<double>::max();
            double maxY = std::numeric_limits<double>::lowest();
            for (const double x : {-1.0, 1.0}) {
                for (const double y : {-1.0, 1.0}) {
                    for (const double z : {-1.0, 1.0}) {
                        const Model3D::Vec3 relative = Model3D::Vec3{x, y, z} - fitCamera.position;
                        const double depth = Model3D::dot(relative, fitCamera.forward);
                        if (depth <= 0.05)
                            continue;
                        const double nx = Model3D::dot(relative, fitCamera.right) / depth;
                        const double ny = Model3D::dot(relative, fitCamera.up) / depth;
                        minX = std::min(minX, nx);
                        maxX = std::max(maxX, nx);
                        minY = std::min(minY, ny);
                        maxY = std::max(maxY, ny);
                    }
                }
            }
            return {std::max(maxX - minX, 1e-6), std::max(maxY - minY, 1e-6)};
        }();
        const double focalX = width() * 0.93 / kFitSpan.x * m_perspectiveZoom;
        const double focalY = height() * 0.93 / kFitSpan.y * m_perspectiveZoom;
        const double orthoScaleX = width() * 0.46 * m_orthoZoom;
        const double orthoScaleY = height() * 0.46 * m_orthoZoom;

        auto project = [&](const Model3D::Vec3 &point, QPointF *screen) {
            const Model3D::Vec3 relative = point - camera.position;
            const double depth = Model3D::dot(relative, camera.forward);
            if (depth <= 0.05)
                return false;

            const double right = Model3D::dot(relative, camera.right);
            const double up = Model3D::dot(relative, camera.up);
            const double invDepth = 1.0 / depth;
            const double x = center.x() + right * invDepth * focalX;
            const double y = center.y() - up * invDepth * focalY;
            const double ox = center.x() + right * orthoScaleX;
            const double oy = center.y() - up * orthoScaleY;
            *screen = QPointF(x + (ox - x) * m_orthoMix, y + (oy - y) * m_orthoMix);
            return true;
        };

        const qreal dpr = devicePixelRatioF();
        const bool hasInterval = m_window && m_window->hasFrameInterval();
        const double rateOrDt = hasInterval ? m_window->secondsOfFrame(1.0)
                                            : (m_rateMeter ? m_rateMeter->rate() : 0.0);
        const double duration = hasInterval ? m_window->secondsOfFrame(double(count - 1))
                                            : (rateOrDt > 1.0 ? double(count - 1) / rateOrDt : -1.0);
        const QString newestText = duration >= 0.0 ? tr("%1 s").arg(duration, 0, 'f', 2)
                                                   : tr("%1 帧").arg(count - 1);
        const quint64 xRev = xInfo->samples.rangeRevision(xStart, totalSamples);
        const quint64 yRev = yInfo->samples.rangeRevision(yStart, totalSamples);

        SceneKey key;
        key.size = size();
        key.dpr = dpr;
        key.xChannel = xChannel;
        key.yChannel = yChannel;
        key.xName = xInfo->name;
        key.yName = yInfo->name;
        key.xColor = xInfo->color.rgb();
        key.yColor = yInfo->color.rgb();
        key.bgColor = PlotStyle::background().rgb();
        key.gridColor = PlotStyle::grid().rgb();
        key.axisColor = PlotStyle::axisText().rgb();
        key.trailColor = PlotStyle::manualText().rgb();
        key.totalFrames = m_store->totalFrames();
        key.rewriteRevision = m_store->rewriteRevision();
        key.rangeFirst = range.first;
        key.rangeCount = count;
        key.rangeFirstFrame = range.firstFrameNumber;
        key.fraction = shift;
        key.xRev = xRev;
        key.yRev = yRev;
        key.viewTarget = int(viewTarget);
        key.yaw = cameraYaw;
        key.pitch = cameraPitch;
        key.distance = cameraDistance;
        key.orthoMix = m_orthoMix;
        key.orthoZoom = m_orthoZoom;
        key.perspZoom = m_perspectiveZoom;
        key.yManual = m_yManual;
        key.yManualLow = m_yManual ? m_yManualLow : 0.0;
        key.yManualHigh = m_yManual ? m_yManualHigh : 0.0;
        key.newestText = newestText;
        key.hasInterval = hasInterval;
        key.dt = hasInterval ? rateOrDt : 0.0;

        bool cacheHit = m_sceneValid && !m_autoAnimating && !m_animating && !m_fitAnimating
                        && !(viewTarget == ViewTarget::Time && m_yManual && m_yZoom.isActive())
                        && key == m_sceneKey;

        double xOrigin = m_cachedXOrigin;
        double yLow = m_yViewLow;
        double yHigh = m_yViewHigh;
        m_timeFraction = shift;

        if (!cacheHit) {
            m_points.clear();
            double xMin = std::numeric_limits<double>::max();
            double xMax = std::numeric_limits<double>::lowest();
            double yMin = std::numeric_limits<double>::max();
            double yMax = std::numeric_limits<double>::lowest();
            const double invCountM1 = count > 1 ? 1.0 / double(count - 1) : 0.0;
            constexpr qsizetype kMaxProjectedPoints = 12000;
            if (totalSamples <= kMaxProjectedPoints) {
                m_points.reserve(size_t(totalSamples));
                for (qsizetype i = 0; i < totalSamples; ++i) {
                    const float x = xInfo->samples.at(xStart + i);
                    const float y = yInfo->samples.at(yStart + i);
                    const double time = count > 1 ? (double(i - extra) + shift) * invCountM1 : 1.0;
                    if (std::isfinite(x) && std::isfinite(y)) {
                        m_points.push_back({double(x), double(y), time * 2.0 - 1.0});
                        xMin = std::min(xMin, double(x));
                        xMax = std::max(xMax, double(x));
                        yMin = std::min(yMin, double(y));
                        yMax = std::max(yMax, double(y));
                    } else {
                        m_points.push_back({std::numeric_limits<double>::quiet_NaN(),
                                            std::numeric_limits<double>::quiet_NaN(), 0.0});
                    }
                }
            } else {
                // 超过 12000 点时按桶保留每段 X/Y 极值与端点，一次扫描兼得全局范围与峰值保真
                constexpr int kBuckets = 3000;
                m_points.reserve(size_t(kBuckets * 4 + 4));
                const double nanVal = std::numeric_limits<double>::quiet_NaN();
                for (int b = 0; b < kBuckets; ++b) {
                    const qsizetype bStart = (qsizetype(b) * totalSamples) / kBuckets;
                    const qsizetype bEnd = (qsizetype(b + 1) * totalSamples) / kBuckets;
                    if (bStart >= bEnd)
                        continue;
                    qsizetype minXi = -1, maxXi = -1, minYi = -1, maxYi = -1, lastFi = -1;
                    double bMinX = std::numeric_limits<double>::max();
                    double bMaxX = std::numeric_limits<double>::lowest();
                    double bMinY = std::numeric_limits<double>::max();
                    double bMaxY = std::numeric_limits<double>::lowest();
                    double minXx = 0, minXy = 0, maxXx = 0, maxXy = 0;
                    double minYx = 0, minYy = 0, maxYx = 0, maxYy = 0;
                    double lastFx = 0, lastFy = 0;
                    qsizetype firstNaN = -1;
                    for (qsizetype i = bStart; i < bEnd; ++i) {
                        const double vx = double(xInfo->samples.at(xStart + i));
                        const double vy = double(yInfo->samples.at(yStart + i));
                        if (!std::isfinite(vx) || !std::isfinite(vy)) {
                            if (firstNaN < 0)
                                firstNaN = i;
                            continue;
                        }
                        xMin = std::min(xMin, vx);
                        xMax = std::max(xMax, vx);
                        yMin = std::min(yMin, vy);
                        yMax = std::max(yMax, vy);
                        lastFi = i; lastFx = vx; lastFy = vy;
                        if (minXi < 0 || vx < bMinX) { bMinX = vx; minXi = i; minXx = vx; minXy = vy; }
                        if (maxXi < 0 || vx > bMaxX) { bMaxX = vx; maxXi = i; maxXx = vx; maxXy = vy; }
                        if (minYi < 0 || vy < bMinY) { bMinY = vy; minYi = i; minYx = vx; minYy = vy; }
                        if (maxYi < 0 || vy > bMaxY) { bMaxY = vy; maxYi = i; maxYx = vx; maxYy = vy; }
                    }
                    if (minXi < 0) {
                        m_points.push_back({nanVal, nanVal, 0.0});
                        continue;
                    }
                    struct Entry { qsizetype i; double x; double y; };
                    std::array<Entry, 4> entries{{{minXi, minXx, minXy}, {maxXi, maxXx, maxXy},
                                                  {minYi, minYx, minYy}, {maxYi, maxYx, maxYy}}};
                    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.i < b.i; });
                    qsizetype prevIdx = -1;
                    bool gapEmitted = false;
                    for (const Entry &e : entries) {
                        if (e.i == prevIdx)
                            continue;
                        if (firstNaN >= 0 && !gapEmitted && e.i > firstNaN) {
                            m_points.push_back({nanVal, nanVal, 0.0});
                            gapEmitted = true;
                        }
                        const double time = count > 1 ? (double(e.i - extra) + shift) * invCountM1 : 1.0;
                        m_points.push_back({e.x, e.y, time * 2.0 - 1.0});
                        prevIdx = e.i;
                    }
                    if (b == kBuckets - 1 && lastFi > prevIdx) {
                        if (firstNaN >= 0 && !gapEmitted && lastFi > firstNaN) {
                            m_points.push_back({nanVal, nanVal, 0.0});
                            gapEmitted = true;
                        }
                        const double time = count > 1 ? (double(lastFi - extra) + shift) * invCountM1 : 1.0;
                        m_points.push_back({lastFx, lastFy, time * 2.0 - 1.0});
                    }
                    if (firstNaN >= 0 && !gapEmitted)
                        m_points.push_back({nanVal, nanVal, 0.0});
                }
            }
            if (xMin > xMax || yMin > yMax) {
                m_sceneValid = false;
                painter.setRenderHint(QPainter::Antialiasing);
                painter.fillRect(rect(), PlotStyle::background());
                drawHint(painter, tr("没有数据 · 右键设置通道"));
                return;
            }

            // 和波形一样把两次重画间隔截到 50ms：卡了一阵再回来时不会因为间隔太长直接跳到位
            const qint64 elapsed = m_paintClock.isValid()
                                       ? std::min<qint64>(50, m_paintClock.restart())
                                       : 16;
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
            double targetYLow = 0;
            double targetYHigh = 1;
            padRange(xMin, xMax, &xLow, &xHigh);
            padRange(yMin, yMax, &targetYLow, &targetYHigh);
            const bool xMoving = m_xSmoother.step(xLow, xHigh, elapsed);
            const bool yMoving = m_ySmoother.step(targetYLow, targetYHigh, elapsed);
            m_autoAnimating = xMoving || (yMoving && !m_yManual);
            xLow = m_xSmoother.low();
            xHigh = m_xSmoother.high();
            yLow = m_ySmoother.low();
            yHigh = m_ySmoother.high();
            if (viewTarget == ViewTarget::Time && m_yManual) {
                if (m_yZoom.isActive() && m_yZoom.step(m_yManualLow, m_yManualHigh, double(std::min<qint64>(elapsed, 50))))
                    m_autoAnimating = true;
                yLow = m_yManualLow;
                yHigh = m_yManualHigh;
            }
            m_yViewLow = yLow;
            m_yViewHigh = yHigh;
            if (!(xHigh > xLow) || !(yHigh > yLow))
                return;

            const QSize pixelSize(std::max(1, int(std::lround(width() * dpr))),
                                  std::max(1, int(std::lround(height() * dpr))));
            if (m_sceneCache.isNull() || m_sceneCache.size() != pixelSize
                || m_sceneCache.format() != QImage::Format_RGB32) {
                m_sceneCache = QImage(pixelSize, QImage::Format_RGB32);
            }
            m_sceneCache.setDevicePixelRatio(dpr);
            m_sceneCache.fill(PlotStyle::background());

            QPainter scenePainter(&m_sceneCache);
            scenePainter.setRenderHint(QPainter::Antialiasing);

            auto drawLine = [&](const Model3D::Vec3 &a, const Model3D::Vec3 &b, const QColor &color,
                                double w) {
                QPointF pa;
                QPointF pb;
                if (!project(a, &pa) || !project(b, &pb))
                    return;
                scenePainter.setPen(QPen(color, w));
                scenePainter.drawLine(pa, pb);
            };

            QColor grid = PlotStyle::grid();
            grid.setAlpha(140);
            QColor box = PlotStyle::grid();
            box.setAlpha(70);
            const QColor axisColor = PlotStyle::axisText();
            const double ground = -1.0;

            QFont font = scenePainter.font();
            font.setPixelSize(qBound(8, int(height() * 0.032), 11));
            scenePainter.setFont(font);
            auto drawArrow = [&](const Model3D::Vec3 &from, const Model3D::Vec3 &to,
                                 const QColor &color) {
                QPointF a;
                QPointF b;
                if (!project(from, &a) || !project(to, &b))
                    return;
                scenePainter.setPen(QPen(color, 1.6));
                scenePainter.setBrush(Qt::NoBrush);
                scenePainter.drawLine(a, b);
                const QPointF delta = b - a;
                if (delta.manhattanLength() < 8.0)
                    return;
                const double angle = std::atan2(-delta.y(), delta.x());
                constexpr double size = 8.0;
                constexpr double spread = 0.45;
                QPointF p1 = b - QPointF(std::cos(angle - spread) * size,
                                         -std::sin(angle - spread) * size);
                QPointF p2 = b - QPointF(std::cos(angle + spread) * size,
                                         -std::sin(angle + spread) * size);
                scenePainter.setPen(Qt::NoPen);
                scenePainter.setBrush(color);
                scenePainter.drawPolygon(QPolygonF{b, p1, p2});
            };

            const QFontMetricsF labelMetrics(scenePainter.font());
            auto drawLabel = [&](const Model3D::Vec3 &point, const QString &text, const QColor &color,
                                 const QPointF &offset) {
                QPointF screen;
                if (!project(point, &screen))
                    return;
                const double textWidth = labelMetrics.horizontalAdvance(text);
                const double textHeight = labelMetrics.height();
                QPointF position = screen + offset;
                position.setX(qBound(2.0, position.x(), std::max(2.0, width() - textWidth - 2.0)));
                position.setY(qBound(textHeight, position.y(), std::max(textHeight, height() - 2.0)));
                scenePainter.setPen(color);
                scenePainter.drawText(position, text);
            };

            for (int i = 0; i <= 4; ++i) {
                const double v = -1.0 + i * 0.5;
                drawLine({-1, ground, v}, {1, ground, v}, grid, 1.0);
                drawLine({v, ground, -1}, {v, ground, 1}, grid, 1.0);
            }
            QColor wall = PlotStyle::grid();
            wall.setAlpha(65);
            for (int i = 0; i <= 4; ++i) {
                const double v = -1.0 + i * 0.5;
                drawLine({v, -1, -1}, {v, 1, -1}, wall, 1.0);
                drawLine({-1, v, -1}, {1, v, -1}, wall, 1.0);
                drawLine({-1, -1, v}, {-1, 1, v}, wall, 1.0);
                drawLine({-1, v, -1}, {-1, v, 1}, wall, 1.0);
            }

            for (const double x : {-1.0, 1.0}) {
                for (const double y : {-1.0, 1.0})
                    drawLine({x, y, -1}, {x, y, 1}, box, 1.0);
                for (const double z : {-1.0, 1.0})
                    drawLine({x, -1, z}, {x, 1, z}, box, 1.0);
            }
            for (const double z : {-1.0, 1.0}) {
                for (const double y : {-1.0, 1.0})
                    drawLine({-1, y, z}, {1, y, z}, box, 1.0);
            }

            auto faded = [&](QColor color, const Model3D::Vec3 &axis) {
                const double align = std::abs(Model3D::dot(axis, camera.forward));
                const double fade = qBound(0.0, (align - 0.72) / 0.28, 1.0) * m_orthoMix;
                color.setAlphaF(color.alphaF() * (1.0 - fade));
                return color;
            };
            const Model3D::Vec3 xAxis{1, 0, 0};
            const Model3D::Vec3 yAxis{0, 1, 0};
            const Model3D::Vec3 timeAxis{0, 0, 1};
            const QColor xAxisColor = faded(axisColor, xAxis);
            const QColor yAxisColor = faded(axisColor, yAxis);
            const QColor timeAxisColor = faded(axisColor, timeAxis);
            const QColor xLabelColor = faded(xInfo->color, xAxis);
            const QColor yLabelColor = faded(yInfo->color, yAxis);
            const QColor timeLabelColor = faded(PlotStyle::manualText(), timeAxis);

            xOrigin = qBound(-1.0, (0.0 - xLow) / (xHigh - xLow) * 2.0 - 1.0, 1.0);
            const double yOrigin = qBound(-1.0, (0.0 - yLow) / (yHigh - yLow) * 2.0 - 1.0, 1.0);
            const bool zeroVisible = xLow <= 0.0 && xHigh >= 0.0 && yLow <= 0.0 && yHigh >= 0.0;
            m_cachedXOrigin = xOrigin;

            drawArrow({xOrigin, yOrigin, -1}, {1, yOrigin, -1}, xAxisColor);
            drawArrow({xOrigin, yOrigin, -1}, {xOrigin, 1, -1}, yAxisColor);
            drawArrow({xOrigin, yOrigin, -1}, {xOrigin, yOrigin, 1}, timeAxisColor);

            drawLabel({1.08, yOrigin, -1}, tr("X"), xLabelColor, QPointF(2, 2));
            drawLabel({xOrigin, 1.08, -1}, tr("Y"), yLabelColor, QPointF(2, -2));
            drawLabel({xOrigin, yOrigin, 1.0}, tr("时间 %1").arg(newestText), timeLabelColor, QPointF(8, 14));
            if (viewTarget != ViewTarget::Time) {
                drawLabel({1.02, yOrigin - 0.08, -1}, formatAxisValue(xMax), xAxisColor, QPointF(0, 8));
                drawLabel({xOrigin - 0.08, 1.02, -1}, formatAxisValue(yMax), yAxisColor, QPointF(-30, -4));
            }
            if (zeroVisible)
                drawLabel({xOrigin, yOrigin, -1}, tr("0"), xAxisColor, QPointF(-10, 2));

            // 单遍归一化 + 投影：主轨迹与 3 个面投影一次算完
            const size_t nPts = m_points.size();
            m_screenPoints.resize(nPts);
            m_visible.assign(nPts, 0);

            const double xScale = 2.0 / (xHigh - xLow);
            const double xBias = -1.0 - xLow * xScale;
            const double yScale = 2.0 / (yHigh - yLow);
            const double yBias = -1.0 - yLow * yScale;

            const double fx = camera.forward.x, fy = camera.forward.y, fz = camera.forward.z;
            const double rx = camera.right.x, ry = camera.right.y, rz = camera.right.z;
            const double ux = camera.up.x, uy = camera.up.y, uz = camera.up.z;
            const double baseD = -Model3D::dot(camera.position, camera.forward);
            const double baseR = -Model3D::dot(camera.position, camera.right);
            const double baseU = -Model3D::dot(camera.position, camera.up);

            const double floorBaseD = baseD + ground * fy, floorBaseR = baseR + ground * ry, floorBaseU = baseU + ground * uy;
            const double backBaseD = baseD - fz, backBaseR = baseR - rz, backBaseU = baseU - uz;
            const double sideBaseD = baseD - fx, sideBaseR = baseR - rx, sideBaseU = baseU - ux;

            const bool drawShadows = m_orthoMix < 0.995;
            auto evalScreen = [&](double depth, double rightVal, double upVal, QPointF *out) -> bool {
                if (depth <= 0.05)
                    return false;
                const double invDepth = 1.0 / depth;
                const double px = center.x() + rightVal * invDepth * focalX;
                const double py = center.y() - upVal * invDepth * focalY;
                const double ox = center.x() + rightVal * orthoScaleX;
                const double oy = center.y() - upVal * orthoScaleY;
                out->setX(px + (ox - px) * m_orthoMix);
                out->setY(py + (oy - py) * m_orthoMix);
                return true;
            };

            std::array<QPainterPath, 3> shadowPaths;
            std::array<bool, 3> shadowDown{{false, false, false}};
            std::array<QPointF, 3> shadowLast;

            for (size_t i = 0; i < nPts; ++i) {
                const Model3D::Vec3 &pt = m_points[i];
                if (!std::isfinite(pt.x)) {
                    shadowDown = {{false, false, false}};
                    continue;
                }
                const double nx = pt.x * xScale + xBias;
                const double ny = pt.y * yScale + yBias;
                const double nz = pt.z;

                const double txD = nx * fx, tyD = ny * fy, tzD = nz * fz;
                const double txR = nx * rx, tyR = ny * ry, tzR = nz * rz;
                const double txU = nx * ux, tyU = ny * uy, tzU = nz * uz;

                QPointF screenPt;
                if (evalScreen(baseD + txD + tyD + tzD, baseR + txR + tyR + tzR, baseU + txU + tyU + tzU, &screenPt)) {
                    m_screenPoints[i] = screenPt;
                    m_visible[i] = 1;
                }

                if (drawShadows) {
                    const double sd[3] = {floorBaseD + txD + tzD, backBaseD + txD + tyD, sideBaseD + tyD + tzD};
                    const double sr[3] = {floorBaseR + txR + tzR, backBaseR + txR + tyR, sideBaseR + tyR + tzR};
                    const double su[3] = {floorBaseU + txU + tzU, backBaseU + txU + tyU, sideBaseU + tyU + tzU};
                    for (int s = 0; s < 3; ++s) {
                        QPointF p;
                        if (!evalScreen(sd[s], sr[s], su[s], &p)) {
                            shadowDown[s] = false;
                            continue;
                        }
                        if (!shadowDown[s]) {
                            shadowPaths[s].moveTo(p);
                            shadowDown[s] = true;
                            shadowLast[s] = p;
                        } else if (std::abs(p.x() - shadowLast[s].x()) + std::abs(p.y() - shadowLast[s].y()) >= 0.5) {
                            shadowPaths[s].lineTo(p);
                            shadowLast[s] = p;
                        }
                    }
                }
            }

            if (drawShadows) {
                QColor shadowColor = PlotStyle::axisText();
                shadowColor.setAlphaF(45.0 / 255.0 * (1.0 - m_orthoMix));
                scenePainter.setPen(QPen(shadowColor, 1.0));
                scenePainter.setBrush(Qt::NoBrush);
                for (int s = 0; s < 3; ++s) {
                    if (!shadowPaths[s].isEmpty())
                        scenePainter.drawPath(shadowPaths[s]);
                }
            }

            // 同透明度桶内保持连续折线，减少子路径切换
            std::array<QPainterPath, kTrailBuckets> paths;
            QPointF lastPoint;
            bool lastValid = false;
            int prevBucket = -1;
            const int nPtsInt = qMax(1, int(nPts));
            for (size_t i = 0; i < nPts; ++i) {
                if (!m_visible[i]) {
                    lastValid = false;
                    prevBucket = -1;
                    continue;
                }
                if (!lastValid) {
                    lastPoint = m_screenPoints[i];
                    lastValid = true;
                    prevBucket = -1;
                    continue;
                }
                const QPointF &curPt = m_screenPoints[i];
                if (std::abs(curPt.x() - lastPoint.x()) + std::abs(curPt.y() - lastPoint.y()) < 0.45)
                    continue;
                const int age = int(nPts - 1 - i);
                const int bucket = std::min(kTrailBuckets - 1, age * kTrailBuckets / nPtsInt);
                if (prevBucket != bucket) {
                    paths[bucket].moveTo(lastPoint);
                    prevBucket = bucket;
                }
                paths[bucket].lineTo(curPt);
                lastPoint = curPt;
            }

            scenePainter.save();
            if (timeShift) {
                QPointF a;
                QPointF b;
                if (project({0.0, 0.0, -1.0}, &a) && project({0.0, 0.0, 1.0}, &b))
                    scenePainter.setClipRect(QRectF(std::min(a.x(), b.x()), 0.0, std::abs(b.x() - a.x()), double(height())));
            }
            QColor trail = PlotStyle::manualText();
            for (int bucket = kTrailBuckets - 1; bucket >= 0; --bucket) {
                if (paths[bucket].isEmpty())
                    continue;
                trail.setAlpha(30 + (kTrailBuckets - 1 - bucket) * 15);
                scenePainter.setPen(QPen(trail, 1.8));
                scenePainter.setBrush(Qt::NoBrush);
                scenePainter.drawPath(paths[bucket]);
            }

            for (qsizetype i = qsizetype(nPts) - 1; i >= 0; --i) {
                if (!m_visible[size_t(i)])
                    continue;
                QColor glow = PlotStyle::manualText();
                glow.setAlpha(60);
                scenePainter.setPen(Qt::NoPen);
                scenePainter.setBrush(glow);
                scenePainter.drawEllipse(m_screenPoints[size_t(i)], 7, 7);
                glow.setAlpha(240);
                scenePainter.setBrush(glow);
                scenePainter.drawEllipse(m_screenPoints[size_t(i)], 3, 3);
                break;
            }
            scenePainter.restore();

            if (viewTarget == ViewTarget::Time && count > 1) {
                const double alpha = qBound(0.0, m_orthoMix, 1.0);
                const double previousOpacity = scenePainter.opacity();
                scenePainter.setOpacity(previousOpacity * alpha);
                QPointF timeStart;
                QPointF timeEnd;
                if (project({xOrigin, ground, -1.0}, &timeStart)
                    && project({xOrigin, ground, 1.0}, &timeEnd)) {
                    m_timeStart = timeStart;
                    m_timeEnd = timeEnd;
                    m_timeFirstFrame = range.firstFrameNumber;
                    m_timeCount = count;
                    QPointF timeTop;
                    QPointF timeBottom;
                    if (project({xOrigin, 1.0, 0.0}, &timeTop)
                        && project({xOrigin, -1.0, 0.0}, &timeBottom)) {
                        m_timeTopY = timeTop.y();
                        m_timeBottomY = timeBottom.y();
                    }
                    m_timeValid = true;

                    QColor tickColor = PlotStyle::axisText();
                    tickColor.setAlphaF(alpha);
                    QFont tickFont = scenePainter.font();
                    tickFont.setPixelSize(9);
                    scenePainter.setFont(tickFont);
                    const QFontMetricsF metrics(tickFont);

                    const qint64 first = range.firstFrameNumber;
                    const qint64 last = first + count - 1;
                    std::vector<std::pair<double, QString>> ticks;
                    if (m_window && m_window->hasFrameInterval()) {
                        const double dt = m_window->secondsOfFrame(1.0);
                        const double tStep = PlotStyle::niceStep(double(count) * dt, 5);
                        for (double t = std::ceil(double(first) * dt / tStep) * tStep; t <= double(last) * dt + tStep * 1e-9;
                             t += tStep)
                            ticks.emplace_back(t / dt, FrameTime::format(t, tStep));
                    } else {
                        const qint64 frameStep = qMax<qint64>(
                            1, qint64(std::llround(PlotStyle::niceStep(double(count), 5))));
                        for (qint64 frame = ((first + frameStep - 1) / frameStep) * frameStep; frame <= last;
                             frame += frameStep)
                            ticks.emplace_back(double(frame), QString::number(frame));
                    }
                    for (const auto &[frame, text] : ticks) {
                        const double fraction = (frame - double(first) + shift) / double(count - 1);
                        if (fraction > 1.0 + 1e-9)
                            continue;
                        const double x = timeStart.x() + fraction * (timeEnd.x() - timeStart.x());
                        const double w = metrics.horizontalAdvance(text);
                        const double tx = qBound(2.0, x - w / 2.0, std::max(2.0, width() - w - 2.0));
                        const double ty = qMin(height() - 14.0, timeStart.y() + 4.0);
                        scenePainter.setPen(tickColor);
                        scenePainter.drawText(QRectF(tx, ty, w + 1, 12), Qt::AlignLeft | Qt::AlignTop, text);
                    }

                    const double yStep = PlotStyle::niceStep(yHigh - yLow, 5);
                    if (yStep > 0) {
                        for (double value = std::ceil(yLow / yStep) * yStep; value <= yHigh; value += yStep) {
                            const double norm = (value - yLow) / (yHigh - yLow) * 2.0 - 1.0;
                            QPointF p;
                            if (!project({xOrigin, norm, -1.0}, &p))
                                continue;
                            const QString text = formatAxisValue(value);
                            const double w = metrics.horizontalAdvance(text);
                            const double tx = qMax(2.0, timeStart.x() - 6.0 - w);
                            const double ty = qBound(metrics.height(), p.y(), height() - 2.0);
                            scenePainter.setPen(tickColor);
                            scenePainter.drawText(QRectF(tx, ty - metrics.height() / 2.0, w + 1, metrics.height()),
                                                  Qt::AlignRight | Qt::AlignVCenter, text);
                        }
                    }
                    if (m_yManual) {
                        const QString text = tr("纵轴手动 · 双击恢复自动");
                        const double tagWidth = metrics.horizontalAdvance(text) + 14;
                        const QRectF tag(this->width() - tagWidth - 8, this->height() - 38,
                                         tagWidth, metrics.height() + 6);
                        scenePainter.setPen(Qt::NoPen);
                        scenePainter.setBrush(PlotStyle::overlayBackground());
                        scenePainter.drawRoundedRect(tag, 4, 4);
                        scenePainter.setPen(PlotStyle::manualText());
                        scenePainter.drawText(tag, Qt::AlignCenter, text);
                    }
                } else {
                    m_timeValid = false;
                }
                scenePainter.setOpacity(previousOpacity);
            } else {
                m_timeValid = false;
            }
            scenePainter.end();
            m_sceneKey = key;
            m_sceneValid = true;
        }

        painter.drawImage(0, 0, m_sceneCache);
        painter.setRenderHint(QPainter::Antialiasing);

        // 动态叠加层（A/B 测量游标、读数表与十字准星）：直接画在缓存场景图之上
        if (viewTarget == ViewTarget::Time && count > 1 && m_timeValid && m_window && m_window->cursorsShown()) {
            const double alpha = qBound(0.0, m_orthoMix, 1.0);
            const double previousOpacity = painter.opacity();
            painter.setOpacity(previousOpacity * alpha);
            QFont tickFont = painter.font();
            tickFont.setPixelSize(9);
            painter.setFont(tickFont);
            const QFontMetricsF metrics(tickFont);
            const qint64 first = range.firstFrameNumber;
            const qint64 last = first + count - 1;
            QColor cursorColor = PlotStyle::measureCursor();
            cursorColor.setAlphaF(alpha);
            const qint64 frames[2] = {m_window->cursorFrame(TimeWindow::CursorA),
                                      m_window->cursorFrame(TimeWindow::CursorB)};
            const QString names[2] = {QStringLiteral("A"), QStringLiteral("B")};
            for (int i = 0; i < 2; ++i) {
                if (frames[i] < first || frames[i] > last)
                    continue;
                const double fraction = (double(frames[i] - first) + shift) / double(count - 1);
                if (fraction > 1.0)
                    continue;
                const double z = -1.0 + fraction * 2.0;
                QPointF top;
                QPointF bottom;
                if (!project({xOrigin, 1.0, z}, &top)
                    || !project({xOrigin, -1.0, z}, &bottom))
                    continue;
                QColor color = cursorColor;
                if (i != int(m_activeCursor))
                    color.setAlphaF(color.alphaF() * 0.5f);
                painter.setPen(QPen(color, 0));
                painter.drawLine(top, bottom);

                const QRectF handle(bottom.x() - 9, bottom.y() - metrics.height() - 6,
                                    18, metrics.height() + 2);
                painter.setPen(Qt::NoPen);
                painter.setBrush(color);
                painter.drawRoundedRect(handle, 3, 3);
                painter.setPen(PlotStyle::background());
                painter.drawText(handle, Qt::AlignCenter, names[i]);
            }

            struct Row
            {
                QColor color;
                std::array<QString, 4> cells;
            };
            std::vector<Row> rows;
            auto header = [&](int i) {
                if (frames[i] < first)
                    return QStringLiteral("◀ ") + names[i];
                if (frames[i] > last)
                    return names[i] + QStringLiteral(" ▶");
                return names[i];
            };
            rows.push_back({QColor(),
                            {QString(), header(0), header(1), QStringLiteral("B − A")}});
            rows.push_back({QColor(),
                            {tr("帧"), QString::number(frames[0]), QString::number(frames[1]),
                             PlotValue::formatDelta(double(frames[0]), double(frames[1]))}});
            for (const int channel : {xChannel, yChannel}) {
                if (channel < 0 || channel >= m_store->count())
                    continue;
                const float a = m_store->valueAt(channel, frames[0]);
                const float b = m_store->valueAt(channel, frames[1]);
                rows.push_back({m_store->channel(channel).color,
                                {m_store->channel(channel).name,
                                 PlotValue::formatValue(a), PlotValue::formatValue(b),
                                 PlotValue::formatDelta(a, b)}});
            }

            const double swatch = metrics.height() * 0.6;
            double widths[4] = {0, 0, 0, 0};
            for (const Row &row : rows) {
                for (int col = 0; col < 4; ++col) {
                    double w = metrics.horizontalAdvance(row.cells[col]);
                    if (col == 0 && row.color.isValid())
                        w += swatch + 4;
                    widths[col] = std::max(widths[col], w);
                }
            }
            constexpr double kPad = 6.0;
            constexpr double kGap = 14.0;
            const double lineHeight = metrics.height() + 2;
            const double tableWidth =
                widths[0] + widths[1] + widths[2] + widths[3] + 3 * kGap + 2 * kPad;
            const QRectF table(qMax(2.0, this->width() - tableWidth - 6), 44, tableWidth,
                               lineHeight * double(rows.size()) + 2 * kPad - 2);
            painter.setPen(Qt::NoPen);
            painter.setBrush(PlotStyle::overlayBackground());
            painter.drawRoundedRect(table, 4, 4);

            double y = table.top() + kPad;
            for (size_t r = 0; r < rows.size(); ++r) {
                const Row &row = rows[r];
                double x = table.left() + kPad;
                for (int col = 0; col < 4; ++col) {
                    QRectF cell(x, y, widths[col], lineHeight);
                    if (col == 0 && row.color.isValid()) {
                        painter.setPen(Qt::NoPen);
                        painter.setBrush(row.color);
                        painter.drawRoundedRect(
                            QRectF(x, y + (lineHeight - swatch) / 2, swatch, swatch), 2, 2);
                        cell.setLeft(x + swatch + 4);
                    }
                    painter.setPen(r == 0 || col == 3 ? PlotStyle::legendText()
                                                      : PlotStyle::axisText());
                    painter.drawText(cell,
                                     (col == 0 ? Qt::AlignLeft : Qt::AlignRight)
                                         | Qt::AlignVCenter,
                                     row.cells[col]);
                    x += widths[col] + kGap;
                }
                y += lineHeight;
            }
            painter.setOpacity(previousOpacity);
        }

        drawHintText(painter);

        // 时间视角的十字测量：虚线十字 + 左侧 Y 值 + 鼠标旁帧号和通道值
        if (viewTarget == ViewTarget::Time && m_hovering && m_timeValid && count > 1
            && m_dragCursor < 0 && m_timeDrag == TimeDragAxis::None) {
            const double left = std::min(m_timeStart.x(), m_timeEnd.x());
            const double right = std::max(m_timeStart.x(), m_timeEnd.x());
            const double top = std::min(m_timeTopY, m_timeBottomY);
            const double bottom = std::max(m_timeTopY, m_timeBottomY);
            const QRectF hoverArea(0, 0, width(), height());
            if (right > left && bottom > top && hoverArea.contains(m_hoverPos)) {
                const qint64 frame = frameAtX(m_hoverPos.x());
                const double fraction = double(frame - range.firstFrameNumber)
                                        / double(qMax<qint64>(1, count - 1));
                const double x = m_timeStart.x() + fraction * (m_timeEnd.x() - m_timeStart.x());
                const double mouseY = m_hoverPos.y();
                const double valueY = qBound(top, mouseY, bottom);

                painter.setPen(QPen(PlotStyle::crosshair(), 1.0, Qt::DashLine));
                painter.drawLine(QPointF(x, top), QPointF(x, bottom));
                painter.drawLine(QPointF(left, mouseY), QPointF(right, mouseY));

                QFont font = painter.font();
                font.setPixelSize(9);
                painter.setFont(font);
                const QFontMetricsF metrics(font);

                const double t = (valueY - top) / std::max(1.0, bottom - top);
                const double yValue = yHigh - t * (yHigh - yLow);
                const QString yText = PlotValue::formatValue(yValue);
                const QRectF yBox(left + 4, qBound(2.0, mouseY - metrics.height() / 2.0 - 2,
                                                   height() - metrics.height() - 2),
                                  metrics.horizontalAdvance(yText) + 10, metrics.height() + 4);
                painter.setPen(QPen(PlotStyle::crosshair(), 1.0));
                painter.setBrush(PlotStyle::overlayBackground());
                painter.drawRoundedRect(yBox, 3, 3);
                painter.setPen(PlotStyle::legendText());
                painter.drawText(yBox, Qt::AlignCenter, yText);

                auto valueText = [](float value) {
                    return std::isfinite(value) ? QString::number(value, 'g', 4)
                                                : QStringLiteral("—");
                };

                const float ySample = m_store->valueAt(yChannel, frame);
                if (std::isfinite(ySample)) {
                    const double y = bottom - (double(ySample) - yLow) / (yHigh - yLow) * (bottom - top);
                    painter.setPen(QPen(PlotStyle::background(), 1.5));
                    painter.setBrush(yInfo->color);
                    painter.drawEllipse(QPointF(x, y), 3.5, 3.5);
                }

                QStringList names{tr("第 %1 帧").arg(frame)};
                QStringList values{QString()};
                QList<QColor> colors{QColor()};
                for (const int channel : {xChannel, yChannel}) {
                    if (channel < 0 || channel >= m_store->count())
                        continue;
                    names << m_store->channel(channel).name;
                    values << valueText(m_store->valueAt(channel, frame));
                    colors << m_store->channel(channel).color;
                }

                const double swatch = metrics.height() * 0.6;
                double nameWidth = 0;
                double valueWidth = 0;
                for (int i = 1; i < names.size(); ++i) {
                    nameWidth = std::max(nameWidth,
                                         metrics.horizontalAdvance(names[i]) + swatch + 4);
                    valueWidth = std::max(valueWidth, metrics.horizontalAdvance(values[i]));
                }
                constexpr double kPad = 6.0;
                constexpr double kGap = 14.0;
                const double lineHeight = metrics.height() + 2;
                const double boxWidth = std::max(metrics.horizontalAdvance(names[0]),
                                                 nameWidth + kGap + valueWidth)
                                        + 2 * kPad;
                const double boxHeight = lineHeight * double(names.size()) + 2 * kPad - 2;
                QRectF box(x + 12, mouseY + 12, boxWidth, boxHeight);
                if (box.right() > width() - 2)
                    box.moveRight(x - 12);
                if (box.bottom() > height() - 2)
                    box.moveBottom(mouseY - 12);
                if (box.top() < 2)
                    box.moveTop(2);
                if (box.left() < 2)
                    box.moveLeft(2);

                painter.setPen(QPen(PlotStyle::crosshair(), 1.0));
                painter.setBrush(PlotStyle::overlayBackground());
                painter.drawRoundedRect(box, 4, 4);

                double rowY = box.top() + kPad;
                for (int i = 0; i < names.size(); ++i) {
                    double rowX = box.left() + kPad;
                    if (colors[i].isValid()) {
                        painter.setPen(Qt::NoPen);
                        painter.setBrush(colors[i]);
                        painter.drawRoundedRect(QRectF(rowX, rowY + (lineHeight - swatch) / 2,
                                                      swatch, swatch), 2, 2);
                        rowX += swatch + 4;
                    }
                    painter.setPen(i == 0 ? PlotStyle::axisText() : PlotStyle::legendText());
                    painter.drawText(QRectF(rowX, rowY, box.right() - kPad - rowX, lineHeight),
                                     Qt::AlignLeft | Qt::AlignVCenter, names[i]);
                    painter.drawText(QRectF(box.left() + kPad, rowY, boxWidth - 2 * kPad, lineHeight),
                                     Qt::AlignRight | Qt::AlignVCenter, values[i]);
                    rowY += lineHeight;
                }
            }
        }
    }

    qint64 frameAtX(double x) const
    {
        if (!m_timeValid || m_timeCount < 2 || m_timeEnd.x() == m_timeStart.x())
            return m_timeFirstFrame;
        const double fraction = qBound(0.0, (x - m_timeStart.x()) / (m_timeEnd.x() - m_timeStart.x()), 1.0);
        const double index = fraction * double(m_timeCount - 1) - m_timeFraction;  // 挪了零头：往回减
        return m_timeFirstFrame + qBound<qint64>(0, qint64(std::llround(index)), qint64(m_timeCount - 1));
    }

    int cursorNear(double x) const
    {
        if (!m_timeValid || !m_window || !m_window->cursorsShown())
            return -1;
        int best = -1;
        double bestDistance = 5.0;
        for (int i = 0; i < 2; ++i) {
            const qint64 frame = m_window->cursorFrame(TimeWindow::Cursor(i));
            if (frame < m_timeFirstFrame || frame >= m_timeFirstFrame + m_timeCount)
                continue;
            const double fraction = (double(frame - m_timeFirstFrame) + m_timeFraction)
                                    / double(qMax<qsizetype>(1, m_timeCount - 1));
            const double frameX = m_timeStart.x() + fraction * (m_timeEnd.x() - m_timeStart.x());
            const double distance = std::abs(frameX - x);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = i;
            }
        }
        return best;
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }
        m_hovering = false;
        setFocus();
        const int cursor = viewTarget == ViewTarget::Time ? cursorNear(event->position().x()) : -1;
        if (cursor >= 0) {
            m_dragCursor = cursor;
            m_activeCursor = TimeWindow::Cursor(cursor);  // 点哪条就选中哪条，键盘微调也跟着它
            setCursor(Qt::SizeHorCursor);
            update();
            event->accept();
            return;
        }
        m_dragCursor = -1;
        m_animating = false;
        m_fitAnimating = false;

        // 时间视角：左键拖波形，不再转 3D。水平拖滚动时间（暂停时），竖直拖平移 Y 轴
        if (viewTarget == ViewTarget::Time) {
            m_timeDrag = TimeDragAxis::Undecided;
            m_timeDragStart = event->position();
            m_timeDragYLow = m_yViewLow;
            m_timeDragYHigh = m_yViewHigh;
            m_timeDragLastX = event->position().x();
            unsetCursor();
            event->accept();
            return;
        }

        // XY 视角也保持住，只有双击才回 3D；这里不做拖动旋转
        if (viewTarget == ViewTarget::XY) {
            event->accept();
            return;
        }

        m_dragging = true;
        m_dragStarted = false;
        m_dragStart = event->position();
        m_lastMouse = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        m_hoverPos = event->position();
        if (m_dragCursor < 0 && m_timeDrag == TimeDragAxis::None && !m_dragging) {
            m_hovering = viewTarget == ViewTarget::Time && m_timeValid;
            if (viewTarget == ViewTarget::Time && m_timeValid
                && cursorNear(event->position().x()) >= 0)
                setCursor(Qt::SizeHorCursor);
            else
                unsetCursor();
            update();
        }
        if (m_dragCursor >= 0) {
            if (m_window)
                m_window->setCursorFrame(TimeWindow::Cursor(m_dragCursor), frameAtX(event->position().x()));
            update();
            event->accept();
            return;
        }
        if (m_timeDrag != TimeDragAxis::None) {
            const QPointF moved = event->position() - m_timeDragStart;
            if (m_timeDrag == TimeDragAxis::Undecided) {
                if (moved.manhattanLength() < 4.0)
                    return;
                m_timeDrag = std::abs(moved.x()) > std::abs(moved.y())
                                 ? TimeDragAxis::Horizontal
                                 : TimeDragAxis::Vertical;
                setCursor(m_timeDrag == TimeDragAxis::Horizontal ? Qt::SizeHorCursor
                                                                  : Qt::SizeVerCursor);
            }

            if (m_timeDrag == TimeDragAxis::Vertical) {
                const double plotHeight = (m_timeBottomY - m_timeTopY) > 1.0
                                              ? (m_timeBottomY - m_timeTopY)
                                              : double(height());
                const double shift = moved.y() / plotHeight * (m_timeDragYHigh - m_timeDragYLow);
                m_yManualLow = m_timeDragYLow + shift;
                m_yManualHigh = m_timeDragYHigh + shift;
                m_yManual = true;
                m_yZoom.stop();  // 拖动平移直接跟手：停掉还没走完的缩放过渡
                axisFitted = false;
                update();
            } else if (m_window) {
                if (!m_window->isPaused())  // 没暂停先暂停，跟拖底部时间轴一样(断开连接后也能直接拖)
                    m_window->setPaused(true);
                const double plotWidth = std::abs(m_timeEnd.x() - m_timeStart.x()) > 1.0
                                             ? std::abs(m_timeEnd.x() - m_timeStart.x())
                                             : double(width());
                // 跟波形一样不到一帧也挪(TimeWindow 记着零头)，画面跟着鼠标走
                const double framesPerPixel =
                    double(qMax<qsizetype>(1, m_window->currentRange().count - 1)) / plotWidth;
                m_window->scrollByFrames((event->position().x() - m_timeDragLastX) * framesPerPixel);
                m_timeDragLastX = event->position().x();
            }
            event->accept();
            return;
        }
        if (!m_dragging) {
            QWidget::mouseMoveEvent(event);
            return;
        }
        if (!m_dragStarted) {
            // 双击时手会轻微抖一下，别把两下之间的 1~2 像素当成拖动。
            // 越过阈值的第一帧只用来“起拖”，不把按下后累计的位移一次性转过去，
            // 否则刚开始拖的那一下会突然跳一个角度
            const QPointF total = event->position() - m_dragStart;
            if (total.manhattanLength() < 3.0) {
                event->accept();
                return;
            }
            m_dragStarted = true;
            m_lastMouse = event->position();
            event->accept();
            return;
        }

        const QPointF delta = event->position() - m_lastMouse;
        m_lastMouse = event->position();
        cameraYaw -= delta.x() * 0.45;
        cameraPitch = qBound(-80.0, cameraPitch + delta.y() * 0.45, 80.0);
        update();
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && m_dragCursor >= 0) {
            m_dragCursor = -1;
            unsetCursor();
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && m_timeDrag != TimeDragAxis::None) {
            m_timeDrag = TimeDragAxis::None;
            unsetCursor();
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && m_dragging) {
            m_dragging = false;
            m_dragStarted = false;
            unsetCursor();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        m_hovering = false;
        update();
        QWidget::leaveEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            QWidget::mouseDoubleClickEvent(event);
            return;
        }

        if (viewTarget == ViewTarget::Free) {
            resetCamera();
        } else if (isViewFitted() || axisFitted) {
            // 当前已经自适应，或刚点过适应：双击直接回 3D
            resetCamera();
        } else {
            // 手动缩放/平移过：第一下先平滑恢复到自适应，下一次双击回 3D
            fitView();
            axisFitted = true;
        }
        event->accept();
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        const int key = event->key();
        if (viewTarget != ViewTarget::Time || !m_window || !m_window->cursorsShown()
            || (key != Qt::Key_Left && key != Qt::Key_Right)) {
            QWidget::keyPressEvent(event);
            return;
        }
        const qint64 step = (event->modifiers() & Qt::ShiftModifier) ? 10 : 1;
        const qint64 frame = m_window->cursorFrame(m_activeCursor);
        m_window->setCursorFrame(m_activeCursor, key == Qt::Key_Left ? frame - step : frame + step);
        event->accept();
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const int delta = event->angleDelta().y();
        if (delta == 0) {
            event->ignore();
            return;
        }

        // 时间视角：滚轮缩放时间轴，跟波形控件一样改 TimeWindow 的显示点数。
        // 底部「显示 N 点」、所有波形和 3D 时间轴会一起同步
        if (viewTarget == ViewTarget::Time && m_window) {
            const bool onYAxis = m_timeValid && event->position().x() <= m_timeStart.x() + 6.0;
            const bool modifier = event->modifiers() & (Qt::AltModifier | Qt::ControlModifier);
            if (modifier || onYAxis) {
                // 和波形一样：Command/Alt + 滚轮，或鼠标在左侧纵轴刻度区，缩 Y 轴
                const double factor = std::pow(kTimeZoomPerNotch, -double(delta) / kNotch);
                const double low = m_yViewLow;
                const double high = m_yViewHigh;
                const double top = m_timeValid ? m_timeTopY : 0.0;
                const double bottom = m_timeValid ? m_timeBottomY : double(height());
                const double t = qBound(0.0, (event->position().y() - top) / std::max(1.0, bottom - top), 1.0);
                const double center = high - t * (high - low);
                // 平滑缩放(ZoomSmoother)：滚一格只定目标，画的时候往目标靠；连着滚在目标上接着缩放。
                // 设置里关了纵轴平滑就一下到位
                if (!m_yZoom.zoom(low, high, center, factor)) {
                    event->accept();
                    return;
                }
                if (!m_yManual) {  // 从自动切到手动：从现在看到的范围开始滑
                    m_yManualLow = low;
                    m_yManualHigh = high;
                }
                if (!Smoothing::axis()) {
                    m_yManualLow = m_yZoom.targetLow();
                    m_yManualHigh = m_yZoom.targetHigh();
                    m_yZoom.stop();
                }
                m_yManual = true;
                axisFitted = false;
                update();
                event->accept();
                return;
            }

            // 普通滚轮：缩时间轴，跟波形同一套(TimeWindow::zoomBy：平滑过渡，暂停时以鼠标为中心)
            const double factor = std::pow(kTimeZoomPerNotch, -double(delta) / kNotch);
            const double span = m_timeEnd.x() - m_timeStart.x();
            const double ratio = m_timeValid && std::abs(span) > 1.0
                                     ? (event->position().x() - m_timeStart.x()) / span
                                     : 1.0;
            m_window->zoomBy(factor, ratio);
            event->accept();
            return;
        }

        // 3D / XY 视角：Command(mac) / Ctrl(Windows) + 滚轮调时间轴，
        // 普通滚轮仍然缩放相机
        if (viewTarget != ViewTarget::Time && m_window
            && (event->modifiers() & Qt::ControlModifier)) {
            const double factor = std::pow(kTimeZoomPerNotch, -double(delta) / kNotch);
            m_window->zoomBy(factor, 1.0);  // 3D 里没有横轴可指：以最新的一头为中心，同样平滑过渡
            event->accept();
            return;
        }

        m_fitAnimating = false;
        if (m_orthoMix < 0.5)
            m_perspectiveZoom = qBound(0.5, m_perspectiveZoom * std::exp(delta / 900.0), 3.0);
        else
            m_orthoZoom = qBound(0.5, m_orthoZoom * std::exp(delta / 900.0), 2.5);
        axisFitted = false;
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
        if (viewTarget == ViewTarget::Time)
            return;  // 时间视角底部要给帧号刻度让位
        QFont font = painter.font();
        font.setPixelSize(9);
        painter.setFont(font);
        QColor hint = Theme::color(QStringLiteral("mutedText"));
        hint.setAlpha(170);
        painter.setPen(hint);
        QString text = tr("拖动旋转 · 滚轮缩放 · Ctrl/⌘+滚轮缩时间 · 双击复位");
        if (viewTarget != ViewTarget::Free)
            text = (axisFitted || isViewFitted()) ? tr("双击回 3D · 拖动旋转")
                                                  : tr("双击适应范围 · 再双击回 3D");
        painter.drawText(QRectF(6, height() - 20, width() - 12, 16),
                         Qt::AlignRight | Qt::AlignBottom, text);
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
        const double xWidth = metrics.horizontalAdvance(xText);
        const double yWidth = metrics.horizontalAdvance(yText);
        const double timeWidth = metrics.horizontalAdvance(timeLine);
        const double gap = 10;
        const double width = xWidth + yWidth + timeWidth + gap * 2 + 14;
        const double height = metrics.height() + 8;
        const QRectF box(6, 4, width, height);
        painter.setPen(Qt::NoPen);
        painter.setBrush(PlotStyle::overlayBackground());
        painter.drawRoundedRect(box, 4, 4);
        const double textTop = box.top() + 4;
        double x = box.left() + 7;
        painter.setPen(xInfo->color);
        painter.drawText(QRectF(x, textTop, xWidth, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, xText);
        x += xWidth + gap;
        painter.setPen(yInfo->color);
        painter.drawText(QRectF(x, textTop, yWidth, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, yText);
        x += yWidth + gap;
        painter.setPen(PlotStyle::axisText());
        painter.drawText(QRectF(x, textTop, timeWidth, metrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, timeLine);

        if (viewTarget == ViewTarget::Time && m_window && m_window->isPaused()) {
            const QString pauseText = tr("已暂停");
            const double pauseWidth = metrics.horizontalAdvance(pauseText) + 14;
            QRectF tag(box.right() + 10, box.top(), pauseWidth, box.height());
            if (tag.right() > this->width() - 40)
                tag.moveRight(this->width() - 40);
            painter.setPen(Qt::NoPen);
            painter.setBrush(PlotStyle::overlayBackground());
            painter.drawRoundedRect(tag, 4, 4);
            painter.setPen(PlotStyle::pausedText());
            painter.drawText(tag, Qt::AlignCenter, pauseText);
        }
    }

    ChannelStore *m_store;
    TimeWindow *m_window;
    FrameRateMeter *m_rateMeter;
    AxisSmoother m_xSmoother;
    AxisSmoother m_ySmoother;
    struct Pose
    {
        double yaw;
        double pitch;
        double ortho;
    };

    void animateTo(double yaw, double pitch, double ortho)
    {
        stepAnimation();
        m_fitAnimating = false;
        double targetYaw = yaw;
        double delta = targetYaw - cameraYaw;
        while (delta > 180.0)
            delta -= 360.0;
        while (delta < -180.0)
            delta += 360.0;
        m_animFrom = {cameraYaw, cameraPitch, m_orthoMix};
        m_animTo = {cameraYaw + delta, pitch, ortho};
        m_animating = true;
        m_animClock.restart();
        update();
    }

    void fitView()
    {
        if (m_yManual) {
            // 从手动 Y 平滑回到自动：把 smoother 当前值设成手动范围，
            // 目标仍是数据自动范围，下一帧开始滑过去，不瞬间跳
            m_ySmoother.setCurrent(m_yManualLow, m_yManualHigh);
            m_yManual = false;
            m_yZoom.stop();
        m_yZoom.stop();
        }
        m_fitFromZoom = m_orthoZoom;
        m_fitFromPerspective = m_perspectiveZoom;
        m_fitFromDistance = cameraDistance;
        m_fitClock.restart();
        m_fitAnimating = true;
        update();
    }

    void stepFitAnimation()
    {
        if (!m_fitAnimating)
            return;
        const double t = qBound(0.0, double(m_fitClock.elapsed()) / 300.0, 1.0);
        const double eased = t * t * (3.0 - 2.0 * t);
        m_orthoZoom = m_fitFromZoom + (1.0 - m_fitFromZoom) * eased;
        m_perspectiveZoom = m_fitFromPerspective + (1.0 - m_fitFromPerspective) * eased;
        cameraDistance = m_fitFromDistance + (7.0 - m_fitFromDistance) * eased;
        if (t >= 1.0) {
            m_orthoZoom = 1.0;
            m_perspectiveZoom = 1.0;
            cameraDistance = 7.0;
            m_fitAnimating = false;
        }
    }

    void stepAnimation()
    {
        if (!m_animating)
            return;
        const double t = qBound(0.0, double(m_animClock.elapsed()) / 340.0, 1.0);
        const double eased = t * t * (3.0 - 2.0 * t);  // smoothstep：两头慢、中间快
        cameraYaw = m_animFrom.yaw + (m_animTo.yaw - m_animFrom.yaw) * eased;
        cameraPitch = m_animFrom.pitch + (m_animTo.pitch - m_animFrom.pitch) * eased;
        m_orthoMix = m_animFrom.ortho + (m_animTo.ortho - m_animFrom.ortho) * eased;
        if (t >= 1.0) {
            m_animating = false;
            if (m_pendingFree) {
                m_pendingFree = false;
                viewTarget = ViewTarget::Free;
            }
        }
    }

    ViewTarget viewTarget = ViewTarget::Free;
    bool axisFitted = false;
    QElapsedTimer m_paintClock;
    Pose m_animFrom{35.0, 20.0, 0.0};
    Pose m_animTo{35.0, 20.0, 0.0};
    bool m_animating = false;
    bool m_pendingFree = false;
    bool m_autoAnimating = false;
    QElapsedTimer m_animClock;
    bool m_fitAnimating = false;
    QElapsedTimer m_fitClock;
    double m_fitFromZoom = 1.0;
    double m_fitFromPerspective = 1.0;
    double m_fitFromDistance = 7.0;
    double m_orthoMix = 0.0;
    double m_orthoZoom = 1.0;
    double m_perspectiveZoom = 1.0;
    bool m_dragging = false;
    bool m_dragStarted = false;
    QPointF m_dragStart;
    QPointF m_lastMouse;
    QPointF m_timeStart;
    QPointF m_timeEnd;
    TimeWindow::Cursor m_activeCursor = TimeWindow::CursorB;
    qint64 m_timeFirstFrame = 0;
    double m_timeFraction = 0.0;  // 时间轴视角里往回拖的零头(帧)，画面整体往右挪这么多
    qsizetype m_timeCount = 0;
    bool m_timeValid = false;
    double m_timeTopY = 0.0;
    double m_timeBottomY = 1.0;
    bool m_yManual = false;
    ZoomSmoother m_yZoom;  // 时间轴视角滚轮缩放 Y 的平滑过渡
    double m_yManualLow = 0.0;
    double m_yManualHigh = 1.0;
    double m_yViewLow = 0.0;
    double m_yViewHigh = 1.0;
    QPointF m_hoverPos;
    bool m_hovering = false;
    int m_dragCursor = -1;
    TimeDragAxis m_timeDrag = TimeDragAxis::None;
    QPointF m_timeDragStart;
    double m_timeDragYLow = 0.0;
    double m_timeDragYHigh = 1.0;
    double m_timeDragLastX = 0.0;

    struct SceneKey
    {
        QSize size;
        qreal dpr = 1.0;
        int xChannel = 0;
        int yChannel = 0;
        QString xName;
        QString yName;
        QRgb xColor = 0;
        QRgb yColor = 0;
        QRgb bgColor = 0;
        QRgb gridColor = 0;
        QRgb axisColor = 0;
        QRgb trailColor = 0;
        qint64 totalFrames = 0;
        quint64 rewriteRevision = 0;
        qsizetype rangeFirst = 0;
        qsizetype rangeCount = 0;
        qint64 rangeFirstFrame = 0;
        double fraction = 0.0;
        quint64 xRev = 0;
        quint64 yRev = 0;
        int viewTarget = 0;
        double yaw = 0.0;
        double pitch = 0.0;
        double distance = 0.0;
        double orthoMix = 0.0;
        double orthoZoom = 1.0;
        double perspZoom = 1.0;
        bool yManual = false;
        double yManualLow = 0.0;
        double yManualHigh = 0.0;
        QString newestText;
        bool hasInterval = false;
        double dt = 0.0;

        bool operator==(const SceneKey &o) const
        {
            return size == o.size && dpr == o.dpr && xChannel == o.xChannel && yChannel == o.yChannel
                   && xName == o.xName && yName == o.yName && xColor == o.xColor && yColor == o.yColor
                   && bgColor == o.bgColor && gridColor == o.gridColor && axisColor == o.axisColor
                   && trailColor == o.trailColor && totalFrames == o.totalFrames
                   && rewriteRevision == o.rewriteRevision && rangeFirst == o.rangeFirst
                   && rangeCount == o.rangeCount && rangeFirstFrame == o.rangeFirstFrame
                   && fraction == o.fraction && xRev == o.xRev && yRev == o.yRev
                   && viewTarget == o.viewTarget && yaw == o.yaw && pitch == o.pitch
                   && distance == o.distance && orthoMix == o.orthoMix && orthoZoom == o.orthoZoom
                   && perspZoom == o.perspZoom && yManual == o.yManual
                   && yManualLow == o.yManualLow && yManualHigh == o.yManualHigh
                   && newestText == o.newestText && hasInterval == o.hasInterval && dt == o.dt;
        }
    };

    std::vector<Model3D::Vec3> m_points;
    std::vector<QPointF> m_screenPoints;
    std::vector<unsigned char> m_visible;
    QImage m_sceneCache;
    SceneKey m_sceneKey;
    bool m_sceneValid = false;
    double m_cachedXOrigin = 0.0;
};

TrajectoryTile::TrajectoryTile(const QString &title, ChannelStore *store, TimeWindow *window,
                               FrameRateMeter *rateMeter, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_window(window)
    , m_rateMeter(rateMeter)
    , m_view(new TrajectoryView(store, window, rateMeter, this))
{
    enableSettings();

    auto *content = new QWidget(this);
    auto *grid = new QGridLayout(content);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);
    grid->addWidget(m_view, 0, 0);

    // 按钮浮在画布右上角，不占画布高度；右边留 34px 避开控件的关闭按钮
    m_buttonBar = new QWidget(content);
    m_buttonBar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *barLayout = new QHBoxLayout(m_buttonBar);
    barLayout->setContentsMargins(0, 6, 34, 0);
    barLayout->setSpacing(6);

    auto *xyButton = new QPushButton(tr("XY 视角"), m_buttonBar);
    auto *timeButton = new QPushButton(tr("时间轴视角"), m_buttonBar);
    for (QPushButton *button : {xyButton, timeButton}) {
        button->setProperty("role", "viewButton");
        button->setFixedHeight(26);
        button->setCursor(Qt::PointingHandCursor);
        barLayout->addWidget(button);
    }
    xyButton->setToolTip(tr("正对 X-Y 平面，时间方向压扁"));
    timeButton->setToolTip(tr("时间横向、Y 竖向；X 方向变成深度"));
    connect(xyButton, &QPushButton::clicked, this, [this] { m_view->setViewXY(); });
    connect(timeButton, &QPushButton::clicked, this, [this] { m_view->setViewTime(); });

    m_buttonOpacity = new QGraphicsOpacityEffect(m_buttonBar);
    m_buttonOpacity->setOpacity(0.0);
    m_buttonBar->setGraphicsEffect(m_buttonOpacity);
    m_buttonBar->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    m_buttonFade = new QPropertyAnimation(m_buttonOpacity, "opacity", this);
    m_buttonFade->setDuration(140);

    m_view->setObjectName(QStringLiteral("trajectoryView"));
    m_view->setMouseTracking(true);
    setContent(content);

    m_hoverTimer = new QTimer(this);
    m_hoverTimer->setInterval(80);
    connect(m_hoverTimer, &QTimer::timeout, this, &TrajectoryTile::updateButtonVisibility);

    m_timer = new QTimer(this);
    m_timer->setInterval(16);
    connect(m_timer, &QTimer::timeout, this, [this] {
        if (!isVisible())
            return;
        const qint64 total = m_store->totalFrames();
        const quint64 rewrite = m_store->rewriteRevision();
        const bool paused = m_window && m_window->isPaused();
        const bool newData = !paused && (total != m_lastPaintedFrames || rewrite != m_lastRewrite);
        if (!newData && !m_view->needsContinuousUpdate())
            return;
        m_lastPaintedFrames = total;
        m_lastRewrite = rewrite;
        m_view->update();
    });
    if (m_window) {
        connect(m_window, &TimeWindow::changed, m_view, qOverload<>(&QWidget::update));
        connect(m_window, &TimeWindow::transitionStep, m_view, qOverload<>(&QWidget::update));
    }
    connect(m_store, &ChannelStore::channelsChanged, m_view, qOverload<>(&QWidget::update));
    connect(m_store, &ChannelStore::channelsChanged, this, [this] { refreshTitle(); });
    refreshTitle();
}

void TrajectoryTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_lastPaintedFrames = -1;
    if (m_hoverTimer)
        m_hoverTimer->start();
    if (m_timer)
        m_timer->start();
    updateButtonVisibility();
    m_view->update();
}

void TrajectoryTile::hideEvent(QHideEvent *event)
{
    if (m_hoverTimer)
        m_hoverTimer->stop();
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

QString TrajectoryTile::titleText() const
{
    QStringList parts;
    const int x = m_view->xChannel;
    const int y = m_view->yChannel;
    for (const int channel : {x, y}) {
        if (channel < 0 || channel >= m_store->count()) {
            parts << QStringLiteral("CH%1").arg(channel);
            continue;
        }
        if (channel == y && x == y && parts.size() > 1)
            continue;
        const ChannelStore::Channel &info = m_store->channel(channel);
        parts << QStringLiteral("<span style=\"color:%1\">■</span>&nbsp;%2")
                     .arg(info.color.name(), info.name.toHtmlEscaped());
    }
    return parts.join(QStringLiteral("&nbsp;&nbsp;&nbsp;"));
}

void TrajectoryTile::titleSizeChanged(const QSize &size)
{
    Q_UNUSED(size);
    placeButtonBar();
}

void TrajectoryTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    placeButtonBar();
}

void TrajectoryTile::placeButtonBar()
{
    if (!m_buttonBar)
        return;
    m_buttonBar->adjustSize();
    QWidget *host = m_buttonBar->parentWidget();
    if (!host)
        return;
    const int barWidth = m_buttonBar->width();
    const int x = qMax(0, host->width() - barWidth);
    const QPoint titlePos = titlePosition(titleSize());
    const QPoint hostOrigin = host->mapTo(this, QPoint(0, 0));
    // 标题位置是 Tile 坐标，按钮条挂在内容层；减掉内容层偏移，才能算同一行 / 下一行
    const int titleRightInHost = titlePos.x() + titleSize().width() - hostOrigin.x();
    const int titleBottomInHost = titlePos.y() + titleSize().height() - hostOrigin.y();
    const bool fits = x >= titleRightInHost + 12;
    // 按钮条自己有上边距，减掉后按钮顶边正好在标题下沿 2px
    const int topMargin = m_buttonBar->layout() ? m_buttonBar->layout()->contentsMargins().top() : 0;
    const int y = fits ? 0 : qMax(0, titleBottomInHost - topMargin + 2);
    m_buttonBar->move(x, y);
    m_buttonBar->show();
    m_buttonBar->raise();
}

QRect TrajectoryTile::titleHotZone() const
{
    return QRect(titlePosition(titleSize()), titleSize()).adjusted(-6, -6, 6, 6);
}

void TrajectoryTile::updateButtonVisibility()
{
    if (!isVisible() || !m_view || !m_buttonBar)
        return;

    // 控件宽度可能在构造 / 首次布局后才定下来；每次刷新都重新摆一次
    placeButtonBar();
    const QPoint pos = mapFromGlobal(QCursor::pos());
    const bool inside = rect().contains(pos);
    const bool nearTitle = titleHotZone().contains(pos);
    const QRect buttonHotspot = QRect(m_buttonBar->mapTo(this, QPoint(0, 0)),
                                      m_buttonBar->size()).adjusted(-8, -8, 8, 8);
    const bool nearButtons = buttonHotspot.contains(pos);
    const bool visible = !inside || nearTitle || nearButtons;

    // 标题标签和右上角按钮用同一套显隐规则：一起出现、一起消失
    setTitleSuppressed(!visible);
    if (visible)
        showViewButtons();
    else
        hideViewButtons();
}

void TrajectoryTile::showViewButtons()
{
    if (!m_buttonBar)
        return;
    // 透明但还看得见（淡出到一半又移回来）时必须继续，把鼠标穿透关掉，
    // 不能只看透明度就 return，不然按钮显示着却点不到
    if (m_buttonOpacity->opacity() >= 0.995
        && !m_buttonBar->testAttribute(Qt::WA_TransparentForMouseEvents))
        return;
    if (m_buttonFade->state() == QAbstractAnimation::Running
        && m_buttonFade->endValue().toDouble() >= 0.99
        && !m_buttonBar->testAttribute(Qt::WA_TransparentForMouseEvents))
        return;

    m_buttonFade->stop();
    m_buttonBar->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    m_buttonFade->setStartValue(m_buttonOpacity->opacity());
    m_buttonFade->setEndValue(1.0);
    m_buttonFade->start();
}

void TrajectoryTile::hideViewButtons()
{
    if (!m_buttonBar || m_buttonOpacity->opacity() <= 0.005)
        return;
    if (m_buttonFade->state() == QAbstractAnimation::Running
        && m_buttonFade->endValue().toDouble() <= 0.01)
        return;

    m_buttonFade->stop();
    m_buttonBar->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_buttonFade->setStartValue(m_buttonOpacity->opacity());
    m_buttonFade->setEndValue(0.0);
    m_buttonFade->start();
}

void TrajectoryTile::fillContextMenu(QMenu *menu)
{
    QAction *cursors = menu->addAction(tr("测量游标"));
    cursors->setCheckable(true);
    cursors->setEnabled(m_window != nullptr);
    cursors->setChecked(m_window && m_window->cursorsShown());
    connect(cursors, &QAction::toggled, this, [this](bool on) {
        if (!m_window)
            return;
        if (on)
            m_view->ensureTimeView();  // 测量线只在时间视角画，打开时自动切过去
        m_window->setCursorsShown(on);
    });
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

    auto *hint = new QLabel(tr("时间轴跟随工作台底部的「显示 N 点」、暂停和时间滑块；\n"
                               "这里只设置 X / Y 通道。鼠标拖动旋转，滚轮缩放，双击复位。"), &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("X 通道"), xBox);
    form->addRow(tr("Y 通道"), yBox);
    form->addRow(hint);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->xChannel = xBox->currentData().toInt();
    m_view->yChannel = yBox->currentData().toInt();
    m_view->resetAutoRange();
    refreshTitle();
}

QJsonObject TrajectoryTile::saveSettings() const
{
    return {{"x", m_view->xChannel},
            {"y", m_view->yChannel}};
}

void TrajectoryTile::loadSettings(const QJsonObject &settings)
{
    m_view->xChannel = qMax(0, settings.value("x").toInt(0));
    m_view->yChannel = qMax(0, settings.value("y").toInt(1));
    m_view->resetAutoRange();
    refreshTitle();
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void TrajectoryTile::channelRemoved(int index)
{
    m_view->xChannel = afterRemoval(m_view->xChannel, index, m_view->xChannel);
    m_view->yChannel = afterRemoval(m_view->yChannel, index, m_view->yChannel);
    refreshTitle();
    update();
}

void TrajectoryTile::channelInserted(int index)
{
    m_view->xChannel = afterInsertion(m_view->xChannel, index);
    m_view->yChannel = afterInsertion(m_view->yChannel, index);
    refreshTitle();
    update();
}
