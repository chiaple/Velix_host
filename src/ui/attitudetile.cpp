#include "ui/attitudetile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QStandardPaths>
#include <QPushButton>
#include <QRadialGradient>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <vector>

#include "analysis/attitudemath.h"
#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "data/modelmesh.h"
#include "ui/theme.h"

namespace {

using Model3D::Vec3;

constexpr double kPi = 3.14159265358979323846;

// 模型分成几个部分，画的时候按部分取主题颜色；换主题不用重新建模型
enum class Part { Body, Wing, Accent, Canopy, Imported };

struct Face
{
    std::vector<int> indices;
    Part part = Part::Body;
};

struct Mesh
{
    std::vector<Vec3> vertices;
    std::vector<Face> faces;
};

int addVertex(Mesh &mesh, const Vec3 &point)
{
    mesh.vertices.push_back(point);
    return int(mesh.vertices.size()) - 1;
}

void addFace(Mesh &mesh, std::initializer_list<int> indices, Part part)
{
    mesh.faces.push_back({std::vector<int>(indices), part});
}

void addQuad(Mesh &mesh, int a, int b, int c, int d, Part part)
{
    addFace(mesh, {a, b, c, d}, part);
}

void addTriangle(Mesh &mesh, int a, int b, int c, Part part)
{
    addFace(mesh, {a, b, c}, part);
}

// 一片机翼 / 水平尾翼：根部一个剖面，翼尖一个剖面，做成扁扁的盒子
void addSurface(Mesh &mesh, double sign, double rootX, double tipX,
                double rootLeadZ, double rootTrailZ, double tipLeadZ, double tipTrailZ,
                double rootTopY, double rootBottomY, double tipTopY, double tipBottomY,
                Part part, Part tipPart)
{
    const int rootTopLead = addVertex(mesh, {rootX * sign, rootTopY, rootLeadZ});
    const int rootTopTrail = addVertex(mesh, {rootX * sign, rootTopY, rootTrailZ});
    const int rootBottomTrail = addVertex(mesh, {rootX * sign, rootBottomY, rootTrailZ});
    const int rootBottomLead = addVertex(mesh, {rootX * sign, rootBottomY, rootLeadZ});
    const int tipTopLead = addVertex(mesh, {tipX * sign, tipTopY, tipLeadZ});
    const int tipTopTrail = addVertex(mesh, {tipX * sign, tipTopY, tipTrailZ});
    const int tipBottomTrail = addVertex(mesh, {tipX * sign, tipBottomY, tipTrailZ});
    const int tipBottomLead = addVertex(mesh, {tipX * sign, tipBottomY, tipLeadZ});

    addQuad(mesh, rootTopLead, rootTopTrail, tipTopTrail, tipTopLead, part);
    addQuad(mesh, rootBottomLead, tipBottomLead, tipBottomTrail, rootBottomTrail, part);
    addQuad(mesh, rootTopLead, tipTopLead, tipBottomLead, rootBottomLead, part);
    addQuad(mesh, rootTopTrail, rootBottomTrail, tipBottomTrail, tipTopTrail, part);
    addQuad(mesh, tipTopLead, tipTopTrail, tipBottomTrail, tipBottomLead, tipPart);
    addQuad(mesh, rootTopLead, rootBottomLead, rootBottomTrail, rootTopTrail, part);
}

// 低多边形小飞机：机身 + 机翼 + 尾翼 + 垂尾 + 座舱。机头朝 +Z，右翼朝 +X，上边朝 +Y
Mesh buildAircraft()
{
    Mesh mesh;

    // 机身：5 个八边形截面，从机头到机尾
    struct Ring
    {
        double z;
        double rx;
        double ry;
    };
    const Ring rings[] = {
        {1.30, 0.06, 0.06},
        {0.95, 0.16, 0.16},
        {0.25, 0.28, 0.24},
        {-0.55, 0.24, 0.20},
        {-1.10, 0.11, 0.13},
    };
    constexpr int kSegments = 8;
    int ringIndex[5][kSegments];
    for (int ring = 0; ring < 5; ++ring) {
        for (int i = 0; i < kSegments; ++i) {
            const double angle = 2.0 * kPi * i / kSegments;
            ringIndex[ring][i] = addVertex(mesh, {rings[ring].rx * std::cos(angle),
                                                   rings[ring].ry * std::sin(angle),
                                                   rings[ring].z});
        }
    }
    for (int ring = 0; ring < 4; ++ring) {
        for (int i = 0; i < kSegments; ++i) {
            const int next = (i + 1) % kSegments;
            addQuad(mesh, ringIndex[ring][i], ringIndex[ring][next],
                    ringIndex[ring + 1][next], ringIndex[ring + 1][i], Part::Body);
        }
    }

    const int noseTip = addVertex(mesh, {0, 0, 1.55});
    for (int i = 0; i < kSegments; ++i)
        addTriangle(mesh, noseTip, ringIndex[0][i], ringIndex[0][(i + 1) % kSegments], Part::Accent);

    const int tailCenter = addVertex(mesh, {0, 0, -1.12});
    for (int i = 0; i < kSegments; ++i)
        addTriangle(mesh, tailCenter, ringIndex[4][(i + 1) % kSegments], ringIndex[4][i], Part::Body);

    // 主翼（左右各一片，翼尖用强调色）和水平尾翼
    for (const double sign : {1.0, -1.0}) {
        addSurface(mesh, sign, 0.18, 2.05, 0.45, -0.55, 0.08, -0.32,
                   0.05, -0.04, 0.02, -0.015, Part::Wing, Part::Accent);
        addSurface(mesh, sign, 0.08, 0.72, -0.75, -1.05, -0.82, -1.12,
                   0.04, -0.03, 0.03, -0.02, Part::Wing, Part::Accent);
    }

    // 垂尾：薄薄一片，顶部用强调色
    {
        const double x = 0.035;
        const int leftBottomFront = addVertex(mesh, {-x, 0.18, -0.65});
        const int leftBottomBack = addVertex(mesh, {-x, 0.18, -1.02});
        const int leftTopBack = addVertex(mesh, {-x, 0.78, -1.12});
        const int leftTopFront = addVertex(mesh, {-x, 0.78, -0.88});
        const int rightBottomFront = addVertex(mesh, {x, 0.18, -0.65});
        const int rightBottomBack = addVertex(mesh, {x, 0.18, -1.02});
        const int rightTopBack = addVertex(mesh, {x, 0.78, -1.12});
        const int rightTopFront = addVertex(mesh, {x, 0.78, -0.88});

        addQuad(mesh, leftBottomFront, leftBottomBack, leftTopBack, leftTopFront, Part::Body);
        addQuad(mesh, rightBottomFront, rightTopFront, rightTopBack, rightBottomBack, Part::Body);
        addQuad(mesh, leftBottomFront, leftTopFront, rightTopFront, rightBottomFront, Part::Body);
        addQuad(mesh, leftBottomBack, rightBottomBack, rightTopBack, leftTopBack, Part::Body);
        addQuad(mesh, leftTopFront, leftTopBack, rightTopBack, rightTopFront, Part::Accent);
    }

    // 座舱：机背上一小块深色玻璃
    {
        const int bottomFrontLeft = addVertex(mesh, {-0.16, 0.20, 0.62});
        const int bottomFrontRight = addVertex(mesh, {0.16, 0.20, 0.62});
        const int bottomBackRight = addVertex(mesh, {0.16, 0.20, 0.16});
        const int bottomBackLeft = addVertex(mesh, {-0.16, 0.20, 0.16});
        const int topFrontLeft = addVertex(mesh, {-0.08, 0.35, 0.52});
        const int topFrontRight = addVertex(mesh, {0.08, 0.35, 0.52});
        const int topBackRight = addVertex(mesh, {0.08, 0.35, 0.22});
        const int topBackLeft = addVertex(mesh, {-0.08, 0.35, 0.22});

        addQuad(mesh, topFrontLeft, topFrontRight, topBackRight, topBackLeft, Part::Canopy);
        addQuad(mesh, bottomFrontLeft, topFrontLeft, topBackLeft, bottomBackLeft, Part::Canopy);
        addQuad(mesh, bottomFrontRight, bottomBackRight, topBackRight, topFrontRight, Part::Canopy);
        addQuad(mesh, bottomFrontLeft, bottomFrontRight, topFrontRight, topFrontLeft, Part::Canopy);
        addQuad(mesh, bottomBackLeft, topBackLeft, topBackRight, bottomBackRight, Part::Canopy);
    }

    return mesh;
}

QColor partColor(Part part)
{
    switch (part) {
    case Part::Body:
        return Theme::color(QStringLiteral("modelBody"));
    case Part::Wing:
        return Theme::color(QStringLiteral("modelWing"));
    case Part::Accent:
        return Theme::color(QStringLiteral("modelAccent"));
    case Part::Canopy:
        return Theme::color(QStringLiteral("modelCanopy"));
    case Part::Imported:
        return Theme::color(QStringLiteral("modelImported"));
    }
    return Theme::color(QStringLiteral("modelBody"));
}

// 按亮度因子调 HSV 的明度，保留色相和饱和度
QColor shaded(const QColor &base, double factor)
{
    QColor color = base.toHsv();
    color.setHsv(color.hue(), color.saturation(),
                 qBound(0, int(std::lround(color.value() * factor)), 255), color.alpha());
    return color;
}

QColor modelEdgeColor()
{
    QColor color = Theme::color(QStringLiteral("plotBg")).darker(180);
    color.setAlpha(185);
    return color;
}

// 把用户选的模型复制到程序数据目录，布局里存这个副本的路径；原文件挪走 / 删掉也不影响
QString importModelFile(const QString &source, QString *error)
{
    const QFileInfo info(source);
    if (!info.isFile()) {
        if (error)
            *error = QStringLiteral("模型文件不存在：%1").arg(source);
        return {};
    }

    const QString modelsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                              + QStringLiteral("/models");
    if (info.absolutePath() == modelsDir)
        return info.absoluteFilePath();
    if (!QDir().mkpath(modelsDir)) {
        if (error)
            *error = QStringLiteral("建不了模型目录：%1").arg(modelsDir);
        return {};
    }

    const QString suffix = info.suffix().toLower();
    QString target = QStringLiteral("%1/model-%2.%3")
                         .arg(modelsDir)
                         .arg(QDateTime::currentMSecsSinceEpoch())
                         .arg(suffix);
    int attempt = 1;
    while (QFile::exists(target)) {
        target = QStringLiteral("%1/model-%2-%3.%4")
                     .arg(modelsDir)
                     .arg(QDateTime::currentMSecsSinceEpoch())
                     .arg(attempt++)
                     .arg(suffix);
    }
    if (!QFile::copy(info.absoluteFilePath(), target)) {
        if (error)
            *error = QStringLiteral("复制不了模型到 %1").arg(target);
        return {};
    }
    return target;
}

} // namespace

// 3D 视口：相机绕模型转，鼠标左键拖动改变方位角和俯仰角
class Model3DView : public QWidget
{
public:
    explicit Model3DView(QWidget *parent = nullptr)
        : QWidget(parent)
        , m_builtinMesh(buildAircraft())
        , m_mesh(m_builtinMesh)
    {
        setMouseTracking(true);
        setCursor(Qt::OpenHandCursor);
        setMinimumSize(120, 100);
    }

    int rollChannel = 0;
    int pitchChannel = 1;
    int yawChannel = 2;
    bool invertRoll = false;
    bool invertPitch = false;
    bool showGrid = true;
    bool showAxes = false;
    bool showValues = true;
    bool doubleSided = false;  // 导入的模型默认只画正面；有破面 / 单面片时打开

    bool hasRoll = false;
    bool hasPitch = false;
    bool hasYaw = false;
    double roll = 0.0;
    double pitch = 0.0;
    double yaw = 0.0;
    bool initialized = false;

    double cameraYaw = 35.0;
    double cameraPitch = 20.0;
    double cameraDistance = 6.5;

    void resetSmoothing() { initialized = false; }

    void resetCamera()
    {
        cameraYaw = 35.0;
        cameraPitch = 20.0;
        cameraDistance = 6.5;
        update();
    }

    QString modelPath() const { return m_modelPath; }
    QString modelUpAxis() const { return m_modelUpAxis; }

    void restoreBuiltin()
    {
        m_mesh = m_builtinMesh;
        m_modelPath.clear();
        m_modelUpAxis = QStringLiteral("y");
        m_usingImported = false;
        update();
    }

    bool loadImported(const QString &path, const QString &upAxis, QString *error)
    {
        ModelMesh::Mesh imported = ModelMesh::loadFile(path, error);
        if (imported.faces.empty())
            return false;
        ModelMesh::makeYUp(imported, upAxis == QLatin1String("z"));

        QString normalizeError;
        ModelMesh::normalize(imported, 3.0, &normalizeError);  // 留点边，太大的模型会顶到镜头
        if (!normalizeError.isEmpty()) {
            if (error)
                *error = normalizeError;
            return false;
        }

        Mesh mesh;
        mesh.vertices = std::move(imported.vertices);
        mesh.faces.reserve(imported.faces.size());
        for (const ModelMesh::Face &face : imported.faces)
            mesh.faces.push_back({face.indices, Part::Imported});

        m_mesh = std::move(mesh);
        m_modelPath = path;
        m_modelUpAxis = upAxis;
        m_usingImported = true;
        update();
        return true;
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const QPointF center(width() / 2.0, height() / 2.0);
        const double focal = qMin(width(), height()) * 1.3;
        const Model3D::Camera camera = Model3D::cameraFor(cameraYaw, cameraPitch, cameraDistance,
                                                          Vec3{0, 0.05, 0});

        // 中间亮一点、边上暗一点的背景，模型看起来更“浮”出来
        QRadialGradient glow(center, qMax(width(), height()) * 0.7);
        QColor backgroundColor = Theme::color(QStringLiteral("plotBg"));
        backgroundColor.setAlpha(165);
        glow.setColorAt(0.0, backgroundColor);
        backgroundColor.setAlpha(0);
        glow.setColorAt(1.0, backgroundColor);
        painter.fillRect(rect(), glow);

        if (showGrid)
            drawGrid(painter, camera, focal, center);
        if (showAxes)
            drawAxes(painter, camera, focal, center);
        drawShadow(painter, camera, focal, center);
        drawModel(painter, camera, focal, center);
        drawOverlay(painter);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            m_dragging = true;
            m_lastMouse = event->pos();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);  // 右键留给 Tile 的菜单
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!m_dragging) {
            QWidget::mouseMoveEvent(event);
            return;
        }
        const QPoint delta = event->pos() - m_lastMouse;
        m_lastMouse = event->pos();
        // 跟手：鼠标往右拖，机头往右转；往上拖，机头往上抬。
        // （相机绕着模型转，所以相机方位角和模型看起来的方向是反的，这两个符号和直觉相反）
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
            QWidget::wheelEvent(event);
            return;
        }
        cameraDistance = qBound(3.2, cameraDistance * std::exp(-delta / 900.0), 14.0);
        update();
        event->accept();
    }

private:
    void drawGrid(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        QPainterPath path;
        const double ground = -1.25;
        auto addLine = [&](const Vec3 &a, const Vec3 &b) {
            double ax = 0;
            double ay = 0;
            double az = 0;
            double bx = 0;
            double by = 0;
            double bz = 0;
            if (Model3D::project(camera, a, focal, center.x(), center.y(), &ax, &ay, &az)
                && Model3D::project(camera, b, focal, center.x(), center.y(), &bx, &by, &bz)) {
                path.moveTo(ax, ay);
                path.lineTo(bx, by);
            }
        };
        for (int i = -8; i <= 8; ++i) {
            const double v = i * 0.5;
            addLine({-4, ground, v}, {4, ground, v});
            addLine({v, ground, -4}, {v, ground, 4});
        }
        QColor gridColor = Theme::color(QStringLiteral("plotGrid"));
        gridColor.setAlpha(150);
        painter.setPen(QPen(gridColor, 1.0));
        painter.drawPath(path);
    }

    void drawAxes(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        struct Axis
        {
            Vec3 direction;
            QColor color;
            const char *label;
        };
        const Axis axes[] = {
            {{2.0, 0, 0}, Theme::color(QStringLiteral("danger")), "X"},
            {{0, 2.0, 0}, Theme::color(QStringLiteral("success")), "Y"},
            {{0, 0, 2.0}, Theme::color(QStringLiteral("accent")), "Z"},
        };

        double ox = 0;
        double oy = 0;
        double oz = 0;
        if (!Model3D::project(camera, Vec3{}, focal, center.x(), center.y(), &ox, &oy, &oz))
            return;

        QFont font = painter.font();
        font.setPixelSize(qMax(8, int(qMin(width(), height()) * 0.045)));
        painter.setFont(font);

        for (const Axis &axis : axes) {
            const Vec3 end = Model3D::rotateAttitude(axis.direction, roll, pitch, yaw);
            double ex = 0;
            double ey = 0;
            double ez = 0;
            if (!Model3D::project(camera, end, focal, center.x(), center.y(), &ex, &ey, &ez))
                continue;
            QColor color = axis.color;
            color.setAlpha(210);
            painter.setPen(QPen(color, 1.6));
            painter.drawLine(QPointF(ox, oy), QPointF(ex, ey));
            painter.setPen(color);
            painter.drawText(QPointF(ex + 4, ey - 3), QString::fromLatin1(axis.label));
        }
    }

    void drawShadow(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        const double ground = -1.24;
        const double radius = 1.15;
        QPolygonF shadow;
        for (int i = 0; i < 32; ++i) {
            const double angle = 2.0 * kPi * i / 32.0;
            const Vec3 point{radius * std::cos(angle), ground, radius * std::sin(angle)};
            double x = 0;
            double y = 0;
            double z = 0;
            if (!Model3D::project(camera, point, focal, center.x(), center.y(), &x, &y, &z))
                return;
            shadow << QPointF(x, y);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::color(QStringLiteral("modelShadow")));
        painter.drawPolygon(shadow);
    }

    void drawModel(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        const size_t count = m_mesh.vertices.size();
        std::vector<Vec3> world(count);
        std::vector<QPointF> screen(count);
        std::vector<double> depth(count);
        std::vector<bool> visible(count);

        for (size_t i = 0; i < count; ++i) {
            world[i] = Model3D::rotateAttitude(m_mesh.vertices[i], roll, pitch, yaw);
            double x = 0;
            double y = 0;
            double z = 0;
            visible[i] = Model3D::project(camera, world[i], focal, center.x(), center.y(), &x, &y, &z);
            screen[i] = QPointF(x, y);
            depth[i] = z;
        }

        struct RenderFace
        {
            QPolygonF polygon;
            QColor color;
            double depth = 0;
        };
        std::vector<RenderFace> render;
        render.reserve(m_mesh.faces.size());

        constexpr double ambient = 0.38;
        const Vec3 lightDirection = Model3D::normalized({-0.45, 0.85, 0.55});

        for (const Face &face : m_mesh.faces) {
            if (face.indices.size() < 3)
                continue;

            bool faceVisible = true;
            double averageDepth = 0;
            QPolygonF polygon;
            for (const int index : face.indices) {
                if (index < 0 || index >= int(count) || !visible[index]) {
                    faceVisible = false;
                    break;
                }
                polygon << screen[index];
                averageDepth += depth[index];
            }
            if (!faceVisible)
                continue;
            averageDepth /= double(face.indices.size());

            const Vec3 &a = world[face.indices[0]];
            const Vec3 &b = world[face.indices[1]];
            const Vec3 &c = world[face.indices[2]];
            Vec3 normal = Model3D::normalized(Model3D::cross(b - a, c - a));
            const Vec3 faceCenter = (a + b + c) * (1.0 / 3.0);
            const Vec3 toCamera = Model3D::normalized(camera.position - faceCenter);
            const double facing = Model3D::dot(normal, toCamera);
            const bool cullBackfaces = m_usingImported && !doubleSided;
            if (cullBackfaces && facing <= 0.0)
                continue;  // 导入的模型默认剔除背面；转动时背面的面不会抢到前面
            if (!cullBackfaces && facing < 0.0)
                normal = -normal;  // 双面渲染（内置飞机 / 用户打开双面）按朝向相机的一面打光

            const double diffuse = std::max(0.0, Model3D::dot(normal, lightDirection));
            const double brightness = ambient + (1.0 - ambient) * diffuse;

            render.push_back({polygon, shaded(partColor(face.part), brightness), averageDepth});
        }

        std::sort(render.begin(), render.end(), [](const RenderFace &left, const RenderFace &right) {
            return left.depth > right.depth;  // 远的先画，近的盖上去
        });

        painter.setPen(QPen(modelEdgeColor(), 0.8));
        for (const RenderFace &face : render) {
            painter.setBrush(face.color);
            painter.drawPolygon(face.polygon);
        }
    }

    void drawOverlay(QPainter &painter)
    {
        QFont font = painter.font();
        font.setPixelSize(qBound(9, int(height() * 0.038), 13));
        painter.setFont(font);

        QString values;
        if (hasRoll || hasPitch || hasYaw) {
            const QString rollText = hasRoll ? QString::number(AttitudeMath::wrap180(roll), 'f', 1)
                                             : QStringLiteral("—");
            const QString pitchText = hasPitch ? QString::number(AttitudeMath::clampPitch(pitch), 'f', 1)
                                               : QStringLiteral("—");
            const QString yawText = hasYaw ? QString::number(AttitudeMath::wrap360(yaw), 'f', 1)
                                           : QStringLiteral("—");
            values = QStringLiteral("R %1°   P %2°   Y %3°").arg(rollText, pitchText, yawText);
        } else {
            values = tr("未绑定通道 · 右键设置");
        }

        if (showValues) {
            const QFontMetricsF metrics(font);
            const double padX = 7.0;
            const double padY = 4.0;
            const double width = metrics.horizontalAdvance(values) + padX * 2;
            const double height = metrics.height() + padY * 2;
            const QRectF pill(8, this->height() - height - 8, width, height);
            QPainterPath path;
            path.addRoundedRect(pill, 6, 6);
            painter.fillPath(path, Theme::color(QStringLiteral("overlayBg")));
            painter.setPen(Theme::color(QStringLiteral("mutedText")));
            painter.drawText(pill, Qt::AlignCenter, values);
        }

        if (this->width() > 360) {
            QFont hintFont = painter.font();
            hintFont.setPixelSize(9);
            painter.setFont(hintFont);
            QColor hint = Theme::color(QStringLiteral("mutedText"));
            hint.setAlpha(170);
            painter.setPen(hint);
            painter.drawText(QRectF(8, this->height() - 20, this->width() - 16, 16),
                             Qt::AlignRight | Qt::AlignBottom,
                             tr("拖动旋转 · 滚轮缩放 · 双击复位"));
        }
    }

    Mesh m_builtinMesh;
    Mesh m_mesh;
    bool m_usingImported = false;
    QString m_modelPath;
    QString m_modelUpAxis = QStringLiteral("y");
    bool m_dragging = false;
    QPoint m_lastMouse;
};

AttitudeTile::AttitudeTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_view(new Model3DView(this))
{
    enableSettings();
    setContent(m_view);

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &AttitudeTile::refresh);
    timer->start(16);
    refresh();
}

void AttitudeTile::refresh()
{
    auto read = [this](int channel, bool *ok) {
        if (channel < 0 || channel >= m_store->count() || m_store->channel(channel).samples.isEmpty()) {
            *ok = false;
            return 0.0;
        }
        const float value = m_store->channel(channel).samples.last();
        if (!std::isfinite(value)) {
            *ok = false;
            return 0.0;
        }
        *ok = true;
        return double(value);
    };

    bool rollOk = false;
    bool pitchOk = false;
    bool yawOk = false;
    double roll = read(m_view->rollChannel, &rollOk);
    double pitch = read(m_view->pitchChannel, &pitchOk);
    const double yaw = read(m_view->yawChannel, &yawOk);

    if (m_view->invertRoll)
        roll = -roll;
    if (m_view->invertPitch)
        pitch = -pitch;

    const bool flagsChanged = rollOk != m_view->hasRoll || pitchOk != m_view->hasPitch
                              || yawOk != m_view->hasYaw;
    m_view->hasRoll = rollOk;
    m_view->hasPitch = pitchOk;
    m_view->hasYaw = yawOk;

    const double oldRoll = m_view->roll;
    const double oldPitch = m_view->pitch;
    const double oldYaw = m_view->yaw;

    if (rollOk || pitchOk || yawOk) {
        if (!m_view->initialized) {
            if (rollOk)
                m_view->roll = AttitudeMath::wrap360(roll);
            if (pitchOk)
                m_view->pitch = AttitudeMath::clampPitch(pitch);
            if (yawOk)
                m_view->yaw = AttitudeMath::wrap360(yaw);
            m_view->initialized = true;
        } else {
            if (rollOk)
                m_view->roll = AttitudeMath::smoothAngle(m_view->roll, roll, 0.18);
            if (pitchOk)
                m_view->pitch = AttitudeMath::approach(m_view->pitch, pitch, 0.18);
            if (yawOk)
                m_view->yaw = AttitudeMath::smoothAngle(m_view->yaw, yaw, 0.18);
        }
    }

    const double rollDelta = std::abs(AttitudeMath::shortestDelta(oldRoll, m_view->roll));
    const double pitchDelta = std::abs(m_view->pitch - oldPitch);
    const double yawDelta = std::abs(AttitudeMath::shortestDelta(oldYaw, m_view->yaw));
    if (flagsChanged || rollDelta > 0.01 || pitchDelta > 0.01 || yawDelta > 0.01)
        m_view->update();
}

void AttitudeTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("3D 姿态设置"));

    const int maxChannel = qMax(m_view->rollChannel, qMax(m_view->pitchChannel, m_view->yawChannel));
    const int count = qMax(qMax(m_store->count(), maxChannel + 1), 3);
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
    auto *rollBox = makeChannelBox(m_view->rollChannel);
    auto *pitchBox = makeChannelBox(m_view->pitchChannel);
    auto *yawBox = makeChannelBox(m_view->yawChannel);

    // 模型文件：显示现在用的模型，可以载入 OBJ / STL 或恢复内置飞机
    QString modelPath = m_view->modelPath();
    const QString modelUpAxis = m_view->modelUpAxis();

    auto *modelRow = new QWidget(&dialog);
    auto *modelRowLayout = new QVBoxLayout(modelRow);
    modelRowLayout->setContentsMargins(0, 0, 0, 0);
    modelRowLayout->setSpacing(4);
    auto *modelLabel = new QLabel(modelRow);
    modelLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto updateModelLabel = [modelLabel](const QString &path) {
        modelLabel->setText(path.isEmpty() ? tr("内置飞机") : QFileInfo(path).fileName());
        modelLabel->setToolTip(path);
    };
    updateModelLabel(modelPath);
    auto *loadModel = new QPushButton(tr("加载模型…"), &dialog);
    auto *restoreModel = new QPushButton(tr("恢复内置"), &dialog);
    auto *modelButtons = new QHBoxLayout;
    modelButtons->addWidget(loadModel);
    modelButtons->addWidget(restoreModel);
    modelButtons->addStretch();
    modelRowLayout->addWidget(modelLabel);
    modelRowLayout->addLayout(modelButtons);

    auto *upAxis = new QComboBox(&dialog);
    upAxis->addItem(tr("Y 轴朝上（Blender / OBJ 常见）"), QStringLiteral("y"));
    upAxis->addItem(tr("Z 轴朝上（CAD / STL 常见）"), QStringLiteral("z"));
    upAxis->setCurrentIndex(qMax(0, upAxis->findData(modelUpAxis)));

    auto *modelHint = new QLabel(tr("支持 OBJ / STL，自动居中缩放；材质 / 贴图不导入。"), &dialog);
    modelHint->setProperty("role", "hint");
    modelHint->setWordWrap(true);
    modelHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    connect(loadModel, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("选择 3D 模型"), QDir::homePath(),
                                                           tr("3D 模型 (*.obj *.stl)"));
        if (path.isEmpty())
            return;
        QString error;
        const QString imported = importModelFile(path, &error);
        if (imported.isEmpty()) {
            QMessageBox::warning(&dialog, tr("3D 姿态"), error);
            return;
        }
        modelPath = imported;
        updateModelLabel(imported);
    });
    connect(restoreModel, &QPushButton::clicked, &dialog, [&] {
        modelPath.clear();
        updateModelLabel(QString());
    });

    auto *invertRoll = new QCheckBox(tr("横滚反向"), &dialog);
    invertRoll->setChecked(m_view->invertRoll);
    auto *invertPitch = new QCheckBox(tr("俯仰反向"), &dialog);
    invertPitch->setChecked(m_view->invertPitch);

    auto *showGrid = new QCheckBox(tr("显示地面网格"), &dialog);
    showGrid->setChecked(m_view->showGrid);
    auto *showAxes = new QCheckBox(tr("显示 X / Y / Z 坐标轴"), &dialog);
    showAxes->setChecked(m_view->showAxes);
    auto *showValues = new QCheckBox(tr("显示横滚 / 俯仰 / 航向数值"), &dialog);
    showValues->setChecked(m_view->showValues);
    auto *doubleSided = new QCheckBox(tr("导入的模型双面渲染（有破面 / 单面片时用）"), &dialog);
    doubleSided->setChecked(m_view->doubleSided);

    auto *resetView = new QPushButton(tr("重置视角"), &dialog);
    connect(resetView, &QPushButton::clicked, m_view, &Model3DView::resetCamera);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        // 在这里加载，读不进来就留在对话框里改，不把坏路径存进布局
        if (modelPath.isEmpty()) {
            m_view->restoreBuiltin();
        } else {
            QString error;
            if (!m_view->loadImported(modelPath, upAxis->currentData().toString(), &error)) {
                QMessageBox::warning(&dialog, tr("3D 姿态"), tr("模型读不进来：%1").arg(error));
                return;
            }
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("模型"), modelRow);
    form->addRow(tr("模型朝上"), upAxis);
    form->addRow(modelHint);
    form->addRow(tr("横滚通道"), rollBox);
    form->addRow(QString(), invertRoll);
    form->addRow(tr("俯仰通道"), pitchBox);
    form->addRow(QString(), invertPitch);
    form->addRow(tr("航向通道"), yawBox);
    form->addRow(QString(), showGrid);
    form->addRow(QString(), showAxes);
    form->addRow(QString(), showValues);
    form->addRow(QString(), doubleSided);
    form->addRow(resetView);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_view->rollChannel = rollBox->currentData().toInt();
    m_view->pitchChannel = pitchBox->currentData().toInt();
    m_view->yawChannel = yawBox->currentData().toInt();
    m_view->invertRoll = invertRoll->isChecked();
    m_view->invertPitch = invertPitch->isChecked();
    m_view->showGrid = showGrid->isChecked();
    m_view->showAxes = showAxes->isChecked();
    m_view->showValues = showValues->isChecked();
    m_view->doubleSided = doubleSided->isChecked();
    m_view->resetSmoothing();
    refresh();
    m_view->update();
}

QJsonObject AttitudeTile::saveSettings() const
{
    return {{"roll", m_view->rollChannel},
            {"pitch", m_view->pitchChannel},
            {"yaw", m_view->yawChannel},
            {"invertRoll", m_view->invertRoll},
            {"invertPitch", m_view->invertPitch},
            {"showGrid", m_view->showGrid},
            {"showAxes", m_view->showAxes},
            {"showValues", m_view->showValues},
            {"doubleSided", m_view->doubleSided},
            {"model", m_view->modelPath()},
            {"modelUpAxis", m_view->modelUpAxis()},
            {"cameraYaw", m_view->cameraYaw},
            {"cameraPitch", m_view->cameraPitch},
            {"cameraDistance", m_view->cameraDistance}};
}

void AttitudeTile::loadSettings(const QJsonObject &settings)
{
    m_view->rollChannel = qMax(0, settings.value("roll").toInt(0));
    m_view->pitchChannel = qMax(0, settings.value("pitch").toInt(1));
    m_view->yawChannel = qMax(0, settings.value("yaw").toInt(2));
    m_view->invertRoll = settings.value("invertRoll").toBool(false);
    m_view->invertPitch = settings.value("invertPitch").toBool(false);
    m_view->showGrid = settings.value("showGrid").toBool(true);
    m_view->showAxes = settings.value("showAxes").toBool(false);
    m_view->showValues = settings.value("showValues").toBool(true);
    m_view->doubleSided = settings.value("doubleSided").toBool(false);

    const QString modelPath = settings.value("model").toString();
    if (modelPath.isEmpty()) {
        m_view->restoreBuiltin();
    } else {
        QString modelError;
        if (!m_view->loadImported(modelPath, settings.value("modelUpAxis").toString(QStringLiteral("y")),
                                  &modelError)) {
            m_view->restoreBuiltin();
        }
    }

    m_view->cameraYaw = settings.value("cameraYaw").toDouble(35.0);
    m_view->cameraPitch = qBound(-80.0, settings.value("cameraPitch").toDouble(20.0), 80.0);
    m_view->cameraDistance = qBound(3.2, settings.value("cameraDistance").toDouble(6.5), 14.0);
    m_view->resetSmoothing();
    refresh();
    m_view->update();
}
