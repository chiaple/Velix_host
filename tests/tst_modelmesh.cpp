// OBJ / STL 模型解析：顶点、面、负索引、二进制 STL、缩放和 Y 轴朝上
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <cstring>

#include "data/modelmesh.h"

class TestModelMesh : public QObject
{
    Q_OBJECT

private slots:
    void obj();
    void asciiStl();
    void binaryStl();
    void normalizeAndUpAxis();
    void simplifyHighPoly();
    void invalidInputs();
    void loadFileFromDisk();
};

void TestModelMesh::obj()
{
    QString error;
    const QByteArray data = R"(# 一个四边形
v 0 0 0
v 1 0 0
v 1 1 0
v 0 1 0
f 1 2 3 4
)";
    const ModelMesh::Mesh mesh = ModelMesh::loadObj(data, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(mesh.vertices.size(), size_t(4));
    QCOMPARE(mesh.faces.size(), size_t(1));
    QCOMPARE(mesh.faces[0].indices.size(), size_t(4));
    QCOMPARE(mesh.faces[0].indices[0], 0);
    QCOMPARE(mesh.faces[0].indices[3], 3);

    // 负索引：-3 -2 -1 表示最后三个顶点
    error.clear();
    const ModelMesh::Mesh negative = ModelMesh::loadObj("v 0 0 0\nv 1 0 0\nv 0 1 0\nf -3 -2 -1\n", &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(negative.faces.size(), size_t(1));
    QCOMPARE(negative.faces[0].indices[0], 0);
    QCOMPARE(negative.faces[0].indices[2], 2);
}

void TestModelMesh::asciiStl()
{
    const QByteArray data = R"(solid tri
  facet normal 0 0 1
    outer loop
      vertex 0 0 0
      vertex 1 0 0
      vertex 0 1 0
    endloop
  endfacet
endsolid tri
)";
    QString error;
    const ModelMesh::Mesh mesh = ModelMesh::loadStl(data, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(mesh.vertices.size(), size_t(3));
    QCOMPARE(mesh.faces.size(), size_t(1));
    QCOMPARE(mesh.faces[0].indices.size(), size_t(3));
}

void TestModelMesh::binaryStl()
{
    QByteArray data(84 + 50, '\0');
    const quint32 count = 1;
    std::memcpy(data.data() + 80, &count, sizeof(count));

    // 一个三角形：(0,0,0)、(2,0,0)、(0,3,0)
    const float vertices[9] = {0, 0, 0, 2, 0, 0, 0, 3, 0};
    std::memcpy(data.data() + 84 + 12, vertices, sizeof(vertices));

    QString error;
    const ModelMesh::Mesh mesh = ModelMesh::loadStl(data, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(mesh.vertices.size(), size_t(3));
    QCOMPARE(mesh.faces.size(), size_t(1));
    QCOMPARE(mesh.vertices[1].x, 2.0);
    QCOMPARE(mesh.vertices[2].y, 3.0);
}

void TestModelMesh::normalizeAndUpAxis()
{
    QString error;
    ModelMesh::Mesh mesh = ModelMesh::loadObj("v 0 0 0\nv 2 0 0\nv 0 1 0\nf 1 2 3\n", &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    ModelMesh::normalize(mesh, 4.0, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // 最长边从 2 缩放到 4，中心回到原点
    QVERIFY(qAbs(mesh.vertices[1].x - 2.0) < 1e-9);
    QVERIFY(qAbs(mesh.vertices[1].y + 1.0) < 1e-9);  // 中心在 (1, 0.5, 0)，y 从 0 变成 -1
    QVERIFY(qAbs(mesh.vertices[0].x + 2.0) < 1e-9);
    QVERIFY(qAbs(mesh.vertices[0].y + 1.0) < 1e-9);

    ModelMesh::Mesh up = ModelMesh::loadObj("v 0 1 2\nv 1 0 0\nv 0 0 0\nf 1 2 3\n", &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    ModelMesh::makeYUp(up, true);
    QVERIFY(qAbs(up.vertices[0].y - 2.0) < 1e-9);
    QVERIFY(qAbs(up.vertices[0].z + 1.0) < 1e-9);
}

void TestModelMesh::simplifyHighPoly()
{
    ModelMesh::Mesh mesh;
    const int side = 40;
    for (int y = 0; y <= side; ++y)
        for (int x = 0; x <= side; ++x)
            mesh.vertices.push_back({double(x), double(y), 0.0});
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const int a = y * (side + 1) + x;
            mesh.faces.push_back({{a, a + 1, a + side + 2, a + side + 1}});
        }
    }
    QCOMPARE(mesh.faces.size(), size_t(1600));

    QString note;
    ModelMesh::simplify(mesh, 200, &note);
    QVERIFY(!mesh.faces.empty());
    QVERIFY(mesh.faces.size() <= size_t(200));
    QVERIFY(!note.isEmpty());
    QVERIFY(note.contains(QStringLiteral("简化")));

    // 已经低于上限的不动
    ModelMesh::Mesh small = ModelMesh::loadObj("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", &note);
    QCOMPARE(small.faces.size(), size_t(1));
    note.clear();
    ModelMesh::simplify(small, 200, &note);
    QCOMPARE(small.faces.size(), size_t(1));
    QVERIFY(note.isEmpty());
}

void TestModelMesh::invalidInputs()
{
    QString error;
    QVERIFY(ModelMesh::loadObj("v 0 0 0\n", &error).faces.empty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(ModelMesh::loadObj("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 9\n", &error).faces.empty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(ModelMesh::loadStl("not a model", &error).faces.empty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(ModelMesh::loadFile(QStringLiteral("/definitely/not/here.obj"), &error).faces.empty());
    QVERIFY(!error.isEmpty());
}

void TestModelMesh::loadFileFromDisk()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tri.obj"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    file.close();

    QString error;
    const ModelMesh::Mesh mesh = ModelMesh::loadFile(path, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(mesh.faces.size(), size_t(1));
}

QTEST_GUILESS_MAIN(TestModelMesh)
#include "tst_modelmesh.moc"
