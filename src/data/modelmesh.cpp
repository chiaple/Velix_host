#include "data/modelmesh.h"

#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QtEndian>

#include <map>
#include <set>
#include <tuple>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ModelMesh {

using Model3D::Vec3;

namespace {

constexpr int kMaxInputFaces = 500000;          // 读入上限；再大先拒绝，免得内存爆掉
constexpr qint64 kMaxBytes = 20 * 1024 * 1024;  // 20 MB

bool addFace(Mesh &mesh, std::vector<int> indices, QString *error)
{
    if (indices.size() < 3)
        return false;
    if (int(mesh.faces.size()) >= kMaxInputFaces) {
        if (error)
            *error = QStringLiteral("模型面数太多（最多 %1 个面）").arg(kMaxInputFaces);
        return false;
    }
    mesh.faces.push_back({std::move(indices)});
    return true;
}

// 顶点聚类：把空间切成 grid×grid×grid 的格子，同一格里的顶点合成一个，
// 再丢掉重复 / 退化的面。比真正的边坍缩粗糙，但对显示够用，代码也短
Mesh clusterMesh(const Mesh &mesh, int grid)
{
    Mesh result;
    if (mesh.vertices.empty() || grid < 2)
        return result;

    Vec3 minimum = mesh.vertices.front();
    Vec3 maximum = mesh.vertices.front();
    for (const Vec3 &vertex : mesh.vertices) {
        minimum.x = std::min(minimum.x, vertex.x);
        minimum.y = std::min(minimum.y, vertex.y);
        minimum.z = std::min(minimum.z, vertex.z);
        maximum.x = std::max(maximum.x, vertex.x);
        maximum.y = std::max(maximum.y, vertex.y);
        maximum.z = std::max(maximum.z, vertex.z);
    }

    const auto cellSize = [&](double extent) {
        return extent > 1e-9 ? extent / grid : 1.0;
    };
    const double cellX = cellSize(maximum.x - minimum.x);
    const double cellY = cellSize(maximum.y - minimum.y);
    const double cellZ = cellSize(maximum.z - minimum.z);

    std::map<std::tuple<int, int, int>, int> cellIndex;
    std::vector<int> remap(mesh.vertices.size(), -1);
    std::vector<Vec3> sum;
    std::vector<int> count;

    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 &vertex = mesh.vertices[i];
        const int ix = std::clamp(int((vertex.x - minimum.x) / cellX), 0, grid - 1);
        const int iy = std::clamp(int((vertex.y - minimum.y) / cellY), 0, grid - 1);
        const int iz = std::clamp(int((vertex.z - minimum.z) / cellZ), 0, grid - 1);
        const auto key = std::make_tuple(ix, iy, iz);
        const auto found = cellIndex.find(key);
        if (found == cellIndex.end()) {
            const int index = int(sum.size());
            cellIndex.emplace(key, index);
            sum.push_back(vertex);
            count.push_back(1);
            remap[i] = index;
        } else {
            const int index = found->second;
            sum[index] = sum[index] + vertex;
            ++count[index];
            remap[i] = index;
        }
    }

    result.vertices.reserve(sum.size());
    for (size_t i = 0; i < sum.size(); ++i)
        result.vertices.push_back(sum[i] * (1.0 / double(count[i])));

    std::set<std::vector<int>> seen;
    for (const Face &face : mesh.faces) {
        std::vector<int> indices;
        indices.reserve(face.indices.size());
        for (const int index : face.indices) {
            if (index < 0 || index >= int(remap.size()))
                continue;
            const int mapped = remap[index];
            if (indices.empty() || indices.back() != mapped)
                indices.push_back(mapped);
        }
        while (indices.size() > 1 && indices.front() == indices.back())
            indices.pop_back();
        if (indices.size() < 3)
            continue;

        std::vector<int> key = indices;
        std::sort(key.begin(), key.end());
        if (!seen.insert(key).second)
            continue;
        result.faces.push_back({std::move(indices)});
    }
    return result;
}

} // namespace

bool isSupportedSuffix(const QString &suffix)
{
    const QString lower = suffix.toLower();
    return lower == QLatin1String("obj") || lower == QLatin1String("stl");
}

Mesh loadObj(const QByteArray &data, QString *error)
{
    Mesh mesh;
    const QList<QByteArray> lines = data.split('\n');
    int lineNumber = 0;

    for (QByteArray line : lines) {
        ++lineNumber;
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;

        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.isEmpty())
            continue;

        if (parts[0] == "v") {
            if (parts.size() < 4) {
                if (error)
                    *error = QStringLiteral("OBJ 第 %1 行的顶点格式不对").arg(lineNumber);
                return {};
            }
            bool xOk = false;
            bool yOk = false;
            bool zOk = false;
            const double x = parts[1].toDouble(&xOk);
            const double y = parts[2].toDouble(&yOk);
            const double z = parts[3].toDouble(&zOk);
            if (!xOk || !yOk || !zOk) {
                if (error)
                    *error = QStringLiteral("OBJ 第 %1 行的顶点不是数字").arg(lineNumber);
                return {};
            }
            mesh.vertices.push_back({x, y, z});
        } else if (parts[0] == "f") {
            std::vector<int> indices;
            for (int i = 1; i < parts.size(); ++i) {
                const QByteArray token = parts[i].split('/').value(0);
                bool ok = false;
                int index = token.toInt(&ok);
                if (!ok || index == 0) {
                    if (error)
                        *error = QStringLiteral("OBJ 第 %1 行的面索引不对").arg(lineNumber);
                    return {};
                }
                if (index < 0)
                    index = int(mesh.vertices.size()) + index;
                else
                    --index;
                if (index < 0 || index >= int(mesh.vertices.size())) {
                    if (error)
                        *error = QStringLiteral("OBJ 第 %1 行的面引用了不存在的顶点").arg(lineNumber);
                    return {};
                }
                indices.push_back(index);
            }
            if (!addFace(mesh, std::move(indices), error))
                return {};
        }
    }

    if (mesh.vertices.empty() || mesh.faces.empty()) {
        if (error)
            *error = QStringLiteral("OBJ 里没有找到三角面");
        return {};
    }
    return mesh;
}

Mesh loadStl(const QByteArray &data, QString *error)
{
    // 二进制 STL：80 字节头 + uint32 面数 + 每面 50 字节。先按文件长度判断，
    // 因为有的二进制 STL 头也以 "solid" 开头，不能只看开头
    if (data.size() >= 84) {
        const quint32 count = qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(data.constData() + 80));
        if (quint64(84) + quint64(count) * 50 == quint64(data.size())) {
            if (count == 0) {
                if (error)
                    *error = QStringLiteral("STL 里没有三角面");
                return {};
            }
            if (count > quint32(kMaxInputFaces)) {
                if (error)
                    *error = QStringLiteral("模型面数太多（最多 %1 个面）").arg(kMaxInputFaces);
                return {};
            }

            Mesh mesh;
            mesh.vertices.reserve(size_t(count) * 3);
            mesh.faces.reserve(count);
            const char *cursor = data.constData() + 84;
            for (quint32 i = 0; i < count; ++i) {
                // 每个面：法线 3 个 float，然后 3 个顶点，最后 2 字节属性
                const int first = int(mesh.vertices.size());
                for (int vertex = 0; vertex < 3; ++vertex) {
                    float values[3] = {0, 0, 0};
                    std::memcpy(values, cursor + 12 + vertex * 12, sizeof(values));
                    mesh.vertices.push_back({values[0], values[1], values[2]});
                }
                mesh.faces.push_back({{first, first + 1, first + 2}});
                cursor += 50;
            }
            return mesh;
        }
    }

    // ASCII STL：每三行 "vertex x y z" 组成一个三角面
    Mesh mesh;
    QList<Vec3> pending;
    const QList<QByteArray> lines = data.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed();
        if (!line.startsWith("vertex "))
            continue;
        const QList<QByteArray> parts = line.simplified().split(' ');
        if (parts.size() < 4) {
            if (error)
                *error = QStringLiteral("ASCII STL 的 vertex 行格式不对");
            return {};
        }
        bool xOk = false;
        bool yOk = false;
        bool zOk = false;
        const double x = parts[1].toDouble(&xOk);
        const double y = parts[2].toDouble(&yOk);
        const double z = parts[3].toDouble(&zOk);
        if (!xOk || !yOk || !zOk) {
            if (error)
                *error = QStringLiteral("ASCII STL 的顶点不是数字");
            return {};
        }
        pending.push_back({x, y, z});
        if (pending.size() == 3) {
            const int first = int(mesh.vertices.size());
            for (const Vec3 &point : pending)
                mesh.vertices.push_back(point);
            if (!addFace(mesh, {first, first + 1, first + 2}, error))
                return {};
            pending.clear();
        }
    }

    if (mesh.faces.empty()) {
        if (error)
            *error = QStringLiteral("STL 里没有找到三角面");
        return {};
    }
    return mesh;
}

Mesh loadFile(const QString &path, QString *error)
{
    const QFileInfo info(path);
    if (!info.isFile()) {
        if (error)
            *error = QStringLiteral("文件不存在：%1").arg(path);
        return {};
    }
    if (!isSupportedSuffix(info.suffix())) {
        if (error)
            *error = QStringLiteral("只支持 OBJ 和 STL 模型");
        return {};
    }
    if (info.size() > kMaxBytes) {
        if (error)
            *error = QStringLiteral("模型文件太大（最多 20 MB）");
        return {};
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("读不了 %1：%2").arg(path, file.errorString());
        return {};
    }
    const QByteArray data = file.readAll();
    if (info.suffix().compare(QLatin1String("obj"), Qt::CaseInsensitive) == 0)
        return loadObj(data, error);
    return loadStl(data, error);
}

void makeYUp(Mesh &mesh, bool zUp)
{
    if (!zUp)
        return;
    for (Model3D::Vec3 &vertex : mesh.vertices)
        vertex = Model3D::rotateX(vertex, -90.0);
}

void normalize(Mesh &mesh, double targetSize, QString *error)
{
    if (mesh.vertices.empty()) {
        if (error)
            *error = QStringLiteral("模型里没有顶点");
        return;
    }
    if (targetSize <= 0) {
        if (error)
            *error = QStringLiteral("模型缩放目标无效");
        return;
    }

    Vec3 minimum{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max()};
    Vec3 maximum{std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
                 std::numeric_limits<double>::lowest()};
    for (const Vec3 &vertex : mesh.vertices) {
        minimum.x = std::min(minimum.x, vertex.x);
        minimum.y = std::min(minimum.y, vertex.y);
        minimum.z = std::min(minimum.z, vertex.z);
        maximum.x = std::max(maximum.x, vertex.x);
        maximum.y = std::max(maximum.y, vertex.y);
        maximum.z = std::max(maximum.z, vertex.z);
    }

    const Vec3 center = (minimum + maximum) * 0.5;
    const Vec3 size = maximum - minimum;
    const double extent = std::max({size.x, size.y, size.z});
    if (extent <= 1e-9) {
        if (error)
            *error = QStringLiteral("模型尺寸为 0");
        return;
    }

    const double scale = targetSize / extent;
    for (Vec3 &vertex : mesh.vertices)
        vertex = (vertex - center) * scale;
}

void simplify(Mesh &mesh, int maxFaces, QString *note)
{
    if (note)
        note->clear();
    if (maxFaces <= 0 || mesh.faces.empty())
        return;
    const int originalFaces = int(mesh.faces.size());
    if (originalFaces <= maxFaces)
        return;

    Mesh best;
    for (int grid = 96; grid >= 8; grid = int(grid * 0.75)) {
        Mesh candidate = clusterMesh(mesh, grid);
        if (candidate.faces.empty())
            continue;
        if (int(candidate.faces.size()) <= maxFaces) {
            best = std::move(candidate);
            break;
        }
    }

    if (best.faces.empty()) {
        if (note)
            *note = QStringLiteral("模型面数太多（%1 个面），自动简化失败").arg(originalFaces);
        return;
    }

    mesh = std::move(best);
    if (note) {
        *note = QStringLiteral("模型原来 %1 个面，显示时自动简化为 %2 个面")
                    .arg(originalFaces)
                    .arg(mesh.faces.size());
    }
}

} // namespace ModelMesh
