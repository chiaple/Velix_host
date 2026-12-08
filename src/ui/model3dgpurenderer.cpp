#include "ui/model3dgpurenderer.h"

#include <QByteArray>
#include <QDebug>
#include <QFile>
#include <QGuiApplication>
#include <rhi/qshader.h>
#include <rhi/qrhi.h>

#if QT_CONFIG(opengl)
#include <QOffscreenSurface>
#include <QSurfaceFormat>
#endif

#include <algorithm>
#include <cstring>

namespace {

constexpr int kUniformBytes = 336;
constexpr float kAmbient = 0.38f;

struct alignas(16) UniformBlock
{
    float corrProj[16];
    float view[16];
    float model[16];
    float cameraPos[4];
    float lightDir[4];
    float params[4];  // x=doubleSided, y=isEdge, z=viewZScale, w=ambient
    float colors[5][4];
    float edgeColor[4];
};
static_assert(sizeof(UniformBlock) == kUniformBytes, "UniformBlock must match GLSL std140 layout (336 bytes)");

QShader loadShader(const QString &name)
{
    QFile file(QStringLiteral(":/shaders/") + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QShader::fromSerialized(file.readAll());
}

void writeColor(float dst[4], const QColor &c)
{
    dst[0] = float(c.redF());
    dst[1] = float(c.greenF());
    dst[2] = float(c.blueF());
    dst[3] = float(c.alphaF());
}

QString backendDisplayName(QRhi::Implementation impl)
{
    switch (impl) {
    case QRhi::Metal: return QStringLiteral("Metal");
    case QRhi::D3D11: return QStringLiteral("Direct3D 11");
    case QRhi::D3D12: return QStringLiteral("Direct3D 12");
    case QRhi::Vulkan: return QStringLiteral("Vulkan");
    case QRhi::OpenGLES2: return QStringLiteral("OpenGL");
    case QRhi::Null: return QStringLiteral("Null");
    }
    return QStringLiteral("Unknown");
}

} // namespace

struct Model3DGpuRenderer::Resources
{
    // 顺序很关键：所有 QRhiResource 必须先于 rhi 析构；fallbackSurface 必须在 rhi 之后析构
#if QT_CONFIG(opengl)
    std::unique_ptr<QOffscreenSurface> fallbackSurface;
#endif
    std::unique_ptr<QRhi> rhi;

    QShader vertShader;
    QShader fragShader;

    std::unique_ptr<QRhiTexture> resolveTex;
    std::unique_ptr<QRhiRenderBuffer> colorMsaa;
    std::unique_ptr<QRhiRenderBuffer> depthBuffer;
    std::unique_ptr<QRhiTextureRenderTarget> renderTarget;
    std::unique_ptr<QRhiRenderPassDescriptor> passDesc;

    std::unique_ptr<QRhiBuffer> triVertexBuf;
    std::unique_ptr<QRhiBuffer> edgeVertexBuf;
    std::unique_ptr<QRhiBuffer> triUniformBuf;
    std::unique_ptr<QRhiBuffer> edgeUniformBuf;
    std::unique_ptr<QRhiShaderResourceBindings> triSrb;
    std::unique_ptr<QRhiShaderResourceBindings> edgeSrb;

    std::unique_ptr<QRhiGraphicsPipeline> triCulledPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> triDoubleSidedPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> edgePipeline;

    QRhiTexture::Format colorFormat = QRhiTexture::RGBA8;
    QSize targetSize;
};

Model3DGpuRenderer::Model3DGpuRenderer() = default;

Model3DGpuRenderer::~Model3DGpuRenderer()
{
    releaseResources();
}

void Model3DGpuRenderer::releaseResources()
{
    if (!m_res)
        return;
    m_res->edgePipeline.reset();
    m_res->triDoubleSidedPipeline.reset();
    m_res->triCulledPipeline.reset();
    m_res->edgeSrb.reset();
    m_res->triSrb.reset();
    m_res->edgeUniformBuf.reset();
    m_res->triUniformBuf.reset();
    m_res->edgeVertexBuf.reset();
    m_res->triVertexBuf.reset();
    m_res->passDesc.reset();
    m_res->renderTarget.reset();
    m_res->depthBuffer.reset();
    m_res->colorMsaa.reset();
    m_res->resolveTex.reset();
    m_res->rhi.reset();
#if QT_CONFIG(opengl)
    m_res->fallbackSurface.reset();
#endif
    m_res.reset();
    m_uploadedRevision = 0;
    m_meshDirty = !m_pendingMesh.triangles.empty() || !m_pendingMesh.edges.empty();
}

QMatrix4x4 Model3DGpuRenderer::buildModelMatrix(double rollDegrees, double pitchDegrees, double yawDegrees)
{
    QMatrix4x4 m;
    // 与 Model3D::rotateAttitude 一致：先绕 Y(航向)，再绕 X(-俯仰)，最后绕 Z(-横滚)
    m.rotate(float(-rollDegrees), 0.0f, 0.0f, 1.0f);
    m.rotate(float(-pitchDegrees), 1.0f, 0.0f, 0.0f);
    m.rotate(float(yawDegrees), 0.0f, 1.0f, 0.0f);
    return m;
}

QMatrix4x4 Model3DGpuRenderer::buildViewMatrix(const Model3D::Camera &camera)
{
    const Model3D::Vec3 &r = camera.right;
    const Model3D::Vec3 &u = camera.up;
    const Model3D::Vec3 &f = camera.forward;
    const Model3D::Vec3 &p = camera.position;

    return QMatrix4x4(
        float(r.x), float(r.y), float(r.z), float(-Model3D::dot(r, p)),
        float(u.x), float(u.y), float(u.z), float(-Model3D::dot(u, p)),
        float(-f.x), float(-f.y), float(-f.z), float(Model3D::dot(f, p)),
        0.0f, 0.0f, 0.0f, 1.0f);
}

QMatrix4x4 Model3DGpuRenderer::buildProjectionMatrix(double focalPixels, const QSize &pixelSize,
                                                     float nearZ, float farZ)
{
    const float w = float(qMax(1, pixelSize.width()));
    const float h = float(qMax(1, pixelSize.height()));
    const float sx = float(2.0 * focalPixels / w);
    const float sy = float(2.0 * focalPixels / h);
    const float denom = qMax(1e-4f, farZ - nearZ);
    const float a = -(farZ + nearZ) / denom;
    const float b = -(2.0f * farZ * nearZ) / denom;
    return QMatrix4x4(
        sx, 0.0f, 0.0f, 0.0f,
        0.0f, sy, 0.0f, 0.0f,
        0.0f, 0.0f, a, b,
        0.0f, 0.0f, -1.0f, 0.0f);
}

bool Model3DGpuRenderer::ensureAvailable()
{
    if (m_initAttempted)
        return m_available;
    m_initAttempted = true;
    m_available = false;

#ifdef Q_OS_WASM
    return false;
#else
    const QByteArray forced = qgetenv("VELIX_MODEL3D_GPU");
    if (forced == "0")
        return false;
    const QString platform = QGuiApplication::platformName();
    if ((platform == QLatin1String("offscreen") || platform == QLatin1String("minimal")) && forced != "1")
        return false;

    auto res = std::make_unique<Resources>();
    res->vertShader = loadShader(QStringLiteral("model3d.vert.qsb"));
    res->fragShader = loadShader(QStringLiteral("model3d.frag.qsb"));
    if (!res->vertShader.isValid() || !res->fragShader.isValid()) {
        qWarning().noquote() << QStringLiteral("3D 姿态：着色器加载失败，改用 CPU 软件渲染");
        return false;
    }

#if QT_CONFIG(metal)
    if (!res->rhi) {
        QRhiMetalInitParams params;
        res->rhi.reset(QRhi::create(QRhi::Metal, &params));
    }
#endif
#ifdef Q_OS_WIN
    if (!res->rhi) {
        QRhiD3D11InitParams params;
        res->rhi.reset(QRhi::create(QRhi::D3D11, &params));
    }
    if (!res->rhi) {
        QRhiD3D12InitParams params;
        res->rhi.reset(QRhi::create(QRhi::D3D12, &params));
    }
#endif
#if QT_CONFIG(opengl)
    if (!res->rhi) {
        QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
        fmt.setDepthBufferSize(24);
        res->fallbackSurface.reset(QRhiGles2InitParams::newFallbackSurface(fmt));
        if (res->fallbackSurface) {
            QRhiGles2InitParams params;
            params.format = fmt;
            params.fallbackSurface = res->fallbackSurface.get();
            res->rhi.reset(QRhi::create(QRhi::OpenGLES2, &params));
            if (!res->rhi)
                res->fallbackSurface.reset();
        }
    }
#endif

    if (!res->rhi) {
        qWarning().noquote() << QStringLiteral("3D 姿态：显卡接口初始化失败，改用 CPU 软件渲染");
        return false;
    }

    QRhi *gpu = res->rhi.get();
    res->colorFormat = gpu->isTextureFormatSupported(QRhiTexture::RGBA8)
                           ? QRhiTexture::RGBA8
                           : QRhiTexture::BGRA8;

    int sampleCount = 1;
    if (gpu->isFeatureSupported(QRhi::MultisampleRenderBuffer)) {
        const QList<int> counts = gpu->supportedSampleCounts();
        if (counts.contains(4))
            sampleCount = 4;
        else if (counts.contains(2))
            sampleCount = 2;
    }
    m_sampleCount = sampleCount;

    m_res = std::move(res);
    if (!ensureTargetSize(QSize(64, 64))) {
        qWarning().noquote() << QStringLiteral("3D 姿态：离屏渲染目标创建失败，改用 CPU 软件渲染");
        releaseResources();
        return false;
    }

    QRhi *rhi = m_res->rhi.get();
    m_res->triUniformBuf.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformBytes));
    m_res->edgeUniformBuf.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformBytes));
    if (!m_res->triUniformBuf->create() || !m_res->edgeUniformBuf->create()) {
        releaseResources();
        return false;
    }

    const auto stageFlags = QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage;
    m_res->triSrb.reset(rhi->newShaderResourceBindings());
    m_res->triSrb->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, stageFlags, m_res->triUniformBuf.get())});
    m_res->edgeSrb.reset(rhi->newShaderResourceBindings());
    m_res->edgeSrb->setBindings({QRhiShaderResourceBinding::uniformBuffer(0, stageFlags, m_res->edgeUniformBuf.get())});
    if (!m_res->triSrb->create() || !m_res->edgeSrb->create()) {
        releaseResources();
        return false;
    }

    QRhiVertexInputLayout inputLayout;
    inputLayout.setBindings({{quint32(sizeof(Vertex))}});
    inputLayout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float3, quint32(offsetof(Vertex, px))},
        {0, 1, QRhiVertexInputAttribute::Float3, quint32(offsetof(Vertex, nx))},
        {0, 2, QRhiVertexInputAttribute::Float, quint32(offsetof(Vertex, part))},
    });

    // clipSpaceCorrMatrix() 已统一各后端的 NDC Y 轴方向，屏幕空间逆时针均对应 CCW
    const QRhiGraphicsPipeline::FrontFace frontFace = QRhiGraphicsPipeline::CCW;

    auto initBasePipeline = [&](QRhiGraphicsPipeline *p, QRhiGraphicsPipeline::Topology topo,
                                QRhiGraphicsPipeline::CullMode cull, QRhiShaderResourceBindings *srb,
                                bool depthWrite, bool blendEnable) {
        p->setTopology(topo);
        p->setCullMode(cull);
        p->setFrontFace(frontFace);
        p->setDepthTest(true);
        p->setDepthWrite(depthWrite);
        p->setDepthOp(QRhiGraphicsPipeline::Less);
        p->setSampleCount(m_sampleCount);
        p->setVertexInputLayout(inputLayout);
        p->setShaderStages({
            {QRhiShaderStage::Vertex, m_res->vertShader},
            {QRhiShaderStage::Fragment, m_res->fragShader},
        });
        p->setShaderResourceBindings(srb);
        p->setRenderPassDescriptor(m_res->passDesc.get());
        if (blendEnable) {
            QRhiGraphicsPipeline::TargetBlend blend;
            blend.enable = true;
            blend.srcColor = QRhiGraphicsPipeline::One;
            blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            blend.srcAlpha = QRhiGraphicsPipeline::One;
            blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            p->setTargetBlends({blend});
        }
        return p->create();
    };

    m_res->triCulledPipeline.reset(rhi->newGraphicsPipeline());
    m_res->triDoubleSidedPipeline.reset(rhi->newGraphicsPipeline());
    m_res->edgePipeline.reset(rhi->newGraphicsPipeline());
    if (!initBasePipeline(m_res->triCulledPipeline.get(), QRhiGraphicsPipeline::Triangles,
                          QRhiGraphicsPipeline::Back, m_res->triSrb.get(), true, false)
        || !initBasePipeline(m_res->triDoubleSidedPipeline.get(), QRhiGraphicsPipeline::Triangles,
                             QRhiGraphicsPipeline::None, m_res->triSrb.get(), true, false)
        || !initBasePipeline(m_res->edgePipeline.get(), QRhiGraphicsPipeline::Lines,
                             QRhiGraphicsPipeline::None, m_res->edgeSrb.get(), false, true)) {
        qWarning().noquote() << QStringLiteral("3D 姿态：显卡管线创建失败，改用 CPU 软件渲染");
        releaseResources();
        return false;
    }

    m_backendName = backendDisplayName(rhi->backend());
    m_available = true;
    static bool logged = false;
    if (!logged) {
        logged = true;
        qInfo().noquote() << QStringLiteral("3D 姿态：使用显卡渲染（%1，%2× MSAA）")
                                 .arg(m_backendName)
                                 .arg(m_sampleCount);
    }
    return true;
#endif
}

bool Model3DGpuRenderer::ensureTargetSize(const QSize &pixelSize)
{
    if (!m_res || !m_res->rhi)
        return false;
    if (m_res->targetSize == pixelSize && m_res->renderTarget)
        return true;

    QRhi *rhi = m_res->rhi.get();
    if (!m_res->resolveTex) {
        m_res->resolveTex.reset(rhi->newTexture(m_res->colorFormat, pixelSize, 1,
                                               QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    } else {
        m_res->resolveTex->setPixelSize(pixelSize);
    }
    if (!m_res->resolveTex->create())
        return false;

    if (m_sampleCount > 1) {
        if (!m_res->colorMsaa) {
            m_res->colorMsaa.reset(rhi->newRenderBuffer(QRhiRenderBuffer::Color, pixelSize,
                                                        m_sampleCount, {}, m_res->colorFormat));
        } else {
            m_res->colorMsaa->setPixelSize(pixelSize);
        }
        if (!m_res->colorMsaa->create())
            return false;
    }

    if (!m_res->depthBuffer) {
        m_res->depthBuffer.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, pixelSize, m_sampleCount));
    } else {
        m_res->depthBuffer->setPixelSize(pixelSize);
    }
    if (!m_res->depthBuffer->create())
        return false;

    QRhiColorAttachment colorAttachment = m_sampleCount > 1
                                              ? QRhiColorAttachment(m_res->colorMsaa.get())
                                              : QRhiColorAttachment(m_res->resolveTex.get());
    if (m_sampleCount > 1)
        colorAttachment.setResolveTexture(m_res->resolveTex.get());

    QRhiTextureRenderTargetDescription desc(colorAttachment, m_res->depthBuffer.get());
    if (!m_res->renderTarget) {
        m_res->renderTarget.reset(rhi->newTextureRenderTarget(desc));
        m_res->passDesc.reset(m_res->renderTarget->newCompatibleRenderPassDescriptor());
        m_res->renderTarget->setRenderPassDescriptor(m_res->passDesc.get());
    } else {
        m_res->renderTarget->setDescription(desc);
    }
    if (!m_res->renderTarget->create())
        return false;

    m_res->targetSize = pixelSize;
    return true;
}

void Model3DGpuRenderer::setMesh(const MeshData &mesh)
{
    if (mesh.revision != 0 && mesh.revision == m_uploadedRevision && !m_meshDirty)
        return;
    m_pendingMesh = mesh;
    m_meshDirty = true;
}

bool Model3DGpuRenderer::render(const RenderParams &params, QImage *outImage)
{
    if (!outImage || params.pixelSize.isEmpty() || !ensureAvailable() || !m_res || !m_res->rhi)
        return false;

    QRhi *rhi = m_res->rhi.get();
    const int maxTex = qMax(64, rhi->resourceLimit(QRhi::TextureSizeMax));
    const QSize target(qBound(1, params.pixelSize.width(), maxTex),
                       qBound(1, params.pixelSize.height(), maxTex));
    if (!ensureTargetSize(target)) {
        m_available = false;
        releaseResources();
        return false;
    }

    bool uploadTri = false;
    bool uploadEdge = false;
    if (m_meshDirty) {
        m_meshDirty = false;
        m_uploadedRevision = m_pendingMesh.revision;

        m_triVertexCount = quint32(m_pendingMesh.triangles.size());
        m_res->triVertexBuf.reset();
        if (m_triVertexCount > 0) {
            const quint32 bytes = quint32(m_pendingMesh.triangles.size() * sizeof(Vertex));
            m_res->triVertexBuf.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, bytes));
            if (m_res->triVertexBuf->create()) {
                uploadTri = true;
            } else {
                m_res->triVertexBuf.reset();
                m_triVertexCount = 0;
            }
        }

        m_edgeVertexCount = quint32(m_pendingMesh.edges.size());
        m_res->edgeVertexBuf.reset();
        if (m_edgeVertexCount > 0) {
            const quint32 bytes = quint32(m_pendingMesh.edges.size() * sizeof(Vertex));
            m_res->edgeVertexBuf.reset(rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, bytes));
            if (m_res->edgeVertexBuf->create()) {
                uploadEdge = true;
            } else {
                m_res->edgeVertexBuf.reset();
                m_edgeVertexCount = 0;
            }
        }
    }

    QRhiCommandBuffer *cb = nullptr;
    if (rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess || !cb) {
        m_available = false;
        releaseResources();
        return false;
    }

    QRhiResourceUpdateBatch *batch = rhi->nextResourceUpdateBatch();
    if (uploadTri && m_res->triVertexBuf && m_triVertexCount > 0) {
        const quint32 bytes = quint32(m_pendingMesh.triangles.size() * sizeof(Vertex));
        batch->uploadStaticBuffer(m_res->triVertexBuf.get(), 0, bytes, m_pendingMesh.triangles.data());
    }
    if (uploadEdge && m_res->edgeVertexBuf && m_edgeVertexCount > 0) {
        const quint32 bytes = quint32(m_pendingMesh.edges.size() * sizeof(Vertex));
        batch->uploadStaticBuffer(m_res->edgeVertexBuf.get(), 0, bytes, m_pendingMesh.edges.data());
    }

    const QMatrix4x4 corrProj = rhi->clipSpaceCorrMatrix()
                                * buildProjectionMatrix(params.focalPixels, target);
    const QMatrix4x4 view = buildViewMatrix(params.camera);
    const QMatrix4x4 model = buildModelMatrix(params.roll, params.pitch, params.yaw);
    const Model3D::Vec3 lightDir = Model3D::normalized({-0.45, 0.85, 0.55});

    UniformBlock uniforms{};
    std::memcpy(uniforms.corrProj, corrProj.constData(), 64);
    std::memcpy(uniforms.view, view.constData(), 64);
    std::memcpy(uniforms.model, model.constData(), 64);
    uniforms.cameraPos[0] = float(params.camera.position.x);
    uniforms.cameraPos[1] = float(params.camera.position.y);
    uniforms.cameraPos[2] = float(params.camera.position.z);
    uniforms.cameraPos[3] = 1.0f;
    uniforms.lightDir[0] = float(lightDir.x);
    uniforms.lightDir[1] = float(lightDir.y);
    uniforms.lightDir[2] = float(lightDir.z);
    uniforms.lightDir[3] = 0.0f;
    uniforms.params[0] = params.doubleSided ? 1.0f : 0.0f;
    uniforms.params[1] = 0.0f;
    uniforms.params[2] = 1.0f;
    uniforms.params[3] = kAmbient;
    for (size_t i = 0; i < params.partColors.size(); ++i)
        writeColor(uniforms.colors[i], params.partColors[i]);
    writeColor(uniforms.edgeColor, params.edgeColor);

    if (m_res->triVertexBuf && m_triVertexCount > 0)
        batch->updateDynamicBuffer(m_res->triUniformBuf.get(), 0, kUniformBytes, &uniforms);

    if (m_res->edgeVertexBuf && m_edgeVertexCount > 0 && params.edgeColor.alpha() > 0) {
        uniforms.params[1] = 1.0f;    // isEdge
        uniforms.params[2] = 0.999f;  // 沿视线轻微拉近，对应 1/z * 1.001，避免深度冲突且不穿透薄机翼
        batch->updateDynamicBuffer(m_res->edgeUniformBuf.get(), 0, kUniformBytes, &uniforms);
    }

    cb->beginPass(m_res->renderTarget.get(), QColor(0, 0, 0, 0), {1.0f, 0}, batch);
    cb->setViewport(QRhiViewport(0, 0, float(target.width()), float(target.height())));

    if (m_res->triVertexBuf && m_triVertexCount > 0) {
        cb->setGraphicsPipeline(params.doubleSided ? m_res->triDoubleSidedPipeline.get()
                                                   : m_res->triCulledPipeline.get());
        cb->setShaderResources(m_res->triSrb.get());
        const QRhiCommandBuffer::VertexInput vInput(m_res->triVertexBuf.get(), 0);
        cb->setVertexInput(0, 1, &vInput);
        cb->draw(m_triVertexCount);
    }

    if (m_res->edgeVertexBuf && m_edgeVertexCount > 0 && params.edgeColor.alpha() > 0) {
        cb->setGraphicsPipeline(m_res->edgePipeline.get());
        cb->setShaderResources(m_res->edgeSrb.get());
        const QRhiCommandBuffer::VertexInput vInput(m_res->edgeVertexBuf.get(), 0);
        cb->setVertexInput(0, 1, &vInput);
        cb->draw(m_edgeVertexCount);
    }

    QRhiReadbackResult rbResult;
    bool readbackDone = false;
    rbResult.completed = [&] { readbackDone = true; };
    QRhiResourceUpdateBatch *rbBatch = rhi->nextResourceUpdateBatch();
    rbBatch->readBackTexture(QRhiReadbackDescription(m_res->resolveTex.get()), &rbResult);
    cb->endPass(rbBatch);

    if (rhi->endOffscreenFrame() != QRhi::FrameOpSuccess) {
        m_available = false;
        releaseResources();
        return false;
    }
    if (!readbackDone)
        rhi->finish();

    const qsizetype expectedBytes = qsizetype(rbResult.pixelSize.width()) * qsizetype(rbResult.pixelSize.height()) * 4;
    if (!readbackDone || rbResult.pixelSize != target || rbResult.data.size() < expectedBytes) {
        m_available = false;
        releaseResources();
        return false;
    }

    const QImage::Format imgFormat = rbResult.format == QRhiTexture::BGRA8
                                         ? QImage::Format_ARGB32_Premultiplied
                                         : QImage::Format_RGBA8888_Premultiplied;
    if (outImage->size() != target || outImage->format() != imgFormat)
        *outImage = QImage(target, imgFormat);

    const int rowBytes = target.width() * 4;
    const char *src = rbResult.data.constData();
    const bool flipY = rhi->isYUpInFramebuffer();
    for (int y = 0; y < target.height(); ++y) {
        const int srcY = flipY ? (target.height() - 1 - y) : y;
        std::memcpy(outImage->scanLine(y), src + qsizetype(srcY) * rowBytes, size_t(rowBytes));
    }
    if (!m_meshDirty) {
        std::vector<Vertex>().swap(m_pendingMesh.triangles);
        std::vector<Vertex>().swap(m_pendingMesh.edges);
    }
    return true;
}
