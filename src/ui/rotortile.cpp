#include "ui/rotortile.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QImage>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "ui/helptext.h"
#include "ui/model3dgpurenderer.h"
#include "ui/plotstyle.h"
#include "ui/theme.h"

namespace {

QColor color(const char *key) { return Theme::color(QString::fromLatin1(key)); }

// 角度(度，0° 在 3 点钟方向、逆时针为正，跟数学课本一样)→ 屏幕上的方向(屏幕 y 朝下，sin 取负)
QPointF direction(double degrees)
{
    const double radians = qDegreesToRadians(degrees);
    return {std::cos(radians), -std::sin(radians)};
}

const char *const kUnitNames[] = {"rad", "deg", "counts"};

} // namespace

// 只管画：数据都从 RotorTile 现取
class RotorView : public QWidget
{
public:
    explicit RotorView(RotorTile *tile)
        : QWidget(tile), m_tile(tile)
    {
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const RotorTile::Settings &s = m_tile->m_settings;
        const ChannelStore *store = m_tile->m_store;

        const double side = qMin(width(), height()) - 8.0;
        if (side < 60)
            return;
        const QPointF center(width() / 2.0, height() / 2.0);
        const double stator = side / 2.0 * 0.86;    // 定子内圈(刻度在它外面)
        const double rotor = stator * 0.78;         // 转子外圈
        const double magnetDepth = rotor * 0.16;    // 磁钢厚度
        const bool mechanical = s.display == RotorAngle::Kind::Mechanical;
        const int pairs = mechanical ? qMax(1, s.polePairs) : 1;  // 电角度视图按一对极画

        // 转子跟着实测角转；没有实测角跟第一路估计角
        int reference = s.measured;
        if (!std::isfinite(m_tile->displayedAngle(reference)))  // 实测角没选 / 还没数据
            reference = -1;
        for (int i = 0; reference < 0 && i < RotorTile::kMaxEstimates; ++i) {
            if (std::isfinite(m_tile->displayedAngle(s.estimates[i])))
                reference = s.estimates[i];
        }
        const double rotorAngle = reference >= 0 ? m_tile->displayedAngle(reference) : 0.0;

        QFont font = painter.font();
        font.setPixelSize(qMax(9, int(side * 0.04)));
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        if (s.view3d) {
            draw3D(painter, rotorAngle, pairs, side, center);
        } else {
            // 1. 定子：一圈细线，每 30° 一个刻度，0 / 90 / 180 / 270 写字
            painter.setPen(QPen(color("strongBorder"), qMax(1.5, side * 0.008)));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(center, stator, stator);
            for (int deg = 0; deg < 360; deg += 10) {
                const bool major = deg % 30 == 0;
                const QPointF dir = direction(deg);
                painter.setPen(QPen(major ? color("disabledText") : color("border"), major ? 1.2 : 1.0));
                painter.drawLine(center + dir * stator, center + dir * (stator + (major ? side * 0.035 : side * 0.018)));
                if (deg % 90 == 0) {
                    const QString label = QStringLiteral("%1°").arg(deg);
                    const QPointF at = center + dir * (stator + side * 0.035 + metrics.height() * 0.7);
                    painter.setPen(PlotStyle::axisText());
                    painter.drawText(QRectF(at.x() - 30, at.y() - metrics.height() / 2, 60, metrics.height()), Qt::AlignCenter,
                                     label);
                }
            }

            // 2. 转子：圆盘 + 一圈磁钢(N / S 交替)，磁钢中心在 rotorAngle + k × 180° / 极对数
            painter.setPen(QPen(color("cardBorder"), 1.0));
            painter.setBrush(color("tileBg"));
            painter.drawEllipse(center, rotor, rotor);
            const double pitch = 180.0 / pairs;  // 一块磁钢占多少度
            for (int k = 0; k < 2 * pairs; ++k) {
                const double mid = rotorAngle + k * pitch;
                QPainterPath magnet;
                const QRectF outer(center.x() - rotor, center.y() - rotor, 2 * rotor, 2 * rotor);
                const double inner = rotor - magnetDepth;
                const QRectF innerRect(center.x() - inner, center.y() - inner, 2 * inner, 2 * inner);
                const double half = pitch * 0.42;
                magnet.arcMoveTo(outer, mid - half);
                magnet.arcTo(outer, mid - half, 2 * half);
                magnet.arcTo(innerRect, mid + half, -2 * half);
                magnet.closeSubpath();
                painter.setPen(Qt::NoPen);
                painter.setBrush(color(k % 2 == 0 ? "rotorNorth" : "rotorSouth"));
                painter.drawPath(magnet);
                if (rotor * qDegreesToRadians(2 * half) > metrics.height() * 1.4) {  // 磁钢够宽才写 N / S
                    const QPointF at = center + direction(mid) * (rotor - magnetDepth / 2);
                    painter.setPen(color("onAccent"));
                    painter.drawText(QRectF(at.x() - 10, at.y() - metrics.height() / 2, 20, metrics.height()), Qt::AlignCenter,
                                     k % 2 == 0 ? QStringLiteral("N") : QStringLiteral("S"));
                }
            }

            // 3. d / q 轴：d 指向 N 极(转子角度)，q 超前 90° 电角度(机械角视图里是 90° / 极对数)
            auto axis = [&](double degrees, const QString &name, Qt::PenStyle style) {
                const QPointF tip = center + direction(degrees) * (rotor - magnetDepth - 4);
                painter.setPen(QPen(color("text"), qMax(1.2, side * 0.006), style, Qt::RoundCap));
                painter.drawLine(center, tip);
                painter.setPen(color("text"));
                const QPointF label = center + direction(degrees) * (rotor - magnetDepth - 4 - metrics.height());
                painter.drawText(QRectF(label.x() - 10, label.y() - metrics.height() / 2, 20, metrics.height()),
                                 Qt::AlignCenter, name);
            };
            axis(rotorAngle, QStringLiteral("d"), Qt::SolidLine);
            axis(rotorAngle + 90.0 / pairs, QStringLiteral("q"), Qt::DashLine);

            // 4. 每一路一根指针：实测粗、估计细带圆点，颜色跟通道
            auto needle = [&](int channel, bool measured) {
                const double angle = m_tile->displayedAngle(channel);
                if (!std::isfinite(angle))
                    return;
                const QColor c = store->channel(channel).color.isValid() ? store->channel(channel).color : color("accent");
                const QPointF tip = center + direction(angle) * (stator - 2);
                painter.setPen(QPen(c, measured ? qMax(2.5, side * 0.014) : qMax(1.5, side * 0.008), Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(center, tip);
                painter.setPen(Qt::NoPen);
                painter.setBrush(c);
                painter.drawEllipse(tip, measured ? side * 0.012 : side * 0.018, measured ? side * 0.012 : side * 0.018);
            };
            for (int channel : s.estimates)
                needle(channel, false);
            needle(s.measured, true);
            painter.setBrush(color("text"));
            painter.setPen(Qt::NoPen);
            painter.drawEllipse(center, side * 0.012, side * 0.012);

        }

        // 5. 左下角(左上角是控件标题)：每路角度，估计角后面写误差(电角度)
        QStringList lines;
        QList<QColor> colors;
        auto addLine = [&](int channel, int estimate) {
            if (channel < 0 || channel >= store->count())
                return;
            const double angle = m_tile->displayedAngle(channel);
            QString text = QStringLiteral("%1  %2").arg(store->channel(channel).name,
                                                       std::isfinite(angle) ? QStringLiteral("%1°").arg(angle, 0, 'f', 1)
                                                                            : QStringLiteral("—"));
            if (estimate >= 0) {
                const double error = m_tile->errorDegrees(estimate);
                if (std::isfinite(error))
                    text += RotorTile::tr("  误差 %1%2°").arg(error >= 0 ? QStringLiteral("+") : QString())
                                .arg(error, 0, 'f', 1);
            }
            lines << text;
            colors << (store->channel(channel).color.isValid() ? store->channel(channel).color : color("text"));
        };
        addLine(s.measured, -1);
        for (int i = 0; i < RotorTile::kMaxEstimates; ++i)
            addLine(s.estimates[i], i);
        lines << (mechanical ? RotorTile::tr("机械角 · %1 对极").arg(s.polePairs) : RotorTile::tr("电角度"));
        colors << PlotStyle::axisText();
        QFont small = font;
        small.setPixelSize(qMax(9, int(side * 0.038)));
        painter.setFont(small);
        const QFontMetricsF smallMetrics(small);
        double y = height() - 4 - smallMetrics.height() * lines.size();
        for (int i = 0; i < lines.size(); ++i) {
            painter.setPen(colors.at(i));
            painter.drawText(QPointF(6, y + smallMetrics.ascent()), smallMetrics.elidedText(lines.at(i), Qt::ElideRight, width() - 12));
            y += smallMetrics.height();
        }
        if (s.measured < 0 && s.estimates[0] < 0 && s.estimates[1] < 0 && s.estimates[2] < 0) {
            painter.setPen(PlotStyle::axisText());
            painter.drawText(rect(), Qt::AlignCenter, RotorTile::tr("右键「设置…」选角度通道"));
        }
    }

private:
    // 3D：转子刚体网格按极对数缓存，优先由 QRhi 显卡管线离屏渲染；显卡不可用时回退复用多边形缓冲的软件光栅。
    // 静止帧直接复用缓存图像；定子前/后圈与指针仍用 QPainter 绘制以保留遮挡关系
    void draw3D(QPainter &painter, double rotorAngle, int pairs, double side, const QPointF &center)
    {
        using namespace Model3D;
        const RotorTile::Settings &s = m_tile->m_settings;
        const ChannelStore *store = m_tile->m_store;
        const Camera camera = cameraFor(24.0, 20.0, 5.0);
        const double focal = side * 0.42 * 5.0;
        const double statorR = 1.0, rotorR = 0.78, coreR = rotorR * 0.84, halfLength = 0.42;

        auto point = [](double radius, double degrees, double z) {
            const double a = qDegreesToRadians(degrees);
            return Vec3{radius * std::cos(a), radius * std::sin(a), z};
        };
        auto ring = [&](double z) {
            QPolygonF polygon;
            for (int deg = 0; deg <= 360; deg += 6) {
                double x = 0, y = 0;
                if (project(camera, point(statorR, deg, z), focal, center.x(), center.y(), &x, &y, nullptr))
                    polygon << QPointF(x, y);
            }
            return polygon;
        };

        // 后定子环先画（被转子遮挡）
        const double pen = qMax(1.2, side * 0.006);
        painter.setPen(QPen(color("border"), pen));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(ring(-halfLength - 0.05));

        const QColor coreColor = color("strongBorder");
        const QColor shaftColor = color("disabledText");
        const QColor northColor = color("rotorNorth");
        const QColor southColor = color("rotorSouth");

        if (!m_gpuRenderer)
            m_gpuRenderer = std::make_unique<Model3DGpuRenderer>();
        const bool gpuAvailable = m_gpuRenderer->ensureAvailable();
        const qreal dpr = devicePixelRatioF();
        const QSize pixelSize(qMax(1, int(std::lround(width() * dpr))),
                              qMax(1, int(std::lround(height() * dpr))));

        const RotorKey key{pixelSize, dpr, side, rotorAngle, pairs, coreColor.rgb(),
                           shaftColor.rgb(), northColor.rgb(), southColor.rgb(), gpuAvailable};

        bool rotorDrawn = false;
        if (m_rotorCacheValid && m_rotorKey == key && !m_rotorCache.isNull()) {
            painter.drawImage(0, 0, m_rotorCache);
            rotorDrawn = true;
        } else if (gpuAvailable) {
            if (m_gpuMeshPairs != pairs) {
                buildRotorMesh(pairs, rotorR, coreR, halfLength);
                ++m_gpuMeshRevision;
                m_gpuMesh.revision = m_gpuMeshRevision;
                m_gpuRenderer->setMesh(m_gpuMesh);
                m_gpuMeshPairs = pairs;
            }
            Model3DGpuRenderer::RenderParams params;
            params.pixelSize = pixelSize;
            params.camera = camera;
            params.focalPixels = focal * dpr;
            params.roll = -rotorAngle;
            params.pitch = 0.0;
            params.yaw = 0.0;
            params.doubleSided = false;
            params.partColors = {{coreColor, shaftColor, northColor, southColor, coreColor}};
            params.edgeColor = Qt::transparent;
            if (m_gpuRenderer->render(params, &m_rotorCache)) {
                m_rotorCache.setDevicePixelRatio(dpr);
                m_rotorKey = key;
                m_rotorCacheValid = true;
                painter.drawImage(0, 0, m_rotorCache);
                rotorDrawn = true;
            }
        }

        if (!rotorDrawn) {
            const Vec3 light = normalized(Vec3{-0.4, 0.8, 0.6});
            m_cpuFaceCount = 0;
            auto add = [&](const Vec3 &c0, const Vec3 &c1, const Vec3 &c2, const Vec3 &c3,
                           bool isQuad, const QColor &base) {
                const int nCorners = isQuad ? 4 : 3;
                const Vec3 corners[4] = {c0, c1, c2, c3};
                const Vec3 normal = normalized(cross(c1 - c0, c2 - c0));
                Vec3 centroid;
                for (int i = 0; i < nCorners; ++i)
                    centroid = centroid + corners[i];
                centroid = centroid * (1.0 / double(nCorners));
                if (dot(normal, camera.position - centroid) <= 0.0)
                    return;
                if (m_cpuFaceCount >= m_cpuFaces.size())
                    m_cpuFaces.emplace_back();
                CpuFace &face = m_cpuFaces[m_cpuFaceCount];
                face.polygon.resize(nCorners);
                double depth = 0.0;
                for (int i = 0; i < nCorners; ++i) {
                    double x = 0, y = 0, z = 0;
                    if (!project(camera, corners[i], focal, center.x(), center.y(), &x, &y, &z))
                        return;
                    face.polygon[i] = QPointF(x, y);
                    depth += z;
                }
                face.depth = depth / double(nCorners);
                const double shade = 0.5 + 0.5 * std::max(0.0, dot(normal, light));
                face.color = QColor::fromRgbF(float(base.redF() * shade), float(base.greenF() * shade),
                                              float(base.blueF() * shade));
                ++m_cpuFaceCount;
            };
            auto sector = [&](double from, double to, double inner, double outer, double zBack, double zFront,
                              const QColor &base, int steps) {
                const double step = (to - from) / steps;
                for (int i = 0; i < steps; ++i) {
                    const double a0 = from + i * step, a1 = a0 + step;
                    add(point(outer, a0, zBack), point(outer, a1, zBack),
                        point(outer, a1, zFront), point(outer, a0, zFront), true, base);
                    if (inner > 0.0) {
                        add(point(inner, a1, zBack), point(inner, a0, zBack),
                            point(inner, a0, zFront), point(inner, a1, zFront), true, base);
                        add(point(inner, a0, zFront), point(outer, a0, zFront),
                            point(outer, a1, zFront), point(inner, a1, zFront), true, base);
                        add(point(inner, a1, zBack), point(outer, a1, zBack),
                            point(outer, a0, zBack), point(inner, a0, zBack), true, base);
                    } else {
                        add(Vec3{0.0, 0.0, zFront}, point(outer, a0, zFront),
                            point(outer, a1, zFront), Vec3{}, false, base);
                        add(Vec3{0.0, 0.0, zBack}, point(outer, a1, zBack),
                            point(outer, a0, zBack), Vec3{}, false, base);
                    }
                }
                if (inner > 0.0) {
                    add(point(outer, from, zBack), point(outer, from, zFront),
                        point(inner, from, zFront), point(inner, from, zBack), true, base);
                    add(point(inner, to, zBack), point(inner, to, zFront),
                        point(outer, to, zFront), point(outer, to, zBack), true, base);
                }
            };

            sector(0.0, 360.0, 0.0, coreR, -halfLength, halfLength, coreColor, 48);
            sector(0.0, 360.0, 0.0, 0.08, -halfLength - 0.35, halfLength + 0.35, shaftColor, 12);
            const double pitch = 180.0 / pairs;
            for (int k = 0; k < 2 * pairs; ++k) {
                const double mid = rotorAngle + k * pitch;
                const double half = pitch * 0.42;
                sector(mid - half, mid + half, coreR, rotorR, -halfLength, halfLength,
                       k % 2 == 0 ? northColor : southColor, std::max(2, int(pitch / 8)));
            }

            m_faceOrder.resize(m_cpuFaceCount);
            for (size_t i = 0; i < m_cpuFaceCount; ++i)
                m_faceOrder[i] = i;
            std::sort(m_faceOrder.begin(), m_faceOrder.end(),
                      [&](size_t a, size_t b) { return m_cpuFaces[a].depth > m_cpuFaces[b].depth; });

            if (m_rotorCache.isNull() || m_rotorCache.size() != pixelSize
                || m_rotorCache.format() != QImage::Format_ARGB32_Premultiplied) {
                m_rotorCache = QImage(pixelSize, QImage::Format_ARGB32_Premultiplied);
            }
            m_rotorCache.setDevicePixelRatio(dpr);
            m_rotorCache.fill(Qt::transparent);
            QPainter cachePainter(&m_rotorCache);
            cachePainter.setRenderHint(QPainter::Antialiasing);
            for (size_t idx : m_faceOrder) {
                const CpuFace &face = m_cpuFaces[idx];
                cachePainter.setPen(QPen(face.color, 0.8));
                cachePainter.setBrush(face.color);
                cachePainter.drawPolygon(face.polygon);
            }
            cachePainter.end();
            RotorKey cpuKey = key;
            cpuKey.gpu = false;
            m_rotorKey = cpuKey;
            m_rotorCacheValid = true;
            painter.drawImage(0, 0, m_rotorCache);
        }

        const double front = halfLength + 0.05;
        painter.setPen(QPen(color("strongBorder"), pen));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(ring(front));
        for (int deg = 0; deg < 360; deg += 30) {
            double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (project(camera, point(statorR, deg, front), focal, center.x(), center.y(), &x0, &y0, nullptr)
                && project(camera, point(statorR * 1.06, deg, front), focal, center.x(), center.y(), &x1, &y1, nullptr)) {
                painter.setPen(QPen(color("disabledText"), 1.2));
                painter.drawLine(QPointF(x0, y0), QPointF(x1, y1));
            }
        }
        // 指针：前端面上从中心指到定子，实测粗、估计细
        auto needle = [&](int channel, bool measured) {
            const double angle = m_tile->displayedAngle(channel);
            if (!std::isfinite(angle))
                return;
            double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (!project(camera, point(0.0, angle, front + 0.02), focal, center.x(), center.y(), &x0, &y0, nullptr)
                || !project(camera, point(statorR * 0.98, angle, front + 0.02), focal, center.x(), center.y(), &x1, &y1, nullptr))
                return;
            const QColor c = store->channel(channel).color.isValid() ? store->channel(channel).color : color("accent");
            painter.setPen(QPen(c, measured ? qMax(2.5, side * 0.014) : qMax(1.5, side * 0.008), Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(x0, y0), QPointF(x1, y1));
            painter.setPen(Qt::NoPen);
            painter.setBrush(c);
            const double dot = measured ? side * 0.012 : side * 0.018;
            painter.drawEllipse(QPointF(x1, y1), dot, dot);
        };
        for (int channel : s.estimates)
            needle(channel, false);
        needle(s.measured, true);
    }

    void buildRotorMesh(int pairs, double rotorR, double coreR, double halfLength)
    {
        using namespace Model3D;
        m_gpuMesh.triangles.clear();
        m_gpuMesh.edges.clear();
        auto point = [](double radius, double degrees, double z) {
            const double a = qDegreesToRadians(degrees);
            return Vec3{radius * std::cos(a), radius * std::sin(a), z};
        };
        auto emitTri = [&](const Vec3 &a, const Vec3 &b, const Vec3 &c, float part) {
            const Vec3 n = normalized(cross(b - a, c - a));
            auto pushV = [&](const Vec3 &p) {
                m_gpuMesh.triangles.push_back(Model3DGpuRenderer::Vertex{
                    float(p.x), float(p.y), float(p.z),
                    float(n.x), float(n.y), float(n.z), part});
            };
            pushV(a);
            pushV(b);
            pushV(c);
        };
        auto emitQuad = [&](const Vec3 &a, const Vec3 &b, const Vec3 &c, const Vec3 &d, float part) {
            emitTri(a, b, c, part);
            emitTri(a, c, d, part);
        };
        auto sector = [&](double from, double to, double inner, double outer, double zBack, double zFront,
                          float part, int steps) {
            const double step = (to - from) / steps;
            for (int i = 0; i < steps; ++i) {
                const double a0 = from + i * step, a1 = a0 + step;
                emitQuad(point(outer, a0, zBack), point(outer, a1, zBack),
                         point(outer, a1, zFront), point(outer, a0, zFront), part);
                if (inner > 0.0) {
                    emitQuad(point(inner, a1, zBack), point(inner, a0, zBack),
                             point(inner, a0, zFront), point(inner, a1, zFront), part);
                    emitQuad(point(inner, a0, zFront), point(outer, a0, zFront),
                             point(outer, a1, zFront), point(inner, a1, zFront), part);
                    emitQuad(point(inner, a1, zBack), point(outer, a1, zBack),
                             point(outer, a0, zBack), point(inner, a0, zBack), part);
                } else {
                    emitTri(Vec3{0.0, 0.0, zFront}, point(outer, a0, zFront),
                            point(outer, a1, zFront), part);
                    emitTri(Vec3{0.0, 0.0, zBack}, point(outer, a1, zBack),
                            point(outer, a0, zBack), part);
                }
            }
            if (inner > 0.0) {
                emitQuad(point(outer, from, zBack), point(outer, from, zFront),
                         point(inner, from, zFront), point(inner, from, zBack), part);
                emitQuad(point(inner, to, zBack), point(inner, to, zFront),
                         point(outer, to, zFront), point(outer, to, zBack), part);
            }
        };

        sector(0.0, 360.0, 0.0, coreR, -halfLength, halfLength, 0.0f, 48);
        sector(0.0, 360.0, 0.0, 0.08, -halfLength - 0.35, halfLength + 0.35, 1.0f, 12);
        const double pitch = 180.0 / pairs;
        for (int k = 0; k < 2 * pairs; ++k) {
            const double mid = k * pitch;
            const double half = pitch * 0.42;
            sector(mid - half, mid + half, coreR, rotorR, -halfLength, halfLength,
                   k % 2 == 0 ? 2.0f : 3.0f, std::max(2, int(pitch / 8)));
        }
    }

    struct CpuFace
    {
        QPolygonF polygon;
        double depth = 0.0;
        QColor color;
    };

    struct RotorKey
    {
        QSize pixelSize;
        qreal dpr = 1.0;
        double side = 0.0;
        double rotorAngle = 0.0;
        int pairs = 1;
        QRgb coreRgb = 0;
        QRgb shaftRgb = 0;
        QRgb northRgb = 0;
        QRgb southRgb = 0;
        bool gpu = false;

        bool operator==(const RotorKey &o) const
        {
            return pixelSize == o.pixelSize && dpr == o.dpr && side == o.side
                   && rotorAngle == o.rotorAngle && pairs == o.pairs
                   && coreRgb == o.coreRgb && shaftRgb == o.shaftRgb
                   && northRgb == o.northRgb && southRgb == o.southRgb && gpu == o.gpu;
        }
    };

    RotorTile *m_tile;
    std::unique_ptr<Model3DGpuRenderer> m_gpuRenderer;
    Model3DGpuRenderer::MeshData m_gpuMesh;
    int m_gpuMeshPairs = -1;
    quint64 m_gpuMeshRevision = 0;
    QImage m_rotorCache;
    RotorKey m_rotorKey;
    bool m_rotorCacheValid = false;
    std::vector<CpuFace> m_cpuFaces;
    size_t m_cpuFaceCount = 0;
    std::vector<size_t> m_faceOrder;
};

RotorTile::RotorTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent), m_store(store), m_view(new RotorView(this))
{
    m_view->setCursor(Qt::OpenHandCursor);
    enableSettings();
    setContent(m_view);
    m_timer = new QTimer(this);
    m_timer->setInterval(16);
    connect(m_timer, &QTimer::timeout, this, &RotorTile::refresh);
    connect(m_store, &ChannelStore::channelsChanged, this, [this] {
        m_lastFrames = -1;
        if (isVisible())
            m_view->update();
    });
}

void RotorTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_lastFrames = -1;
    m_timer->start();
    refresh();
}

void RotorTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
}

void RotorTile::refresh()
{
    if (!isVisible())
        return;
    // 画面那一刻的帧编号：暂停时新数据进来不变就不重画，往回翻看时跟着变
    const qint64 frames = m_store->totalFrames() - displayLag();
    const quint64 rewrite = m_store->rewriteRevision();
    if (frames == m_lastFrames && rewrite == m_lastRewrite)
        return;
    m_lastFrames = frames;
    m_lastRewrite = rewrite;
    m_view->update();
}

double RotorTile::electricalAngle(int channel) const
{
    if (channel < 0 || channel >= m_store->count())
        return std::nan("");
    const float value = m_store->displayValue(channel, displayLag());
    if (!std::isfinite(value))
        return std::nan("");
    const double degrees = RotorAngle::toDegrees(double(value), m_settings.unit, m_settings.fullScale);
    return RotorAngle::convert(degrees, m_settings.input, RotorAngle::Kind::Electrical, m_settings.polePairs);
}

double RotorTile::displayedAngle(int channel) const
{
    if (channel < 0 || channel >= m_store->count())
        return std::nan("");
    const float value = m_store->displayValue(channel, displayLag());
    if (!std::isfinite(value))
        return std::nan("");
    const double degrees = RotorAngle::toDegrees(double(value), m_settings.unit, m_settings.fullScale);
    return RotorAngle::convert(degrees, m_settings.input, m_settings.display, m_settings.polePairs);
}

double RotorTile::errorDegrees(int estimate) const
{
    if (estimate < 0 || estimate >= kMaxEstimates)
        return std::nan("");
    return RotorAngle::wrap180(electricalAngle(m_settings.estimates[estimate]) - electricalAngle(m_settings.measured));
}

void RotorTile::setSettings(const Settings &settings)
{
    m_settings = settings;
    m_settings.polePairs = qBound(1, m_settings.polePairs, 256);
    if (!(m_settings.fullScale > 0.0))
        m_settings.fullScale = 4096.0;
    m_view->update();
}

void RotorTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("转子角度设置"));
    auto channelBox = [&](int current) {
        auto *box = new QComboBox(&dialog);
        box->addItem(tr("不使用"), -1);
        for (int i = 0; i < m_store->count(); ++i)
            box->addItem(QStringLiteral("%1  (%2)").arg(m_store->channel(i).name, m_store->channel(i).displayAddress()), i);
        box->setCurrentIndex(qMax(0, box->findData(current)));
        return box;
    };
    auto *measured = channelBox(m_settings.measured);
    measured->setObjectName(QStringLiteral("rotorMeasured"));
    QComboBox *estimates[kMaxEstimates];
    for (int i = 0; i < kMaxEstimates; ++i)
        estimates[i] = channelBox(m_settings.estimates[i]);

    auto *unit = new QComboBox(&dialog);
    unit->addItem(tr("弧度"), int(RotorAngle::Unit::Radians));
    unit->addItem(tr("度"), int(RotorAngle::Unit::Degrees));
    unit->addItem(tr("计数(编码器)"), int(RotorAngle::Unit::Counts));
    unit->setCurrentIndex(unit->findData(int(m_settings.unit)));
    auto *fullScale = new QDoubleSpinBox(&dialog);
    fullScale->setRange(1, 1e9);
    fullScale->setDecimals(0);
    fullScale->setValue(m_settings.fullScale);
    fullScale->setSuffix(tr(" / 圈"));
    auto updateScale = [=] { fullScale->setEnabled(unit->currentData().toInt() == int(RotorAngle::Unit::Counts)); };
    connect(unit, &QComboBox::currentIndexChanged, &dialog, updateScale);
    updateScale();

    auto kindBox = [&](RotorAngle::Kind current) {
        auto *box = new QComboBox(&dialog);
        box->addItem(tr("电角度"), int(RotorAngle::Kind::Electrical));
        box->addItem(tr("机械角"), int(RotorAngle::Kind::Mechanical));
        box->setCurrentIndex(box->findData(int(current)));
        return box;
    };
    auto *input = kindBox(m_settings.input);
    auto *display = kindBox(m_settings.display);
    auto *pairs = new QSpinBox(&dialog);
    pairs->setRange(1, 256);
    pairs->setValue(m_settings.polePairs);
    auto *view = new QComboBox(&dialog);
    view->addItem(tr("2D 截面"), false);
    view->addItem(tr("3D 转子"), true);
    view->setCurrentIndex(m_settings.view3d ? 1 : 0);
    auto *hint = new QLabel(tr("电角度 = 机械角 × 极对数。设备发电角度、显示成机械角时，只能确定在一对极的范围里(第一对极上画)。\n"
                               "误差都按电角度算，绕一圈取近的那边(−180° ~ 180°)"),
                            &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("实测角(编码器)"), measured);
    for (int i = 0; i < kMaxEstimates; ++i)
        form->addRow(tr("估计角 %1").arg(i + 1), estimates[i]);
    form->addRow(tr("单位"), unit);
    form->addRow(tr("每圈计数"), fullScale);
    form->addRow(tr("输入角度类型"), input);
    form->addRow(tr("极对数"), pairs);
    form->addRow(tr("显示角度类型"), display);
    form->addRow(tr("视图"), view);
    form->addRow(hint);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    Settings s;
    s.measured = measured->currentData().toInt();
    for (int i = 0; i < kMaxEstimates; ++i)
        s.estimates[i] = estimates[i]->currentData().toInt();
    s.unit = RotorAngle::Unit(unit->currentData().toInt());
    s.fullScale = fullScale->value();
    s.input = RotorAngle::Kind(input->currentData().toInt());
    s.display = RotorAngle::Kind(display->currentData().toInt());
    s.polePairs = pairs->value();
    s.view3d = view->currentData().toBool();
    setSettings(s);
}

void RotorTile::fillContextMenu(QMenu *menu)
{
    QAction *view = menu->addAction(tr("3D 视图"));
    view->setCheckable(true);
    view->setChecked(m_settings.view3d);
    view->setToolTip(tr("转子画成一段圆柱(铁芯、磁钢、轴)斜着看；不勾是 2D 截面"));
    connect(view, &QAction::toggled, this, [this](bool on) {
        Settings s = m_settings;
        s.view3d = on;
        setSettings(s);
    });
}

// {"measured": 0, "estimates": [1, -1, -1], "unit": "rad", "fullScale": 4096,
//  "input": "electrical", "display": "mechanical", "polePairs": 4}
QJsonObject RotorTile::saveSettings() const
{
    QJsonArray estimates;
    for (int channel : m_settings.estimates)
        estimates.append(channel);
    return {{"measured", m_settings.measured},
            {"estimates", estimates},
            {"unit", QLatin1String(kUnitNames[int(m_settings.unit)])},
            {"fullScale", m_settings.fullScale},
            {"input", m_settings.input == RotorAngle::Kind::Mechanical ? "mechanical" : "electrical"},
            {"display", m_settings.display == RotorAngle::Kind::Mechanical ? "mechanical" : "electrical"},
            {"polePairs", m_settings.polePairs},
            {"view", m_settings.view3d ? "3d" : "2d"}};  // 老布局没有：2D
}

void RotorTile::loadSettings(const QJsonObject &json)
{
    Settings s;
    s.measured = json.value("measured").toInt(-1);
    const QJsonArray estimates = json.value("estimates").toArray();
    for (int i = 0; i < kMaxEstimates; ++i)
        s.estimates[i] = estimates.at(i).toInt(-1);
    const QString unit = json.value("unit").toString();
    for (int i = 0; i < 3; ++i) {
        if (unit == QLatin1String(kUnitNames[i]))
            s.unit = RotorAngle::Unit(i);
    }
    s.fullScale = json.value("fullScale").toDouble(4096.0);
    s.input = json.value("input").toString() == QLatin1String("mechanical") ? RotorAngle::Kind::Mechanical
                                                                         : RotorAngle::Kind::Electrical;
    s.display = json.value("display").toString() == QLatin1String("mechanical") ? RotorAngle::Kind::Mechanical
                                                                             : RotorAngle::Kind::Electrical;
    s.polePairs = json.value("polePairs").toInt(4);
    s.view3d = json.value("view").toString() == QLatin1String("3d");
    setSettings(s);
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪；删的正好是选的那一路就不用了(-1)
void RotorTile::channelRemoved(int index)
{
    m_settings.measured = afterRemoval(m_settings.measured, index, -1);
    for (int &channel : m_settings.estimates)
        channel = afterRemoval(channel, index, -1);
    m_view->update();
}

void RotorTile::channelInserted(int index)
{
    if (m_settings.measured >= 0)
        m_settings.measured = afterInsertion(m_settings.measured, index);
    for (int &channel : m_settings.estimates) {
        if (channel >= 0)
            channel = afterInsertion(channel, index);
    }
    m_view->update();
}
