#pragma once

#include <QColor>
#include <QImage>
#include <QMatrix4x4>
#include <QSize>
#include <QString>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "analysis/model3dmath.h"

// 3D 姿态控件的跨平台显卡离屏渲染器（基于 Qt QRhi：macOS 走 Metal，Windows 走 D3D11/D3D12，
// Linux 回退 OpenGL）。主窗口无需全局开启 QT_WIDGETS_RHI，不影响标题栏、毛玻璃与示波器 CPU 绘制，
// 同时具备硬件深度缓冲与 MSAA 抗锯齿；显卡不可用时回退软件光栅。
class Model3DGpuRenderer
{
public:
    static constexpr int kMaxEdgeFaces = 25000;  // 超过此面数不画线框边，避免高模发灰糊成一片
    static constexpr int kMaxGpuFaces = 200000;  // 显卡模式下导入模型的自动简化上限

    struct Vertex
    {
        float px = 0.0f;
        float py = 0.0f;
        float pz = 0.0f;
        float nx = 0.0f;
        float ny = 0.0f;
        float nz = 1.0f;
        float part = 0.0f;  // float：兼容 GLSL 100 es / 120 顶点属性限制
    };
    static_assert(sizeof(Vertex) == 28, "Vertex must be tightly packed (7 floats)");

    struct MeshData
    {
        std::vector<Vertex> triangles;
        std::vector<Vertex> edges;
        quint64 revision = 0;
    };

    struct RenderParams
    {
        QSize pixelSize;
        Model3D::Camera camera;
        double focalPixels = 0.0;
        double roll = 0.0;
        double pitch = 0.0;
        double yaw = 0.0;
        bool doubleSided = false;
        std::array<QColor, 5> partColors;
        QColor edgeColor;
    };

    Model3DGpuRenderer();
    ~Model3DGpuRenderer();

    Model3DGpuRenderer(const Model3DGpuRenderer &) = delete;
    Model3DGpuRenderer &operator=(const Model3DGpuRenderer &) = delete;

    // 懒初始化；返回当前环境是否可用显卡渲染（只尝试一次，失败则静默/记日志并回退 CPU）
    bool ensureAvailable();
    QString backendName() const { return m_backendName; }
    int sampleCount() const { return m_sampleCount; }

    void setMesh(const MeshData &mesh);
    bool render(const RenderParams &params, QImage *outImage);

    // 与 Model3D::rotateAttitude / cameraFor / project 等价的矩阵构建（供渲染与单元测试共用）
    static QMatrix4x4 buildModelMatrix(double rollDegrees, double pitchDegrees, double yawDegrees);
    static QMatrix4x4 buildViewMatrix(const Model3D::Camera &camera);
    static QMatrix4x4 buildProjectionMatrix(double focalPixels, const QSize &pixelSize,
                                            float nearZ = 0.05f, float farZ = 100.0f);

private:
    bool ensureTargetSize(const QSize &pixelSize);
    void releaseResources();

    struct Resources;
    std::unique_ptr<Resources> m_res;
    bool m_initAttempted = false;
    bool m_available = false;
    QString m_backendName;
    int m_sampleCount = 1;

    MeshData m_pendingMesh;
    quint64 m_uploadedRevision = 0;
    bool m_meshDirty = false;
    quint32 m_triVertexCount = 0;
    quint32 m_edgeVertexCount = 0;
};
