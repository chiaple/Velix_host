#pragma once

#include <QByteArray>
#include <QString>

#include <vector>

#include "analysis/model3dmath.h"

// 从 OBJ / STL 文件读三角网格，只保留顶点和面；材质、贴图、法线不导入（3D 姿态控件用不上）。
// 放在 data/ 里，单元测试不用开窗口。面数有上限，太大的模型直接拒绝，免得软件渲染卡死。
namespace ModelMesh {

struct Face
{
    std::vector<int> indices;
};

struct Mesh
{
    std::vector<Model3D::Vec3> vertices;
    std::vector<Face> faces;
};

bool isSupportedSuffix(const QString &suffix);

// 解析失败返回空网格，error 写原因
Mesh loadObj(const QByteArray &data, QString *error);
Mesh loadStl(const QByteArray &data, QString *error);
Mesh loadFile(const QString &path, QString *error);

// Z 轴朝上的模型（很多 CAD 导出的 STL）转成 Y 轴朝上
void makeYUp(Mesh &mesh, bool zUp);

// 平移到原点、等比缩放到 targetSize（最长边），让不同大小的模型都能放进相机
void normalize(Mesh &mesh, double targetSize, QString *error);

// 面数超过 maxFaces 时用顶点聚类自动简化；note 写原面数和简化后的面数
void simplify(Mesh &mesh, int maxFaces, QString *note);

} // namespace ModelMesh
