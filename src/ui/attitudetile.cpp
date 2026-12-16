#include "ui/attitudetile.h"

#include <QAction>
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
#include <QImage>
#include <QLinearGradient>
#include <QLabel>
#include <QMessageBox>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QVBoxLayout>
#include <QStandardPaths>
#include <QPushButton>
#include <QRadialGradient>
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "analysis/attitudemath.h"
#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "data/modelmesh.h"
#include "ui/helptext.h"
#include "ui/model3dgpurenderer.h"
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
    std::vector<Vec3> normals;  // 可选：与 vertices 等长时按顶点平滑法线插值（高模曲面）；空则按面法线平面着色
    std::vector<Face> faces;
    bool showEdges = true;      // 低多边形飞机 / 导入模型显示轮廓边；平滑高模关闭线框避免发灰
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

// 按“连通部分”统一面的绕序：机身、左右机翼、尾翼、垂尾、座舱各自算一个中心，
// 面法线朝外。不能用一个整体包围盒中心——机翼比垂尾低，用整体中心会把机翼的面判反
void orientConnectedComponents(Mesh &mesh)
{
    const int count = int(mesh.vertices.size());
    if (count == 0)
        return;

    std::vector<int> parent(count);
    for (int i = 0; i < count; ++i)
        parent[i] = i;
    std::function<int(int)> find = [&](int index) {
        while (parent[index] != index) {
            parent[index] = parent[parent[index]];
            index = parent[index];
        }
        return index;
    };
    auto unite = [&](int a, int b) {
        a = find(a);
        b = find(b);
        if (a != b)
            parent[b] = a;
    };

    for (const Face &face : mesh.faces) {
        for (size_t i = 1; i < face.indices.size(); ++i)
            unite(face.indices[0], face.indices[i]);
    }

    std::vector<Vec3> centerSum(count);
    std::vector<int> centerCount(count, 0);
    for (const Face &face : mesh.faces) {
        const int root = find(face.indices[0]);
        for (const int index : face.indices) {
            centerSum[root] = centerSum[root] + mesh.vertices[index];
            ++centerCount[root];
        }
    }
    for (int i = 0; i < count; ++i) {
        if (centerCount[i] > 0)
            centerSum[i] = centerSum[i] * (1.0 / double(centerCount[i]));
    }

    for (Face &face : mesh.faces) {
        if (face.indices.size() < 3)
            continue;
        const int root = find(face.indices[0]);
        const Vec3 &a = mesh.vertices[face.indices[0]];
        const Vec3 &b = mesh.vertices[face.indices[1]];
        const Vec3 &c = mesh.vertices[face.indices[2]];
        const Vec3 normal = Model3D::cross(b - a, c - a);

        Vec3 faceCenter;
        for (const int index : face.indices)
            faceCenter = faceCenter + mesh.vertices[index];
        faceCenter = faceCenter * (1.0 / double(face.indices.size()));

        if (Model3D::dot(normal, faceCenter - centerSum[root]) < 0)
            std::reverse(face.indices.begin(), face.indices.end());
    }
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

    orientConnectedComponents(mesh);
    return mesh;
}

constexpr const char *kBuiltinQuadcopterId = "builtin:quadcopter";

bool isBuiltinModelId(const QString &path)
{
    return path.isEmpty() || path == QLatin1String("builtin:aircraft")
           || path == QLatin1String(kBuiltinQuadcopterId);
}

bool isQuadcopterModelId(const QString &path)
{
    return path == QLatin1String(kBuiltinQuadcopterId);
}

int addSmoothVertex(Mesh &mesh, const Vec3 &pos, const Vec3 &normal)
{
    mesh.vertices.push_back(pos);
    Vec3 n = Model3D::normalized(normal);
    if (Model3D::length(n) <= 1e-12)
        n = {0.0, 1.0, 0.0};
    mesh.normals.push_back(n);
    return int(mesh.vertices.size()) - 1;
}

void addOrientedTri(Mesh &mesh, int a, int b, int c, Part part)
{
    if (a == b || b == c || c == a)
        return;
    const Vec3 &va = mesh.vertices[size_t(a)];
    const Vec3 &vb = mesh.vertices[size_t(b)];
    const Vec3 &vc = mesh.vertices[size_t(c)];
    const Vec3 geom = Model3D::cross(vb - va, vc - va);
    if (Model3D::length(geom) <= 1e-14)
        return;
    const Vec3 avgNormal = mesh.normals[size_t(a)] + mesh.normals[size_t(b)] + mesh.normals[size_t(c)];
    if (Model3D::dot(geom, avgNormal) < 0.0)
        mesh.faces.push_back({{a, c, b}, part});
    else
        mesh.faces.push_back({{a, b, c}, part});
}

void addOrientedQuad(Mesh &mesh, int a, int b, int c, int d, Part part)
{
    addOrientedTri(mesh, a, b, c, part);
    addOrientedTri(mesh, a, c, d, part);
}

void addEllipsoid(Mesh &mesh, const Vec3 &center, const Vec3 &radii, int slices, int stacks,
                  Part part, double vMin = 0.0, double vMax = kPi)
{
    if (slices < 3 || stacks < 2 || radii.x <= 1e-6 || radii.y <= 1e-6 || radii.z <= 1e-6)
        return;

    const bool hasNorthPole = vMin <= 1e-6;
    const bool hasSouthPole = vMax >= kPi - 1e-6;
    const int ringStart = hasNorthPole ? 1 : 0;
    const int ringEnd = hasSouthPole ? (stacks - 1) : stacks;

    int northPoleIdx = -1;
    if (hasNorthPole)
        northPoleIdx = addSmoothVertex(mesh, {center.x, center.y + radii.y, center.z}, {0.0, 1.0, 0.0});

    std::vector<std::vector<int>> rings;
    rings.reserve(size_t(ringEnd - ringStart + 1));
    for (int i = ringStart; i <= ringEnd; ++i) {
        const double v = vMin + (vMax - vMin) * double(i) / double(stacks);
        const double sv = std::sin(v);
        const double cv = std::cos(v);
        std::vector<int> ring(static_cast<size_t>(slices));
        for (int j = 0; j < slices; ++j) {
            const double u = 2.0 * kPi * double(j) / double(slices);
            const double cu = std::cos(u);
            const double su = std::sin(u);
            const Vec3 pos = {center.x + radii.x * sv * cu,
                              center.y + radii.y * cv,
                              center.z + radii.z * sv * su};
            const Vec3 nrm = {sv * cu / radii.x, cv / radii.y, sv * su / radii.z};
            ring[size_t(j)] = addSmoothVertex(mesh, pos, nrm);
        }
        rings.push_back(std::move(ring));
    }

    int southPoleIdx = -1;
    if (hasSouthPole)
        southPoleIdx = addSmoothVertex(mesh, {center.x, center.y - radii.y, center.z}, {0.0, -1.0, 0.0});

    if (hasNorthPole && !rings.empty()) {
        const auto &firstRing = rings.front();
        for (int j = 0; j < slices; ++j) {
            const int jNext = (j + 1) % slices;
            addOrientedTri(mesh, northPoleIdx, firstRing[size_t(jNext)], firstRing[size_t(j)], part);
        }
    }

    for (size_t r = 0; r + 1 < rings.size(); ++r) {
        const auto &top = rings[r];
        const auto &bot = rings[r + 1];
        for (int j = 0; j < slices; ++j) {
            const int jNext = (j + 1) % slices;
            addOrientedQuad(mesh, top[size_t(j)], top[size_t(jNext)],
                            bot[size_t(jNext)], bot[size_t(j)], part);
        }
    }

    if (hasSouthPole && !rings.empty()) {
        const auto &lastRing = rings.back();
        for (int j = 0; j < slices; ++j) {
            const int jNext = (j + 1) % slices;
            addOrientedTri(mesh, southPoleIdx, lastRing[size_t(j)], lastRing[size_t(jNext)], part);
        }
    }
}

void addLathe(Mesh &mesh, const Vec3 &origin, const std::vector<std::pair<double, double>> &profile,
              int slices, Part part)
{
    if (profile.size() < 2 || slices < 3)
        return;

    struct Segment
    {
        double r0 = 0.0;
        double y0 = 0.0;
        double r1 = 0.0;
        double y1 = 0.0;
        double nr = 1.0;
        double ny = 0.0;
    };
    std::vector<Segment> segs;
    segs.reserve(profile.size() - 1);
    for (size_t i = 0; i + 1 < profile.size(); ++i) {
        const double r0 = profile[i].first;
        const double y0 = profile[i].second;
        const double r1 = profile[i + 1].first;
        const double y1 = profile[i + 1].second;
        const double dr = r1 - r0;
        const double dy = y1 - y0;
        const double len = std::hypot(dr, dy);
        if (len <= 1e-9)
            continue;
        segs.push_back({r0, y0, r1, y1, dy / len, -dr / len});
    }
    if (segs.empty())
        return;

    auto emitRing = [&](double r, double y, double nr, double ny) {
        std::vector<int> ring;
        ring.reserve(size_t(slices));
        for (int j = 0; j < slices; ++j) {
            const double u = 2.0 * kPi * double(j) / double(slices);
            const double cu = std::cos(u);
            const double su = std::sin(u);
            ring.push_back(addSmoothVertex(mesh,
                                           {origin.x + r * cu, origin.y + y, origin.z + r * su},
                                           {nr * cu, ny, nr * su}));
        }
        return ring;
    };

    for (size_t s = 0; s < segs.size(); ++s) {
        const Segment &seg = segs[s];
        const bool startCenter = seg.r0 <= 1e-6;
        const bool endCenter = seg.r1 <= 1e-6;
        if (startCenter && endCenter)
            continue;

        if (startCenter) {
            const int pole = addSmoothVertex(mesh, {origin.x, origin.y + seg.y0, origin.z},
                                             {0.0, seg.ny >= 0.0 ? 1.0 : -1.0, 0.0});
            const std::vector<int> ring = emitRing(seg.r1, seg.y1, seg.nr, seg.ny);
            for (int j = 0; j < slices; ++j) {
                const int jNext = (j + 1) % slices;
                addOrientedTri(mesh, pole, ring[size_t(j)], ring[size_t(jNext)], part);
            }
            continue;
        }

        if (endCenter) {
            const std::vector<int> ring = emitRing(seg.r0, seg.y0, seg.nr, seg.ny);
            const int pole = addSmoothVertex(mesh, {origin.x, origin.y + seg.y1, origin.z},
                                             {0.0, seg.ny >= 0.0 ? 1.0 : -1.0, 0.0});
            for (int j = 0; j < slices; ++j) {
                const int jNext = (j + 1) % slices;
                addOrientedTri(mesh, pole, ring[size_t(jNext)], ring[size_t(j)], part);
            }
            continue;
        }

        double nr0 = seg.nr;
        double ny0 = seg.ny;
        if (s > 0 && segs[s - 1].r0 > 1e-6) {
            const double d = segs[s - 1].nr * seg.nr + segs[s - 1].ny * seg.ny;
            if (d >= 0.72) {
                const double avgR = segs[s - 1].nr + seg.nr;
                const double avgY = segs[s - 1].ny + seg.ny;
                const double l = std::hypot(avgR, avgY);
                if (l > 1e-6) {
                    nr0 = avgR / l;
                    ny0 = avgY / l;
                }
            }
        }

        double nr1 = seg.nr;
        double ny1 = seg.ny;
        if (s + 1 < segs.size() && segs[s + 1].r1 > 1e-6) {
            const double d = seg.nr * segs[s + 1].nr + seg.ny * segs[s + 1].ny;
            if (d >= 0.72) {
                const double avgR = seg.nr + segs[s + 1].nr;
                const double avgY = seg.ny + segs[s + 1].ny;
                const double l = std::hypot(avgR, avgY);
                if (l > 1e-6) {
                    nr1 = avgR / l;
                    ny1 = avgY / l;
                }
            }
        }

        const std::vector<int> bot = emitRing(seg.r0, seg.y0, nr0, ny0);
        const std::vector<int> top = emitRing(seg.r1, seg.y1, nr1, ny1);
        for (int j = 0; j < slices; ++j) {
            const int jNext = (j + 1) % slices;
            addOrientedQuad(mesh, bot[size_t(j)], bot[size_t(jNext)],
                            top[size_t(jNext)], top[size_t(j)], part);
        }
    }
}

void addTubeAlongCurve(Mesh &mesh, const std::vector<Vec3> &centers,
                       const std::vector<double> &radii, int radialSegs,
                       Part part, bool capStart = true, bool capEnd = true)
{
    const size_t n = centers.size();
    if (n < 2 || radii.size() != n || radialSegs < 3)
        return;

    std::vector<Vec3> tangents(n);
    for (size_t i = 0; i < n; ++i) {
        if (i == 0)
            tangents[i] = Model3D::normalized(centers[1] - centers[0]);
        else if (i + 1 == n)
            tangents[i] = Model3D::normalized(centers[n - 1] - centers[n - 2]);
        else
            tangents[i] = Model3D::normalized(centers[i + 1] - centers[i - 1]);
        if (Model3D::length(tangents[i]) <= 1e-12)
            tangents[i] = {0.0, 1.0, 0.0};
    }

    Vec3 ref = std::abs(Model3D::dot(tangents[0], Vec3{0.0, 1.0, 0.0})) < 0.9
                   ? Vec3{0.0, 1.0, 0.0}
                   : Vec3{1.0, 0.0, 0.0};
    Vec3 uAxis = Model3D::normalized(Model3D::cross(tangents[0], ref));

    std::vector<std::vector<int>> rings(n);
    for (size_t i = 0; i < n; ++i) {
        const Vec3 &t = tangents[i];
        Vec3 u = uAxis - t * Model3D::dot(uAxis, t);
        if (Model3D::length(u) <= 1e-6) {
            const Vec3 alt = std::abs(t.y) < 0.9 ? Vec3{0.0, 1.0, 0.0} : Vec3{1.0, 0.0, 0.0};
            u = Model3D::cross(t, alt);
        }
        u = Model3D::normalized(u);
        uAxis = u;
        const Vec3 v = Model3D::normalized(Model3D::cross(t, u));

        rings[i].resize(size_t(radialSegs));
        for (int j = 0; j < radialSegs; ++j) {
            const double angle = 2.0 * kPi * double(j) / double(radialSegs);
            const Vec3 dir = u * std::cos(angle) + v * std::sin(angle);
            rings[i][size_t(j)] = addSmoothVertex(mesh, centers[i] + dir * radii[i], dir);
        }
    }

    for (size_t i = 0; i + 1 < n; ++i) {
        for (int j = 0; j < radialSegs; ++j) {
            const int jNext = (j + 1) % radialSegs;
            addOrientedQuad(mesh, rings[i][size_t(j)], rings[i][size_t(jNext)],
                            rings[i + 1][size_t(jNext)], rings[i + 1][size_t(j)], part);
        }
    }

    auto emitCap = [&](const Vec3 &center, double radius, const Vec3 &capNormal) {
        if (radius <= 1e-6)
            return;
        Vec3 cRef = std::abs(capNormal.y) < 0.9 ? Vec3{0.0, 1.0, 0.0} : Vec3{1.0, 0.0, 0.0};
        const Vec3 cu = Model3D::normalized(Model3D::cross(capNormal, cRef));
        const Vec3 cv = Model3D::normalized(Model3D::cross(capNormal, cu));
        const int capCenter = addSmoothVertex(mesh, center, capNormal);
        std::vector<int> capRing(static_cast<size_t>(radialSegs));
        for (int j = 0; j < radialSegs; ++j) {
            const double angle = 2.0 * kPi * double(j) / double(radialSegs);
            const Vec3 offset = (cu * std::cos(angle) + cv * std::sin(angle)) * radius;
            capRing[size_t(j)] = addSmoothVertex(mesh, center + offset, capNormal);
        }
        for (int j = 0; j < radialSegs; ++j) {
            const int jNext = (j + 1) % radialSegs;
            addOrientedTri(mesh, capCenter, capRing[size_t(j)], capRing[size_t(jNext)], part);
        }
    };

    if (capStart)
        emitCap(centers.front(), radii.front(), -tangents.front());
    if (capEnd)
        emitCap(centers.back(), radii.back(), tangents.back());
}

void addTorus(Mesh &mesh, const Vec3 &center, double majorR, double minorR,
              int majorSegs, int minorSegs, Part part)
{
    if (majorSegs < 6 || minorSegs < 4 || majorR <= 1e-6 || minorR <= 1e-6)
        return;

    std::vector<std::vector<int>> rings(static_cast<size_t>(majorSegs),
                                        std::vector<int>(static_cast<size_t>(minorSegs)));
    for (int i = 0; i < majorSegs; ++i) {
        const double u = 2.0 * kPi * double(i) / double(majorSegs);
        const double cu = std::cos(u);
        const double su = std::sin(u);
        const Vec3 ringCenter = {center.x + majorR * cu, center.y, center.z + majorR * su};
        for (int j = 0; j < minorSegs; ++j) {
            const double v = 2.0 * kPi * double(j) / double(minorSegs);
            const double cv = std::cos(v);
            const double sv = std::sin(v);
            const Vec3 normal = {cv * cu, sv, cv * su};
            rings[size_t(i)][size_t(j)] = addSmoothVertex(mesh, ringCenter + normal * minorR, normal);
        }
    }

    for (int i = 0; i < majorSegs; ++i) {
        const int iNext = (i + 1) % majorSegs;
        for (int j = 0; j < minorSegs; ++j) {
            const int jNext = (j + 1) % minorSegs;
            addOrientedQuad(mesh, rings[size_t(i)][size_t(j)], rings[size_t(iNext)][size_t(j)],
                            rings[size_t(iNext)][size_t(jNext)], rings[size_t(i)][size_t(jNext)], part);
        }
    }
}

void addPropellerBlade(Mesh &mesh, const Vec3 &hubCenter, double yawAngle, double radius, Part part)
{
    constexpr int kSpanStations = 10;
    constexpr int kProfilePts = 10;
    const double rStart = 0.06;
    const double span = std::max(0.05, radius - rStart);

    const Vec3 dir = {std::cos(yawAngle), 0.0, std::sin(yawAngle)};
    const Vec3 chordBase = {-std::sin(yawAngle), 0.0, std::cos(yawAngle)};
    const Vec3 upBase = {0.0, 1.0, 0.0};

    std::vector<std::vector<int>> stations(static_cast<size_t>(kSpanStations),
                                           std::vector<int>(static_cast<size_t>(kProfilePts)));
    for (int i = 0; i < kSpanStations; ++i) {
        const double s = double(i) / double(kSpanStations - 1);
        const double r = rStart + s * span;
        const double halfChord = 0.024 + 0.044 * std::sin(kPi * std::pow(s, 0.72));
        const double halfThick = std::max(0.003, 0.011 * (1.0 - 0.72 * s));
        const double twist = (22.0 - 12.0 * s) * kPi / 180.0;
        const double ct = std::cos(twist);
        const double st = std::sin(twist);
        const Vec3 localC = chordBase * ct + upBase * st;
        const Vec3 localU = -chordBase * st + upBase * ct;
        const Vec3 spanCenter = hubCenter + dir * r;

        for (int j = 0; j < kProfilePts; ++j) {
            const double phi = 2.0 * kPi * double(j) / double(kProfilePts);
            const double cp = std::cos(phi);
            const double sp = std::sin(phi);
            const Vec3 pos = spanCenter + localC * (halfChord * cp) + localU * (halfThick * sp);
            const Vec3 nrm = localC * (cp / halfChord) + localU * (sp / halfThick);
            stations[size_t(i)][size_t(j)] = addSmoothVertex(mesh, pos, nrm);
        }
    }

    for (int i = 0; i + 1 < kSpanStations; ++i) {
        for (int j = 0; j < kProfilePts; ++j) {
            const int jNext = (j + 1) % kProfilePts;
            addOrientedQuad(mesh, stations[size_t(i)][size_t(j)], stations[size_t(i + 1)][size_t(j)],
                            stations[size_t(i + 1)][size_t(jNext)], stations[size_t(i)][size_t(jNext)], part);
        }
    }

    const int tipIdx = addSmoothVertex(mesh, hubCenter + dir * (radius + 0.012), dir);
    const auto &tipRing = stations.back();
    for (int j = 0; j < kProfilePts; ++j) {
        const int jNext = (j + 1) % kProfilePts;
        addOrientedTri(mesh, tipIdx, tipRing[size_t(j)], tipRing[size_t(jNext)], part);
    }
}

// 内置高模四旋翼无人机：平滑顶点法线、无边框线（约 2 万三角面），直观展现显卡平滑着色的立体效果
Mesh buildQuadcopter()
{
    Mesh mesh;
    mesh.showEdges = false;

    // 1. 主机身与底部电池舱
    addEllipsoid(mesh, {0.0, 0.0, 0.02}, {0.42, 0.16, 0.66}, 40, 20, Part::Body);
    addEllipsoid(mesh, {0.0, -0.14, -0.02}, {0.26, 0.10, 0.44}, 32, 16, Part::Body);

    // 2. 顶部流线型座舱盖
    addEllipsoid(mesh, {0.0, 0.11, 0.10}, {0.29, 0.12, 0.42}, 36, 16, Part::Canopy, 0.0, kPi * 0.55);

    // 3. 后置 GPS 蘑菇头桅杆与顶盖
    addLathe(mesh, {0.0, 0.18, -0.24}, {
        {0.036, 0.0},
        {0.030, 0.13},
        {0.068, 0.145},
        {0.102, 0.16},
        {0.0, 0.165}
    }, 28, Part::Canopy);
    addTorus(mesh, {0.0, 0.34, -0.24}, 0.10, 0.013, 28, 12, Part::Accent);
    addEllipsoid(mesh, {0.0, 0.355, -0.24}, {0.10, 0.052, 0.10}, 28, 12, Part::Canopy);

    // 4. 机头 FPV 云台相机（+Z 方向）与机头朝向灯带
    addEllipsoid(mesh, {0.0, -0.04, 0.64}, {0.14, 0.11, 0.12}, 26, 14, Part::Canopy);
    addEllipsoid(mesh, {0.0, -0.04, 0.725}, {0.095, 0.095, 0.04}, 26, 12, Part::Accent);
    addEllipsoid(mesh, {0.0, -0.04, 0.745}, {0.072, 0.072, 0.045}, 26, 12, Part::Canopy);

    {
        std::vector<Vec3> ledPts;
        std::vector<double> ledRadii;
        constexpr int kLedPts = 14;
        for (int i = 0; i < kLedPts; ++i) {
            const double t = -1.0 + 2.0 * double(i) / double(kLedPts - 1);
            ledPts.push_back({t * 0.22, 0.045, 0.67 - 0.07 * t * t});
            ledRadii.push_back(0.016);
        }
        addTubeAlongCurve(mesh, ledPts, ledRadii, 12, Part::Accent);
    }

    // 5. 四条 X 型机臂、方向套环、无刷电机、桨叶保护圈与三叶螺旋桨
    struct ArmSpec
    {
        double sx = 1.0;
        double sz = 1.0;
        bool isFront = false;
        double basePropAngle = 0.0;
    };
    const ArmSpec arms[] = {
        { 1.0,  1.0, true,  0.25},
        {-1.0,  1.0, true,  0.90},
        { 1.0, -1.0, false, 0.55},
        {-1.0, -1.0, false, 1.25},
    };

    for (const ArmSpec &arm : arms) {
        const Vec3 tip = {arm.sx * 0.92, 0.03, arm.sz * 0.92};

        std::vector<Vec3> armPts;
        std::vector<double> armRadii;
        constexpr int kArmPts = 12;
        for (int i = 0; i < kArmPts; ++i) {
            const double t = double(i) / double(kArmPts - 1);
            armPts.push_back({
                arm.sx * (0.24 + (0.92 - 0.24) * t),
                -0.01 + 0.04 * std::sin(kPi * 0.5 * t),
                arm.sz * (0.30 + (0.92 - 0.30) * t)
            });
            armRadii.push_back(0.062 - 0.014 * t);
        }
        addTubeAlongCurve(mesh, armPts, armRadii, 18, Part::Body);

        // 机臂中部区分前后的颜色套环（前臂高亮强调色，后臂机翼色）
        std::vector<Vec3> collarPts;
        std::vector<double> collarRadii;
        for (int i = 0; i < 6; ++i) {
            const double t = 0.42 + 0.22 * double(i) / 5.0;
            collarPts.push_back({
                arm.sx * (0.24 + (0.92 - 0.24) * t),
                -0.01 + 0.04 * std::sin(kPi * 0.5 * t),
                arm.sz * (0.30 + (0.92 - 0.30) * t)
            });
            collarRadii.push_back((0.062 - 0.014 * t) + 0.010);
        }
        addTubeAlongCurve(mesh, collarPts, collarRadii, 18, arm.isFront ? Part::Accent : Part::Wing);

        // 多阶无刷电机外转子与桨毂锥帽
        addLathe(mesh, tip, {
            {0.0, -0.05},
            {0.085, -0.05},
            {0.105, -0.01},
            {0.105, 0.09},
            {0.092, 0.115},
            {0.092, 0.14},
            {0.045, 0.145},
            {0.0, 0.145}
        }, 32, arm.isFront ? Part::Accent : Part::Body);

        addLathe(mesh, {tip.x, tip.y + 0.145, tip.z}, {
            {0.0, 0.0},
            {0.068, 0.0},
            {0.058, 0.032},
            {0.028, 0.055},
            {0.0, 0.068}
        }, 28, Part::Canopy);

        // 保护圈 + 2 根径向支架
        const Vec3 guardCenter = {tip.x, tip.y + 0.12, tip.z};
        addTorus(mesh, guardCenter, 0.62, 0.030, 40, 14, Part::Wing);
        const double inwardAngle = std::atan2(-arm.sz, -arm.sx);
        for (const double offset : {-0.75, 0.75}) {
            const double a = inwardAngle + offset;
            std::vector<Vec3> strutPts;
            std::vector<double> strutRadii;
            for (int k = 0; k < 8; ++k) {
                const double t = double(k) / 7.0;
                const double r = 0.08 + (0.62 - 0.08) * t;
                strutPts.push_back({
                    tip.x + std::cos(a) * r,
                    tip.y + 0.01 + 0.11 * t,
                    tip.z + std::sin(a) * r
                });
                strutRadii.push_back(0.018);
            }
            addTubeAlongCurve(mesh, strutPts, strutRadii, 10, Part::Body);
        }

        // 三叶扭转螺旋桨
        const Vec3 hubCenter = {tip.x, tip.y + 0.165, tip.z};
        for (int b = 0; b < 3; ++b)
            addPropellerBlade(mesh, hubCenter, arm.basePropAngle + 2.0 * kPi * double(b) / 3.0, 0.56, Part::Wing);
    }

    // 6. 左右弓形起落架滑橇及四根斜撑腿
    for (const double sx : {-1.0, 1.0}) {
        std::vector<Vec3> skidPts;
        std::vector<double> skidRadii;
        constexpr int kSkidPts = 16;
        for (int i = 0; i < kSkidPts; ++i) {
            const double t = -1.0 + 2.0 * double(i) / double(kSkidPts - 1);
            const double lift = std::max(0.0, (std::abs(t) - 0.65) / 0.35);
            skidPts.push_back({sx * 0.34, -0.34 + 0.08 * lift * lift, t * 0.62});
            skidRadii.push_back(0.022);
        }
        addTubeAlongCurve(mesh, skidPts, skidRadii, 14, Part::Canopy);

        for (const double sz : {-1.0, 1.0}) {
            std::vector<Vec3> legPts;
            std::vector<double> legRadii;
            for (int k = 0; k < 8; ++k) {
                const double t = double(k) / 7.0;
                legPts.push_back({
                    sx * (0.24 + 0.10 * t),
                    -0.07 - 0.27 * t,
                    sz * (0.24 + 0.10 * t)
                });
                legRadii.push_back(0.024 - 0.004 * t);
            }
            addTubeAlongCurve(mesh, legPts, legRadii, 12, Part::Canopy);
        }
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

Model3DGpuRenderer::MeshData buildGpuMesh(const Mesh &mesh, quint64 revision,
                                          std::vector<std::pair<int, int>> *outUniqueEdges = nullptr,
                                          bool buildTriangles = true)
{
    Model3DGpuRenderer::MeshData data;
    data.revision = revision;
    if (outUniqueEdges)
        outUniqueEdges->clear();

    const int vertexCount = int(mesh.vertices.size());
    if (vertexCount == 0 || mesh.faces.empty())
        return data;

    if (buildTriangles) {
        size_t triangleCount = 0;
        for (const Face &face : mesh.faces) {
            if (face.indices.size() >= 3)
                triangleCount += face.indices.size() - 2;
        }
        data.triangles.reserve(triangleCount * 3);
    }

    const bool includeEdges = mesh.showEdges && int(mesh.faces.size()) <= Model3DGpuRenderer::kMaxEdgeFaces;
    const bool hasVertexNormals = mesh.normals.size() == mesh.vertices.size();
    std::vector<uint64_t> edgeKeys;
    if (includeEdges)
        edgeKeys.reserve(mesh.faces.size() * 4);

    for (const Face &face : mesh.faces) {
        const size_t n = face.indices.size();
        if (n < 3)
            continue;
        bool valid = true;
        for (const int index : face.indices) {
            if (index < 0 || index >= vertexCount) {
                valid = false;
                break;
            }
        }
        if (!valid)
            continue;

        if (buildTriangles) {
            const float partId = float(int(face.part));
            const int i0 = face.indices[0];
            const Vec3 &p0 = mesh.vertices[size_t(i0)];

            if (hasVertexNormals) {
                const Vec3 &vn0 = mesh.normals[size_t(i0)];
                for (size_t i = 1; i + 1 < n; ++i) {
                    const int i1 = face.indices[i];
                    const int i2 = face.indices[i + 1];
                    const Vec3 &p1 = mesh.vertices[size_t(i1)];
                    const Vec3 &p2 = mesh.vertices[size_t(i2)];
                    if (Model3D::length(Model3D::cross(p1 - p0, p2 - p0)) <= 1e-15)
                        continue;
                    const Vec3 &vn1 = mesh.normals[size_t(i1)];
                    const Vec3 &vn2 = mesh.normals[size_t(i2)];
                    data.triangles.push_back({float(p0.x), float(p0.y), float(p0.z),
                                              float(vn0.x), float(vn0.y), float(vn0.z), partId});
                    data.triangles.push_back({float(p1.x), float(p1.y), float(p1.z),
                                              float(vn1.x), float(vn1.y), float(vn1.z), partId});
                    data.triangles.push_back({float(p2.x), float(p2.y), float(p2.z),
                                              float(vn2.x), float(vn2.y), float(vn2.z), partId});
                }
            } else {
                Vec3 normal = Model3D::cross(mesh.vertices[size_t(face.indices[1])] - p0,
                                             mesh.vertices[size_t(face.indices[2])] - p0);
                if (Model3D::length(normal) <= 1e-12) {
                    for (size_t i = 2; i + 1 < n; ++i) {
                        normal = Model3D::cross(mesh.vertices[size_t(face.indices[i])] - p0,
                                                mesh.vertices[size_t(face.indices[i + 1])] - p0);
                        if (Model3D::length(normal) > 1e-12)
                            break;
                    }
                }
                normal = Model3D::normalized(normal);
                if (Model3D::length(normal) > 1e-12) {
                    const float nx = float(normal.x);
                    const float ny = float(normal.y);
                    const float nz = float(normal.z);
                    for (size_t i = 1; i + 1 < n; ++i) {
                        const Vec3 &p1 = mesh.vertices[size_t(face.indices[i])];
                        const Vec3 &p2 = mesh.vertices[size_t(face.indices[i + 1])];
                        if (Model3D::length(Model3D::cross(p1 - p0, p2 - p0)) <= 1e-15)
                            continue;
                        data.triangles.push_back({float(p0.x), float(p0.y), float(p0.z), nx, ny, nz, partId});
                        data.triangles.push_back({float(p1.x), float(p1.y), float(p1.z), nx, ny, nz, partId});
                        data.triangles.push_back({float(p2.x), float(p2.y), float(p2.z), nx, ny, nz, partId});
                    }
                }
            }
        }

        if (includeEdges) {
            for (size_t i = 0; i < n; ++i) {
                int a = face.indices[i];
                int b = face.indices[(i + 1) % n];
                if (a == b)
                    continue;
                if (a > b)
                    std::swap(a, b);
                edgeKeys.push_back((uint64_t(uint32_t(a)) << 32) | uint64_t(uint32_t(b)));
            }
        }
    }

    if (includeEdges && !edgeKeys.empty()) {
        std::sort(edgeKeys.begin(), edgeKeys.end());
        edgeKeys.erase(std::unique(edgeKeys.begin(), edgeKeys.end()), edgeKeys.end());
        if (outUniqueEdges)
            outUniqueEdges->reserve(edgeKeys.size());
        if (buildTriangles)
            data.edges.reserve(edgeKeys.size() * 2);
        for (const uint64_t key : edgeKeys) {
            const int a = int(uint32_t(key >> 32));
            const int b = int(uint32_t(key & 0xFFFFFFFFULL));
            if (outUniqueEdges)
                outUniqueEdges->emplace_back(a, b);
            if (buildTriangles) {
                const Vec3 &pa = mesh.vertices[a];
                const Vec3 &pb = mesh.vertices[b];
                data.edges.push_back({float(pa.x), float(pa.y), float(pa.z), 0.0f, 1.0f, 0.0f, 0.0f});
                data.edges.push_back({float(pb.x), float(pb.y), float(pb.z), 0.0f, 1.0f, 0.0f, 0.0f});
            }
        }
    }

    return data;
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
        , m_gpu(std::make_unique<Model3DGpuRenderer>())
    {
        setMouseTracking(true);
        setCursor(Qt::OpenHandCursor);
        setMinimumSize(120, 100);
        updateBounds();
        rebuildMeshData();
    }

    int rollChannel = 0;
    int pitchChannel = 1;
    int yawChannel = 2;
    bool invertRoll = false;
    bool invertPitch = false;
    bool showGrid = true;
    bool showAxes = false;
    bool showValues = true;
    bool doubleSided = false;  // 默认只画正面；有破面 / 单面片时打开
    bool showEffects = true;   // 尾喷焰 / 航行灯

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

    void loadBuiltin(const QString &builtinId)
    {
        if (isQuadcopterModelId(builtinId)) {
            if (m_quadcopterMesh.faces.empty())
                m_quadcopterMesh = buildQuadcopter();
            m_mesh = m_quadcopterMesh;
            m_modelPath = QString::fromLatin1(kBuiltinQuadcopterId);
        } else {
            m_mesh = m_builtinMesh;
            m_modelPath.clear();
        }
        m_modelUpAxis = QStringLiteral("y");
        updateBounds();
        rebuildMeshData();
        update();
    }

    void restoreBuiltin()
    {
        loadBuiltin(QString());
    }

    bool loadImported(const QString &path, const QString &upAxis, QString *error,
                      QString *notice = nullptr)
    {
        ModelMesh::Mesh imported = ModelMesh::loadFile(path, error);
        if (imported.faces.empty())
            return false;
        ModelMesh::makeYUp(imported, upAxis == QLatin1String("z"));

        // 显卡模式可承载更高面数，软件回退模式控制面数保证流畅
        const int faceLimit = (m_gpu && m_gpu->ensureAvailable())
                                  ? Model3DGpuRenderer::kMaxGpuFaces
                                  : 20000;
        QString simplifyNote;
        ModelMesh::simplify(imported, faceLimit, &simplifyNote);
        if (notice)
            *notice = simplifyNote;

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
        updateBounds();
        rebuildMeshData();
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
        if (showEffects)
            drawEffectsBack(painter, camera, focal, center);
        drawModel(painter, camera, focal, center);
        if (showEffects)
            drawEffectsFront(painter, camera, focal, center);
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

    void rebuildMeshData()
    {
        ++m_meshRevision;
        m_cacheValid = false;

        const bool gpuReady = m_gpu && m_gpu->ensureAvailable();
        Model3DGpuRenderer::MeshData gpuData = buildGpuMesh(m_mesh, m_meshRevision, &m_cpuEdges, gpuReady);
        if (gpuReady)
            m_gpu->setMesh(gpuData);
    }

    void drawModel(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        if (width() <= 0 || height() <= 0)
            return;

        const std::array<QColor, 5> partColors = {
            partColor(Part::Body),
            partColor(Part::Wing),
            partColor(Part::Accent),
            partColor(Part::Canopy),
            partColor(Part::Imported),
        };
        const QColor edgeColor = modelEdgeColor();

        const bool useGpu = m_gpu && m_gpu->ensureAvailable();
        double scale = useGpu ? qMax(devicePixelRatioF(), 1.0) : qMax(devicePixelRatioF(), 1.5);
        int imageWidth = qMax(1, int(std::lround(width() * scale)));
        int imageHeight = qMax(1, int(std::lround(height() * scale)));

        ModelCacheKey key;
        key.imageWidth = imageWidth;
        key.imageHeight = imageHeight;
        key.meshRevision = m_meshRevision;
        key.roll = roll;
        key.pitch = pitch;
        key.yaw = yaw;
        key.cameraYaw = cameraYaw;
        key.cameraPitch = cameraPitch;
        key.cameraDistance = cameraDistance;
        key.focal = focal;
        key.doubleSided = doubleSided;
        key.usedGpu = useGpu;
        for (size_t i = 0; i < partColors.size(); ++i)
            key.partColors[i] = partColors[i].rgba();
        key.edgeColor = edgeColor.rgba();

        if (!m_cacheValid || !(key == m_cacheKey)) {
            bool renderedByGpu = false;
            if (useGpu) {
                Model3DGpuRenderer::RenderParams params;
                params.pixelSize = QSize(imageWidth, imageHeight);
                params.camera = camera;
                params.focalPixels = focal * scale;
                params.roll = roll;
                params.pitch = pitch;
                params.yaw = yaw;
                params.doubleSided = doubleSided;
                params.partColors = partColors;
                params.edgeColor = edgeColor;
                renderedByGpu = m_gpu->render(params, &m_cachedModel);
            }

            if (!renderedByGpu) {
                scale = qMax(devicePixelRatioF(), 1.5);
                imageWidth = qMax(1, int(std::lround(width() * scale)));
                imageHeight = qMax(1, int(std::lround(height() * scale)));
                key.imageWidth = imageWidth;
                key.imageHeight = imageHeight;
                key.usedGpu = false;
                if (!m_cacheValid || !(key == m_cacheKey)) {
                    drawModelCpu(camera, focal * scale, QPointF(center.x() * scale, center.y() * scale),
                                 imageWidth, imageHeight, partColors, edgeColor, &m_cachedModel);
                }
            }

            m_cacheKey = key;
            m_cacheValid = true;
        }

        painter.drawImage(QRectF(0, 0, width(), height()), m_cachedModel);
    }

    void drawModelCpu(const Model3D::Camera &camera, double focalPixels, const QPointF &centerPixels,
                      int imageWidth, int imageHeight, const std::array<QColor, 5> &partColors,
                      const QColor &edgeColor, QImage *outImage)
    {
        if (!outImage || imageWidth <= 0 || imageHeight <= 0)
            return;

        // 软件 z-buffer（显卡不可用时的回退路径）：复用缓冲区、步进重心坐标、去重并混合描边
        if (outImage->size() != QSize(imageWidth, imageHeight)
            || outImage->format() != QImage::Format_ARGB32_Premultiplied) {
            *outImage = QImage(imageWidth, imageHeight, QImage::Format_ARGB32_Premultiplied);
        }
        outImage->fill(0);

        const size_t pixelCount = size_t(imageWidth) * size_t(imageHeight);
        m_cpuDepth.assign(pixelCount, 0.0f);

        const size_t vertexCount = m_mesh.vertices.size();
        m_cpuWorld.resize(vertexCount);
        m_cpuScreen.resize(vertexCount);
        m_cpuInvZ.resize(vertexCount);
        m_cpuVisible.resize(vertexCount);

        for (size_t i = 0; i < vertexCount; ++i) {
            m_cpuWorld[i] = Model3D::rotateAttitude(m_mesh.vertices[i], roll, pitch, yaw);
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            const bool ok = Model3D::project(camera, m_cpuWorld[i], focalPixels,
                                             centerPixels.x(), centerPixels.y(), &x, &y, &z);
            m_cpuVisible[i] = ok ? uint8_t(1) : uint8_t(0);
            m_cpuScreen[i] = QPointF(x, y);
            m_cpuInvZ[i] = (ok && z > 0.0) ? (1.0 / z) : 0.0;
        }

        m_cpuVisibleFaces.clear();
        if (m_cpuVisibleFaces.capacity() < m_mesh.faces.size())
            m_cpuVisibleFaces.reserve(m_mesh.faces.size());

        constexpr double ambient = 0.38;
        const Model3D::Vec3 lightDirection = Model3D::normalized({-0.45, 0.85, 0.55});

        for (size_t faceIndex = 0; faceIndex < m_mesh.faces.size(); ++faceIndex) {
            const Face &face = m_mesh.faces[faceIndex];
            const size_t count = face.indices.size();
            if (count < 3)
                continue;

            bool faceVisible = true;
            for (const int index : face.indices) {
                if (index < 0 || index >= int(vertexCount) || !m_cpuVisible[index]) {
                    faceVisible = false;
                    break;
                }
            }
            if (!faceVisible)
                continue;

            const Model3D::Vec3 &a = m_cpuWorld[face.indices[0]];
            const Model3D::Vec3 &b = m_cpuWorld[face.indices[1]];
            const Model3D::Vec3 &c = m_cpuWorld[face.indices[2]];
            Model3D::Vec3 normal = Model3D::cross(b - a, c - a);
            if (Model3D::length(normal) <= 1e-12) {
                for (size_t i = 2; i + 1 < count; ++i) {
                    normal = Model3D::cross(m_cpuWorld[face.indices[i]] - a,
                                            m_cpuWorld[face.indices[i + 1]] - a);
                    if (Model3D::length(normal) > 1e-12)
                        break;
                }
            }
            normal = Model3D::normalized(normal);
            if (Model3D::length(normal) <= 1e-12)
                continue;

            const Model3D::Vec3 faceCenter = (a + b + c) * (1.0 / 3.0);
            const Model3D::Vec3 toCamera = Model3D::normalized(camera.position - faceCenter);
            const double facing = Model3D::dot(normal, toCamera);
            if (!doubleSided && facing <= 0.0)
                continue;
            if (doubleSided && facing < 0.0)
                normal = -normal;

            const double diffuse = std::max(0.0, Model3D::dot(normal, lightDirection));
            const double brightness = ambient + (1.0 - ambient) * diffuse;
            const size_t partIdx = std::min<size_t>(size_t(face.part), partColors.size() - 1);
            const QColor color = shaded(partColors[partIdx], brightness);
            m_cpuVisibleFaces.push_back({faceIndex, qRgba(color.red(), color.green(), color.blue(), 255)});
        }

        const auto edgeFunction = [](const QPointF &a, const QPointF &b, double x, double y) {
            return (x - a.x()) * (b.y() - a.y()) - (y - a.y()) * (b.x() - a.x());
        };

        const int strideBytes = outImage->bytesPerLine();
        uchar *imageBits = outImage->bits();

        // 1. 填三角形，步进重心坐标并按像素比较深度
        for (const CpuVisibleFace &visibleFace : m_cpuVisibleFaces) {
            const Face &face = m_mesh.faces[visibleFace.faceIndex];
            const size_t count = face.indices.size();
            const int i0 = face.indices[0];
            const QPointF &a = m_cpuScreen[i0];
            const double za = m_cpuInvZ[i0];

            for (size_t i = 1; i + 1 < count; ++i) {
                const int i1 = face.indices[i];
                const int i2 = face.indices[i + 1];
                const QPointF &b = m_cpuScreen[i1];
                const QPointF &c = m_cpuScreen[i2];
                const double zb = m_cpuInvZ[i1];
                const double zc = m_cpuInvZ[i2];

                const double area = edgeFunction(a, b, c.x(), c.y());
                if (std::abs(area) < 1e-9)
                    continue;
                const double invArea = 1.0 / area;

                const int minX = std::max(0, int(std::floor(std::min({a.x(), b.x(), c.x()}))));
                const int maxX = std::min(imageWidth - 1, int(std::ceil(std::max({a.x(), b.x(), c.x()}))));
                const int minY = std::max(0, int(std::floor(std::min({a.y(), b.y(), c.y()}))));
                const int maxY = std::min(imageHeight - 1, int(std::ceil(std::max({a.y(), b.y(), c.y()}))));
                if (minX > maxX || minY > maxY)
                    continue;

                const double startX = minX + 0.5;
                const double startY = minY + 0.5;
                double w0Row = edgeFunction(b, c, startX, startY) * invArea;
                double w1Row = edgeFunction(c, a, startX, startY) * invArea;
                double w2Row = edgeFunction(a, b, startX, startY) * invArea;

                const double dw0Dx = (c.y() - b.y()) * invArea;
                const double dw0Dy = (b.x() - c.x()) * invArea;
                const double dw1Dx = (a.y() - c.y()) * invArea;
                const double dw1Dy = (c.x() - a.x()) * invArea;
                const double dw2Dx = (b.y() - a.y()) * invArea;
                const double dw2Dy = (a.x() - b.x()) * invArea;

                double zRow = w0Row * za + w1Row * zb + w2Row * zc;
                const double dzDx = dw0Dx * za + dw1Dx * zb + dw2Dx * zc;
                const double dzDy = dw0Dy * za + dw1Dy * zb + dw2Dy * zc;

                for (int y = minY; y <= maxY; ++y) {
                    QRgb *line = reinterpret_cast<QRgb *>(imageBits + qsizetype(y) * strideBytes);
                    float *depthLine = m_cpuDepth.data() + size_t(y) * size_t(imageWidth);
                    double w0 = w0Row;
                    double w1 = w1Row;
                    double w2 = w2Row;
                    double value = zRow;
                    for (int x = minX; x <= maxX; ++x) {
                        if (w0 >= -1e-7 && w1 >= -1e-7 && w2 >= -1e-7 && value > depthLine[x]) {
                            depthLine[x] = float(value);
                            line[x] = visibleFace.color;
                        }
                        w0 += dw0Dx;
                        w1 += dw1Dx;
                        w2 += dw2Dx;
                        value += dzDx;
                    }
                    w0Row += dw0Dy;
                    w1Row += dw1Dy;
                    w2Row += dw2Dy;
                    zRow += dzDy;
                }
            }
        }

        // 2. 描边：去重后的外边界按深度测试，并用预乘 SourceOver 混合盖在可见面上
        const int edgeA = edgeColor.alpha();
        if (!m_cpuEdges.empty() && edgeA > 0) {
            const int edgeR = (edgeColor.red() * edgeA + 127) / 255;
            const int edgeG = (edgeColor.green() * edgeA + 127) / 255;
            const int edgeB = (edgeColor.blue() * edgeA + 127) / 255;
            const int invA = 255 - edgeA;
            const QRgb edgePremul = qRgba(edgeR, edgeG, edgeB, edgeA);

            for (const auto &edge : m_cpuEdges) {
                const int ia = edge.first;
                const int ib = edge.second;
                if (ia < 0 || ia >= int(vertexCount) || ib < 0 || ib >= int(vertexCount))
                    continue;
                if (!m_cpuVisible[ia] || !m_cpuVisible[ib])
                    continue;

                const QPointF &pa = m_cpuScreen[ia];
                const QPointF &pb = m_cpuScreen[ib];
                if (std::max(pa.x(), pb.x()) < 0.0 || std::min(pa.x(), pb.x()) >= double(imageWidth)
                    || std::max(pa.y(), pb.y()) < 0.0 || std::min(pa.y(), pb.y()) >= double(imageHeight)) {
                    continue;
                }

                const double za = m_cpuInvZ[ia];
                const double zb = m_cpuInvZ[ib];
                const double dx = pb.x() - pa.x();
                const double dy = pb.y() - pa.y();
                const double rawSteps = std::ceil(std::max(std::abs(dx), std::abs(dy)));
                if (rawSteps <= 0.0)
                    continue;

                double tMin = 0.0;
                double tMax = 1.0;
                if (rawSteps > double((imageWidth + imageHeight) * 4)) {
                    auto clip = [&](double p, double q) {
                        if (std::abs(p) < 1e-12)
                            return q >= 0.0;
                        const double r = q / p;
                        if (p < 0.0) {
                            if (r > tMax)
                                return false;
                            if (r > tMin)
                                tMin = r;
                        } else {
                            if (r < tMin)
                                return false;
                            if (r < tMax)
                                tMax = r;
                        }
                        return true;
                    };
                    if (!clip(-dx, pa.x() + 1.0) || !clip(dx, double(imageWidth) - pa.x())
                        || !clip(-dy, pa.y() + 1.0) || !clip(dy, double(imageHeight) - pa.y())) {
                        continue;
                    }
                }

                const QPointF clippedA(pa.x() + dx * tMin, pa.y() + dy * tMin);
                const QPointF clippedB(pa.x() + dx * tMax, pa.y() + dy * tMax);
                const double clippedZa = za + (zb - za) * tMin;
                const double clippedZb = za + (zb - za) * tMax;
                const double cdx = clippedB.x() - clippedA.x();
                const double cdy = clippedB.y() - clippedA.y();
                const int steps = int(std::ceil(std::max(std::abs(cdx), std::abs(cdy))));
                if (steps <= 0)
                    continue;

                const double invSteps = 1.0 / double(steps);
                const double stepX = cdx * invSteps;
                const double stepY = cdy * invSteps;
                const double stepZ = (clippedZb - clippedZa) * invSteps;
                double px = clippedA.x();
                double py = clippedA.y();
                double pv = clippedZa;

                for (int i = 0; i <= steps; ++i) {
                    const int x = int(std::lround(px));
                    const int y = int(std::lround(py));
                    if (x >= 0 && x < imageWidth && y >= 0 && y < imageHeight) {
                        const size_t index = size_t(y) * size_t(imageWidth) + size_t(x);
                        if (pv * 1.001 > m_cpuDepth[index]) {
                            QRgb *line = reinterpret_cast<QRgb *>(imageBits + qsizetype(y) * strideBytes);
                            const QRgb dst = line[x];
                            if (dst == 0) {
                                line[x] = edgePremul;
                            } else {
                                const int r = std::min(255, edgeR + (qRed(dst) * invA + 127) / 255);
                                const int g = std::min(255, edgeG + (qGreen(dst) * invA + 127) / 255);
                                const int b = std::min(255, edgeB + (qBlue(dst) * invA + 127) / 255);
                                const int a = std::min(255, edgeA + (qAlpha(dst) * invA + 127) / 255);
                                line[x] = qRgba(r, g, b, a);
                            }
                        }
                    }
                    px += stepX;
                    py += stepY;
                    pv += stepZ;
                }
            }
        }
    }

    bool projectBody(const Model3D::Camera &camera, double focal, const QPointF &center,
                     const Model3D::Vec3 &body, QPointF *screen, double *viewZ = nullptr) const
    {
        const Model3D::Vec3 world = Model3D::rotateAttitude(body, roll, pitch, yaw);
        double x = 0;
        double y = 0;
        double z = 0;
        if (!Model3D::project(camera, world, focal, center.x(), center.y(), &x, &y, &z))
            return false;
        *screen = QPointF(x, y);
        if (viewZ)
            *viewZ = z;
        return true;
    }

    void updateBounds()
    {
        if (m_mesh.vertices.empty()) {
            m_boundsMin = {};
            m_boundsMax = {};
            return;
        }
        m_boundsMin = m_boundsMax = m_mesh.vertices.front();
        m_wingLeft = m_wingRight = m_mesh.vertices.front();
        for (const Model3D::Vec3 &vertex : m_mesh.vertices) {
            m_boundsMin.x = std::min(m_boundsMin.x, vertex.x);
            m_boundsMin.y = std::min(m_boundsMin.y, vertex.y);
            m_boundsMin.z = std::min(m_boundsMin.z, vertex.z);
            m_boundsMax.x = std::max(m_boundsMax.x, vertex.x);
            m_boundsMax.y = std::max(m_boundsMax.y, vertex.y);
            m_boundsMax.z = std::max(m_boundsMax.z, vertex.z);
            if (vertex.x < m_wingLeft.x)
                m_wingLeft = vertex;
            if (vertex.x > m_wingRight.x)
                m_wingRight = vertex;
        }
    }

    // 画在模型后面的：尾喷焰（模型会把喷口根部盖住）
    void drawEffectsBack(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        if (m_mesh.vertices.empty() || isQuadcopterModelId(m_modelPath))
            return;

        const double centerY = (m_boundsMin.y + m_boundsMax.y) * 0.5;
        const double size = std::max({m_boundsMax.x - m_boundsMin.x,
                                      m_boundsMax.y - m_boundsMin.y,
                                      m_boundsMax.z - m_boundsMin.z});
        if (size <= 1e-6)
            return;

        const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
        const double flicker = 0.86 + 0.10 * std::sin(now * 27.0) + 0.05 * std::sin(now * 43.0 + 1.3);

        QPointF tail;
        if (!projectBody(camera, focal, center, {0, centerY, m_boundsMin.z}, &tail))
            return;

        // 尾喷焰：根部一个小圆，往 -Z 拉一个尖
        const double rootRadius = size * 0.05;
        QPointF top;
        QPointF bottom;
        if (!projectBody(camera, focal, center, {0, centerY + rootRadius, m_boundsMin.z}, &top)
            || !projectBody(camera, focal, center, {0, centerY - rootRadius, m_boundsMin.z}, &bottom)) {
            return;
        }
        const double length = size * (0.22 + 0.07 * flicker);
        QPointF tip;
        if (!projectBody(camera, focal, center,
                         {0, centerY + size * 0.02 * std::sin(now * 31.0), m_boundsMin.z - length},
                         &tip)) {
            return;
        }

        QLinearGradient outerGradient(tail, tip);
        QColor outer = Theme::color(QStringLiteral("danger"));
        outer.setAlpha(150);
        outerGradient.setColorAt(0.0, outer);
        outer.setAlpha(0);
        outerGradient.setColorAt(1.0, outer);
        QPainterPath flame;
        flame.moveTo(top);
        flame.quadTo((top + tip) * 0.5 + QPointF(-size * 0.025, 0), tip);
        flame.quadTo((bottom + tip) * 0.5 + QPointF(size * 0.025, 0), bottom);
        flame.closeSubpath();
        painter.setPen(Qt::NoPen);
        painter.setBrush(outerGradient);
        painter.drawPath(flame);

        QLinearGradient innerGradient(tail, tip);
        QColor inner = Theme::color(QStringLiteral("warning"));
        inner.setAlpha(235);
        innerGradient.setColorAt(0.0, inner);
        inner.setAlpha(0);
        innerGradient.setColorAt(1.0, inner);
        const QPointF innerTip = tail + (tip - tail) * 0.72;
        QPainterPath innerFlame;
        innerFlame.moveTo(tail + (top - tail) * 0.42);
        innerFlame.quadTo((innerTip + (tail + (top - tail) * 0.42)) * 0.5, innerTip);
        innerFlame.quadTo((innerTip + (tail + (bottom - tail) * 0.42)) * 0.5,
                          tail + (bottom - tail) * 0.42);
        innerFlame.closeSubpath();
        painter.setBrush(innerGradient);
        painter.drawPath(innerFlame);
    }

    // 画在模型前面的：喷口辉光 + 左右航行灯 + 尾灯频闪
    void drawEffectsFront(QPainter &painter, const Model3D::Camera &camera, double focal, const QPointF &center)
    {
        if (m_mesh.vertices.empty())
            return;

        const double centerY = (m_boundsMin.y + m_boundsMax.y) * 0.5;
        const double centerZ = (m_boundsMin.z + m_boundsMax.z) * 0.5;
        const double size = std::max({m_boundsMax.x - m_boundsMin.x,
                                      m_boundsMax.y - m_boundsMin.y,
                                      m_boundsMax.z - m_boundsMin.z});
        if (size <= 1e-6)
            return;

        const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;

        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setPen(Qt::NoPen);

        auto glow = [&](const QPointF &point, const QColor &color, double radius, bool core) {
            QColor inner = color;
            inner.setAlpha(180);
            QRadialGradient gradient(point, radius);
            gradient.setColorAt(0.0, inner);
            inner.setAlpha(0);
            gradient.setColorAt(1.0, inner);
            painter.setBrush(gradient);
            painter.drawEllipse(point, radius, radius);
            if (core) {
                QColor centerColor = color;
                centerColor.setAlpha(255);
                painter.setBrush(centerColor);
                painter.drawEllipse(point, radius * 0.20, radius * 0.20);
            }
        };

        // 半径是模型世界单位，要按投影距离换成屏幕像素，否则只有 1 像素、根本看不见
        auto glowAt = [&](const Model3D::Vec3 &body, const QColor &color, double worldRadius, bool core) {
            QPointF point;
            double z = 0;
            if (!projectBody(camera, focal, center, body, &point, &z))
                return;
            glow(point, color, worldRadius * focal / z, core);
        };

        if (!isQuadcopterModelId(m_modelPath)) {
            const double pulse = 0.9 + 0.1 * std::sin(now * 23.0);
            glowAt({0, centerY, m_boundsMin.z}, Theme::color(QStringLiteral("warning")),
                   size * 0.14 * pulse, false);
            glowAt({0, centerY, m_boundsMin.z}, Theme::color(QStringLiteral("text")),
                   size * 0.035, true);
        }

        // 航行灯直接放在左右最外侧的顶点上（机翼的翼尖），不要用包围盒中心去猜
        glowAt(m_wingLeft, Theme::color(QStringLiteral("danger")), size * 0.06, true);
        glowAt(m_wingRight, Theme::color(QStringLiteral("success")), size * 0.06, true);

        if (std::fmod(now, 1.2) < 0.09) {
            glowAt({0, m_boundsMax.y, centerZ}, Theme::color(QStringLiteral("text")),
                   size * 0.06, true);
        }

        painter.restore();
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

    struct ModelCacheKey
    {
        int imageWidth = 0;
        int imageHeight = 0;
        quint64 meshRevision = 0;
        double roll = 0.0;
        double pitch = 0.0;
        double yaw = 0.0;
        double cameraYaw = 0.0;
        double cameraPitch = 0.0;
        double cameraDistance = 0.0;
        double focal = 0.0;
        bool doubleSided = false;
        bool usedGpu = false;
        std::array<QRgb, 5> partColors{};
        QRgb edgeColor = 0;

        bool operator==(const ModelCacheKey &other) const
        {
            return imageWidth == other.imageWidth
                && imageHeight == other.imageHeight
                && meshRevision == other.meshRevision
                && roll == other.roll
                && pitch == other.pitch
                && yaw == other.yaw
                && cameraYaw == other.cameraYaw
                && cameraPitch == other.cameraPitch
                && cameraDistance == other.cameraDistance
                && focal == other.focal
                && doubleSided == other.doubleSided
                && usedGpu == other.usedGpu
                && partColors == other.partColors
                && edgeColor == other.edgeColor;
        }
    };

    struct CpuVisibleFace
    {
        size_t faceIndex = 0;
        QRgb color = 0;
    };

    Mesh m_builtinMesh;
    Mesh m_quadcopterMesh;
    Mesh m_mesh;
    std::unique_ptr<Model3DGpuRenderer> m_gpu;
    quint64 m_meshRevision = 0;
    std::vector<std::pair<int, int>> m_cpuEdges;
    QImage m_cachedModel;
    ModelCacheKey m_cacheKey;
    bool m_cacheValid = false;
    std::vector<float> m_cpuDepth;
    std::vector<Model3D::Vec3> m_cpuWorld;
    std::vector<QPointF> m_cpuScreen;
    std::vector<double> m_cpuInvZ;
    std::vector<uint8_t> m_cpuVisible;
    std::vector<CpuVisibleFace> m_cpuVisibleFaces;
    Model3D::Vec3 m_boundsMin;
    Model3D::Vec3 m_boundsMax;
    Model3D::Vec3 m_wingLeft;
    Model3D::Vec3 m_wingRight;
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

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &AttitudeTile::refresh);
    m_timer->setInterval(16);
    refresh();
}

void AttitudeTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    m_view->initialized = false;
    refresh();
    m_timer->start();
}
void AttitudeTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
}

void AttitudeTile::refresh()
{
    auto read = [this](int channel, bool *ok) {
        if (channel < 0 || channel >= m_store->count() || m_store->channel(channel).samples.isEmpty()) {
            *ok = false;
            return 0.0;
        }
        const float value = m_store->displayValue(channel, displayLag(), 1);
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
    else if (m_view->showEffects)
        m_view->update();  // 没有新数据时，喷焰 / 灯光 / 尾迹也要继续动
}

// 右键菜单最上面加「重置视角」；基类后面接「设置… / 改名… / 关闭」
void AttitudeTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("重置视角"), this, [this] { m_view->resetCamera(); });

    QMenu *modelMenu = menu->addMenu(tr("内置模型"));
    QAction *aircraftAction = modelMenu->addAction(tr("内置飞机"), this, [this] {
        m_view->loadBuiltin(QString());
    });
    aircraftAction->setCheckable(true);
    aircraftAction->setChecked(isBuiltinModelId(m_view->modelPath())
                               && !isQuadcopterModelId(m_view->modelPath()));

    QAction *quadAction = modelMenu->addAction(tr("内置无人机（高模）"), this, [this] {
        m_view->loadBuiltin(QString::fromLatin1(kBuiltinQuadcopterId));
    });
    quadAction->setCheckable(true);
    quadAction->setChecked(isQuadcopterModelId(m_view->modelPath()));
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

    // 模型选择：支持切换内置模型（低多边形飞机 / 高模四旋翼无人机），或载入外部 OBJ / STL
    QString modelPath = m_view->modelPath();
    const QString modelUpAxis = m_view->modelUpAxis();

    auto *modelRow = new QWidget(&dialog);
    auto *modelRowLayout = new QHBoxLayout(modelRow);
    modelRowLayout->setContentsMargins(0, 0, 0, 0);
    auto *modelBox = new QComboBox(modelRow);
    modelBox->addItem(tr("内置飞机"), QString());
    modelBox->addItem(tr("内置无人机（高模）"), QString::fromLatin1(kBuiltinQuadcopterId));
    int customIndex = -1;
    if (!isBuiltinModelId(modelPath)) {
        modelBox->addItem(QFileInfo(modelPath).fileName(), modelPath);
        customIndex = modelBox->count() - 1;
        modelBox->setItemData(customIndex, modelPath, Qt::ToolTipRole);
        modelBox->setToolTip(modelPath);
        modelBox->setCurrentIndex(customIndex);
    } else if (isQuadcopterModelId(modelPath)) {
        modelBox->setCurrentIndex(1);
    } else {
        modelBox->setCurrentIndex(0);
    }
    auto *loadModel = new QPushButton(tr("加载模型…"), modelRow);
    modelRowLayout->addWidget(modelBox, 1);
    modelRowLayout->addWidget(loadModel);

    auto *upAxis = new QComboBox(&dialog);
    upAxis->addItem(tr("Y 轴朝上（Blender / OBJ 常见）"), QStringLiteral("y"));
    upAxis->addItem(tr("Z 轴朝上（CAD / STL 常见）"), QStringLiteral("z"));
    upAxis->setCurrentIndex(qMax(0, upAxis->findData(modelUpAxis)));
    upAxis->setEnabled(!isBuiltinModelId(modelPath));

    auto *modelHint = new QLabel(tr("支持 OBJ / STL，自动缩放；面数太多会自动简化。"), &dialog);
    modelHint->setProperty("role", "hint");
    modelHint->setWordWrap(true);
    HelpText::attach(modelHint);
    modelHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    connect(modelBox, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (index < 0)
            return;
        modelPath = modelBox->itemData(index).toString();
        const bool custom = !isBuiltinModelId(modelPath);
        upAxis->setEnabled(custom);
        modelBox->setToolTip(custom ? modelPath : QString());
    });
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
        if (customIndex < 0) {
            modelBox->addItem(QFileInfo(imported).fileName(), imported);
            customIndex = modelBox->count() - 1;
        } else {
            modelBox->setItemText(customIndex, QFileInfo(imported).fileName());
            modelBox->setItemData(customIndex, imported);
        }
        modelBox->setItemData(customIndex, imported, Qt::ToolTipRole);
        modelBox->setCurrentIndex(customIndex);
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
    auto *showEffectsBox = new QCheckBox(tr("显示特效（尾喷焰 / 航行灯）"), &dialog);
    showEffectsBox->setChecked(m_view->showEffects);
    auto *doubleSided = new QCheckBox(tr("双面渲染（模型有破面 / 单面片时用）"), &dialog);
    doubleSided->setChecked(m_view->doubleSided);

    auto *resetView = new QPushButton(tr("重置视角"), &dialog);
    connect(resetView, &QPushButton::clicked, m_view, &Model3DView::resetCamera);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        // 在这里加载，读不进来就留在对话框里改，不把坏路径存进布局
        if (isBuiltinModelId(modelPath)) {
            m_view->loadBuiltin(modelPath);
        } else {
            QString error;
            QString notice;
            if (!m_view->loadImported(modelPath, upAxis->currentData().toString(), &error, &notice)) {
                QMessageBox::warning(&dialog, tr("3D 姿态"), tr("模型读不进来：%1").arg(error));
                return;
            }
            if (!notice.isEmpty())
                QMessageBox::information(&dialog, tr("3D 姿态"), notice);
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
    form->addRow(QString(), showEffectsBox);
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
    m_view->showEffects = showEffectsBox->isChecked();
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
            {"showEffects", m_view->showEffects},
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
    m_view->showEffects = settings.value("showEffects").toBool(true);
    m_view->doubleSided = settings.value("doubleSided").toBool(false);

    const QString modelPath = settings.value("model").toString();
    if (isBuiltinModelId(modelPath)) {
        m_view->loadBuiltin(modelPath);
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

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void AttitudeTile::channelRemoved(int index)
{
    m_view->rollChannel = afterRemoval(m_view->rollChannel, index, m_view->rollChannel);
    m_view->pitchChannel = afterRemoval(m_view->pitchChannel, index, m_view->pitchChannel);
    m_view->yawChannel = afterRemoval(m_view->yawChannel, index, m_view->yawChannel);
    update();
}

void AttitudeTile::channelInserted(int index)
{
    m_view->rollChannel = afterInsertion(m_view->rollChannel, index);
    m_view->pitchChannel = afterInsertion(m_view->pitchChannel, index);
    m_view->yawChannel = afterInsertion(m_view->yawChannel, index);
    update();
}
