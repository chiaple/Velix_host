#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QVector4D>
#include <rhi/qshader.h>

#include <cmath>
#include <vector>

#include "analysis/model3dmath.h"
#include "data/channelstore.h"
#include "ui/attitudetile.h"
#include "ui/model3dgpurenderer.h"

class TestModel3D : public QObject
{
    Q_OBJECT

private slots:
    void matricesMatchModel3DProject();
    void shadersLoadWithAllBackends();
    void gpuRendererFallbackSafeInOffscreen();
    void attitudeTileRendersAndCaches();
};

void TestModel3D::matricesMatchModel3DProject()
{
    struct Pose
    {
        double roll;
        double pitch;
        double yaw;
    };
    const std::vector<Pose> poses = {
        {0.0, 0.0, 0.0},
        {25.0, -15.0, 40.0},
        {-110.0, 45.0, 270.0},
    };
    struct CamSpec
    {
        double yaw;
        double pitch;
        double distance;
    };
    const std::vector<CamSpec> cameras = {
        {35.0, 20.0, 6.5},
        {-45.0, -10.0, 4.2},
        {120.0, 75.0, 8.0},
    };
    const std::vector<Model3D::Vec3> points = {
        {0.0, 0.0, 0.0},
        {1.5, 0.2, -0.5},
        {-0.8, -0.3, 1.2},
        {0.1, 0.7, -1.0},
    };

    const QSize pixelSize(480, 320);
    const double focalPixels = qMin(pixelSize.width(), pixelSize.height()) * 1.3;

    for (const CamSpec &camSpec : cameras) {
        const Model3D::Camera camera = Model3D::cameraFor(camSpec.yaw, camSpec.pitch, camSpec.distance,
                                                          Model3D::Vec3{0.0, 0.05, 0.0});
        const QMatrix4x4 view = Model3DGpuRenderer::buildViewMatrix(camera);
        const QMatrix4x4 proj = Model3DGpuRenderer::buildProjectionMatrix(focalPixels, pixelSize);

        for (const Pose &pose : poses) {
            const QMatrix4x4 model = Model3DGpuRenderer::buildModelMatrix(pose.roll, pose.pitch, pose.yaw);
            const QMatrix4x4 mvp = proj * view * model;

            for (const Model3D::Vec3 &pt : points) {
                const QVector4D clip = mvp * QVector4D(float(pt.x), float(pt.y), float(pt.z), 1.0f);
                QVERIFY(clip.w() > 0.05f);
                const double ndcX = double(clip.x()) / double(clip.w());
                const double ndcY = double(clip.y()) / double(clip.w());
                const double ndcZ = double(clip.z()) / double(clip.w());
                QVERIFY(ndcZ >= -1.0 && ndcZ <= 1.0);

                const double gpuScreenX = (ndcX + 1.0) * 0.5 * pixelSize.width();
                const double gpuScreenY = (1.0 - ndcY) * 0.5 * pixelSize.height();

                const Model3D::Vec3 world = Model3D::rotateAttitude(pt, pose.roll, pose.pitch, pose.yaw);
                double cpuScreenX = 0.0;
                double cpuScreenY = 0.0;
                double viewZ = 0.0;
                QVERIFY(Model3D::project(camera, world, focalPixels,
                                         pixelSize.width() / 2.0, pixelSize.height() / 2.0,
                                         &cpuScreenX, &cpuScreenY, &viewZ));

                QVERIFY2(std::abs(gpuScreenX - cpuScreenX) < 1e-3,
                         qPrintable(QStringLiteral("X mismatch: %1 vs %2").arg(gpuScreenX).arg(cpuScreenX)));
                QVERIFY2(std::abs(gpuScreenY - cpuScreenY) < 1e-3,
                         qPrintable(QStringLiteral("Y mismatch: %1 vs %2").arg(gpuScreenY).arg(cpuScreenY)));
            }
        }
    }
}

void TestModel3D::shadersLoadWithAllBackends()
{
    for (const QString &name : {QStringLiteral(":/shaders/model3d.vert.qsb"),
                                QStringLiteral(":/shaders/model3d.frag.qsb")}) {
        QFile file(name);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(name));
        const QShader shader = QShader::fromSerialized(file.readAll());
        QVERIFY2(shader.isValid(), qPrintable(name));

        const QList<QShaderKey> keys = shader.availableShaders();
        QSet<QShader::Source> sources;
        for (const QShaderKey &key : keys)
            sources.insert(key.source());

        QVERIFY2(sources.contains(QShader::SpirvShader), qPrintable(name));
        QVERIFY2(sources.contains(QShader::HlslShader), qPrintable(name));
        QVERIFY2(sources.contains(QShader::MslShader), qPrintable(name));
        QVERIFY2(sources.contains(QShader::GlslShader), qPrintable(name));
    }
}

void TestModel3D::gpuRendererFallbackSafeInOffscreen()
{
    const bool hadEnv = qEnvironmentVariableIsSet("VELIX_MODEL3D_GPU");
    const QByteArray oldEnv = qgetenv("VELIX_MODEL3D_GPU");
    auto restoreEnv = qScopeGuard([&] {
        if (hadEnv)
            qputenv("VELIX_MODEL3D_GPU", oldEnv);
        else
            qunsetenv("VELIX_MODEL3D_GPU");
    });

    qputenv("VELIX_MODEL3D_GPU", "0");

    Model3DGpuRenderer renderer;
    QVERIFY(!renderer.ensureAvailable());

    Model3DGpuRenderer::MeshData mesh;
    mesh.revision = 1;
    mesh.triangles = {
        {0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
        {-1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
        {1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
    };
    mesh.edges = {
        {0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {-1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
    };
    renderer.setMesh(mesh);

    Model3DGpuRenderer::RenderParams params;
    params.pixelSize = QSize(240, 180);
    params.camera = Model3D::cameraFor(35.0, 20.0, 6.5);
    params.focalPixels = 200.0;
    params.partColors = {Qt::white, Qt::lightGray, Qt::red, Qt::cyan, Qt::yellow};
    params.edgeColor = QColor(30, 30, 30, 185);

    QImage out;
    QVERIFY(!renderer.render(params, &out));
    QVERIFY(out.isNull());
}

void TestModel3D::attitudeTileRendersAndCaches()
{
    ChannelStore store;
    store.ensureActualChannels(3);
    store.appendFrames({{12.0f, -8.0f, 45.0f}});

    AttitudeTile tile(QStringLiteral("3D 姿态"), &store);
    tile.loadJson({{"settings", QJsonObject{{"showEffects", false}, {"showGrid", true}, {"showValues", true}}}});
    tile.resize(320, 240);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QCoreApplication::processEvents();

    const QImage img1 = tile.grab().toImage();
    const QImage img2 = tile.grab().toImage();
    QVERIFY(!img1.isNull());
    QVERIFY(img1.width() > 0 && img1.height() > 0);
    QCOMPARE(img1, img2);

    // 确认视图中心区域确实绘制出了带明暗变化的模型像素（而非空白背景）
    QSet<QRgb> centerColors;
    const int x0 = img1.width() / 4;
    const int x1 = (img1.width() * 3) / 4;
    const int y0 = img1.height() / 4;
    const int y1 = (img1.height() * 3) / 4;
    for (int y = y0; y < y1; y += 2) {
        for (int x = x0; x < x1; x += 2)
            centerColors.insert(img1.pixel(x, y));
    }
    QVERIFY2(centerColors.size() > 8,
             qPrintable(QStringLiteral("Expected shaded model colors, got %1").arg(centerColors.size())));

    // 改变视角后画面应同步更新
    tile.loadJson({{"settings", QJsonObject{{"showEffects", false}, {"cameraYaw", -40.0}, {"cameraPitch", 35.0}}}});
    QCoreApplication::processEvents();
    const QImage imgRotated = tile.grab().toImage();
    QVERIFY(!imgRotated.isNull());
    QVERIFY(imgRotated != img1);

    // 加载临时 OBJ 模型并验证渲染与持久化路径
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString objPath = tempDir.filePath(QStringLiteral("cube.obj"));
    {
        QFile objFile(objPath);
        QVERIFY(objFile.open(QIODevice::WriteOnly | QIODevice::Text));
        objFile.write(
            "v -1 -1 -1\n"
            "v  1 -1 -1\n"
            "v  1  1 -1\n"
            "v -1  1 -1\n"
            "v -1 -1  1\n"
            "v  1 -1  1\n"
            "v  1  1  1\n"
            "v -1  1  1\n"
            "f 1 2 3 4\n"
            "f 5 6 7 8\n"
            "f 1 2 6 5\n"
            "f 2 3 7 6\n"
            "f 3 4 8 7\n"
            "f 4 1 5 8\n");
    }

    tile.loadJson({{"settings", QJsonObject{
        {"showEffects", false},
        {"model", objPath},
        {"modelUpAxis", QStringLiteral("z")}
    }}});
    QCoreApplication::processEvents();
    const QImage imgCube = tile.grab().toImage();
    QVERIFY(!imgCube.isNull());
    QVERIFY(imgCube != imgRotated);
    QCOMPARE(tile.toJson().value(QStringLiteral("settings")).toObject().value(QStringLiteral("model")).toString(), objPath);

    // 恢复内置飞机模型
    tile.loadJson({{"settings", QJsonObject{{"showEffects", false}, {"model", QString()}}}});
    QCoreApplication::processEvents();
    const QImage imgBuiltin = tile.grab().toImage();
    QVERIFY(!imgBuiltin.isNull());
    QVERIFY(imgBuiltin != imgCube);
    QVERIFY(tile.toJson().value(QStringLiteral("settings")).toObject().value(QStringLiteral("model")).toString().isEmpty());

    // 切换到内置无人机（高模）并验证着色、缓存与持久化的模型 ID
    tile.loadJson({{"settings", QJsonObject{
        {"showEffects", false},
        {"model", QStringLiteral("builtin:quadcopter")}
    }}});
    QCoreApplication::processEvents();
    const QImage imgQuad1 = tile.grab().toImage();
    const QImage imgQuad2 = tile.grab().toImage();
    QVERIFY(!imgQuad1.isNull());
    QCOMPARE(imgQuad1, imgQuad2);
    QVERIFY(imgQuad1 != imgBuiltin);
    QCOMPARE(tile.toJson().value(QStringLiteral("settings")).toObject().value(QStringLiteral("model")).toString(),
             QStringLiteral("builtin:quadcopter"));

    QSet<QRgb> quadColors;
    for (int y = y0; y < y1; y += 2) {
        for (int x = x0; x < x1; x += 2)
            quadColors.insert(imgQuad1.pixel(x, y));
    }
    QVERIFY2(quadColors.size() > 8,
             qPrintable(QStringLiteral("Expected shaded quadcopter colors, got %1").arg(quadColors.size())));

    // 切回内置飞机并确认恢复
    tile.loadJson({{"settings", QJsonObject{{"showEffects", false}, {"model", QString()}}}});
    QCoreApplication::processEvents();
    const QImage imgRestored = tile.grab().toImage();
    QVERIFY(!imgRestored.isNull());
    QVERIFY(imgRestored != imgQuad1);
    QVERIFY(tile.toJson().value(QStringLiteral("settings")).toObject().value(QStringLiteral("model")).toString().isEmpty());
}

QTEST_MAIN(TestModel3D)
#include "tst_model3d.moc"
