#include "ui/waveformgpulayer.h"

#include <QFile>
#include <QGuiApplication>
#include <QMatrix4x4>
#include <rhi/qrhi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "ui/columnraster.h"

namespace {

QShader loadShader(const QString &name)
{
    QFile file(QStringLiteral(":/shaders/") + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QShader::fromSerialized(file.readAll());
}

// 单位正方形的四个角(三角形带)：左上、右上、左下、右下
constexpr float kQuad[] = {0, 0, 1, 0, 0, 1, 1, 1};
// quad 着色器里的 uniform：mat4 + vec4 + vec4 + float(std140)
constexpr int kUniformSize = 64 + 16 + 16 + 4;
// grid 着色器里的 uniform：mat4 + vec4
constexpr int kGridUniformSize = 64 + 16;
// curve 着色器里的 uniform：mat4 + rect + uv + params0 + params1 + 32 colors + 32 transforms
constexpr int kCurveUniformSize = 64 + 16 * 4 + CurveSpanBuffer::kMaxChannels * 16 * 2;

struct GridVertex
{
    float x, y, r, g, b, a;
};

// 不带引用计数地指着图片的内存：交给显卡上传时不会让原图在下一帧写的时候整张复制一份
QImage borrow(const QImage &image)
{
    return QImage(image.constBits(), image.width(), image.height(), image.bytesPerLine(), image.format());
}

}  // namespace

struct WaveformGpuLayer::Quad
{
    std::unique_ptr<QRhiTexture> texture;
    std::unique_ptr<QRhiBuffer> uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> bindings;
    bool linear = false;
};

struct WaveformGpuLayer::Resources
{
    std::unique_ptr<QRhiBuffer> vertices;
    std::unique_ptr<QRhiSampler> nearest;
    std::unique_ptr<QRhiSampler> linear;
    std::unique_ptr<QRhiGraphicsPipeline> pipeline;  // 贴图叠加到中间贴图(预乘透明度混合)
    // 中间贴图：先在这上面按预乘透明度叠好，最后一步换成不预乘的颜色画到控件的画面上
    std::unique_ptr<QRhiTexture> scene;
    std::unique_ptr<QRhiTextureRenderTarget> sceneTarget;
    std::unique_ptr<QRhiRenderPassDescriptor> scenePass;
    std::unique_ptr<QRhiGraphicsPipeline> resolvePipeline;
    QRhiRenderPassDescriptor *pass = nullptr;  // 最后一步的管线是按哪个渲染目标建的
    QShader vertexShader;
    QShader fragmentShader;
    QShader resolveShader;
    QShader gridVertexShader;
    QShader gridFragmentShader;
    QShader curveVertexShader;
    QShader curveFragmentShader;

    // 网格与坐标框批次管线
    std::unique_ptr<QRhiGraphicsPipeline> gridPipeline;
    std::unique_ptr<QRhiBuffer> gridVertices;
    int gridVertexCapacity = 0;
    std::unique_ptr<QRhiBuffer> gridUniforms;
    std::unique_ptr<QRhiShaderResourceBindings> gridBindings;
    std::vector<GridVertex> gridScratch;

    // GPU 解析 4x 子采样曲线管线
    bool curveSupported = false;
    std::unique_ptr<QRhiGraphicsPipeline> curvePipeline;
    std::unique_ptr<QRhiTexture> curveTex;
    std::unique_ptr<QRhiBuffer> curveUniforms;
    std::unique_ptr<QRhiShaderResourceBindings> curveBindings;
    std::vector<float> curveUploadScratch;

    qint64 infoKey = 0;
    std::array<Quad, 4> quads;  // 0: 底层(X轴条/参考波形), 1: 回退曲线, 2: 上层, 3: 统计标签
    bool hasUnder = false;
    bool hasOver = false;
    Quad resolve;  // 最后一步：贴中间贴图
    bool verticesUploaded = false;
    QRhiTexture::Format format = QRhiTexture::BGRA8;
};

WaveformGpuLayer::WaveformGpuLayer(QWidget *parent, FrameSource source)
    : QRhiWidget(parent)
    , m_source(std::move(source))
{
    setObjectName(QStringLiteral("waveformGpuLayer"));
    setAttribute(Qt::WA_TransparentForMouseEvents);  // 鼠标、滚轮都给下面的 WaveformView
    // 跟底下的控件按透明度混合(毛玻璃开着、控件不透明度 0% 时底色是透明的)。
    // 代价是上面不能再叠别的控件，这一层也不需要
    setAttribute(Qt::WA_AlwaysStackOnTop);
}

WaveformGpuLayer::~WaveformGpuLayer() = default;

bool WaveformGpuLayer::supportsCurveShader() const
{
    return m_res && m_res->curveSupported && m_res->curvePipeline != nullptr;
}

static bool g_gpuRuntimeFailed = false;

void WaveformGpuLayer::markRuntimeFailed()
{
    g_gpuRuntimeFailed = true;
}

bool WaveformGpuLayer::wanted()
{
    if (g_gpuRuntimeFailed)
        return false;
    static const bool supported = [] {
#ifdef __EMSCRIPTEN__
        return false;
#else
        if (qgetenv("VELIX_WAVEFORM_GPU") != "1")
            return false;
        const QString platform = QGuiApplication::platformName();
        if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal"))
            return false;
        return true;
#endif
    }();
    return supported;
}

void WaveformGpuLayer::initialize(QRhiCommandBuffer *)
{
    QRhi *gpu = rhi();
    if (!m_res) {
        m_res = std::make_unique<Resources>();
        m_res->vertexShader = loadShader(QStringLiteral("waveformquad.vert.qsb"));
        m_res->fragmentShader = loadShader(QStringLiteral("waveformquad.frag.qsb"));
        m_res->resolveShader = loadShader(QStringLiteral("waveformresolve.frag.qsb"));
        m_res->gridVertexShader = loadShader(QStringLiteral("waveformgrid.vert.qsb"));
        m_res->gridFragmentShader = loadShader(QStringLiteral("waveformgrid.frag.qsb"));
        m_res->curveVertexShader = loadShader(QStringLiteral("waveformcurve.vert.qsb"));
        m_res->curveFragmentShader = loadShader(QStringLiteral("waveformcurve.frag.qsb"));

        // ARGB32_Premultiplied 在内存里是 B G R A：能直接当 BGRA8 传，不能就转成 RGBA 再传
        m_res->format = gpu->isTextureFormatSupported(QRhiTexture::BGRA8) ? QRhiTexture::BGRA8 : QRhiTexture::RGBA8;
        m_res->vertices.reset(gpu->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(kQuad)));
        m_res->vertices->create();
        m_res->nearest.reset(gpu->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                                             QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        m_res->nearest->create();
        m_res->linear.reset(gpu->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                            QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        m_res->linear->create();
        for (Quad &quad : m_res->quads) {
            quad.uniforms.reset(gpu->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformSize));
            quad.uniforms->create();
            // 先用一张 1×1 的贴图占位，第一帧按实际大小换
            quad.texture.reset(gpu->newTexture(m_res->format, QSize(1, 1)));
            quad.texture->create();
        }
        m_res->quads[1].linear = true;  // 曲线纵向会拉伸
        m_res->resolve.uniforms.reset(gpu->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kUniformSize));
        m_res->resolve.uniforms->create();
        m_res->scene.reset(gpu->newTexture(QRhiTexture::RGBA8, QSize(1, 1), 1, QRhiTexture::RenderTarget));
        m_res->scene->create();
        m_res->resolve.texture.reset();  // 用 scene，不归它管
        m_res->sceneTarget.reset(gpu->newTextureRenderTarget({m_res->scene.get()}));
        m_res->scenePass.reset(m_res->sceneTarget->newCompatibleRenderPassDescriptor());
        m_res->sceneTarget->setRenderPassDescriptor(m_res->scenePass.get());
        m_res->sceneTarget->create();
        m_res->resolve.bindings.reset(gpu->newShaderResourceBindings());
        m_res->resolve.bindings->setBindings({
            QRhiShaderResourceBinding::uniformBuffer(
                0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
                m_res->resolve.uniforms.get()),
            QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_res->scene.get(),
                                                      m_res->nearest.get()),
        });
        m_res->resolve.bindings->create();
        for (Quad &quad : m_res->quads) {
            quad.bindings.reset(gpu->newShaderResourceBindings());
            quad.bindings->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(
                    0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
                    quad.uniforms.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage,
                                                          quad.texture.get(),
                                                          quad.linear ? m_res->linear.get() : m_res->nearest.get()),
            });
            quad.bindings->create();
        }

        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;  // 预乘透明度的混合
        blend.srcColor = QRhiGraphicsPipeline::One;
        blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        blend.srcAlpha = QRhiGraphicsPipeline::One;
        blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;

        m_res->pipeline.reset(gpu->newGraphicsPipeline());
        m_res->pipeline->setTargetBlends({blend});
        m_res->pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
        setupPipeline(m_res->pipeline.get(), m_res->vertexShader, m_res->fragmentShader, m_res->quads[0].bindings.get(),
                      m_res->scenePass.get());

        // 初始化 GPU 网格批次管线
        if (m_res->gridVertexShader.isValid() && m_res->gridFragmentShader.isValid()) {
            m_res->gridVertexCapacity = 256 * 6;
            m_res->gridVertices.reset(
                gpu->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer,
                               quint32(m_res->gridVertexCapacity * int(sizeof(GridVertex)))));
            m_res->gridVertices->create();
            m_res->gridUniforms.reset(gpu->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kGridUniformSize));
            m_res->gridUniforms->create();
            m_res->gridBindings.reset(gpu->newShaderResourceBindings());
            m_res->gridBindings->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage,
                                                         m_res->gridUniforms.get()),
            });
            m_res->gridBindings->create();
            m_res->gridPipeline.reset(gpu->newGraphicsPipeline());
            m_res->gridPipeline->setTargetBlends({blend});
            setupPipeline(m_res->gridPipeline.get(), m_res->gridVertexShader, m_res->gridFragmentShader,
                          m_res->gridBindings.get(), m_res->scenePass.get(), true, int(sizeof(GridVertex)), true);
        }

        // 初始化 GPU 4x 子采样曲线管线（需要 RGBA32F 支持）
        m_res->curveSupported = gpu->isTextureFormatSupported(QRhiTexture::RGBA32F)
            && m_res->curveVertexShader.isValid() && m_res->curveFragmentShader.isValid();
        if (m_res->curveSupported) {
            m_res->curveTex.reset(gpu->newTexture(QRhiTexture::RGBA32F, QSize(1, 2)));
            m_res->curveTex->create();
            m_res->curveUniforms.reset(gpu->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, kCurveUniformSize));
            m_res->curveUniforms->create();
            m_res->curveBindings.reset(gpu->newShaderResourceBindings());
            m_res->curveBindings->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(
                    0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
                    m_res->curveUniforms.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage,
                                                          m_res->curveTex.get(), m_res->nearest.get()),
            });
            m_res->curveBindings->create();
            m_res->curvePipeline.reset(gpu->newGraphicsPipeline());
            m_res->curvePipeline->setTargetBlends({blend});
            m_res->curvePipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
            setupPipeline(m_res->curvePipeline.get(), m_res->curveVertexShader, m_res->curveFragmentShader,
                          m_res->curveBindings.get(), m_res->scenePass.get());
        }
    }
    // 控件的渲染目标换了(大小变了时可能重建)：最后一步的管线跟着重建
    if (m_res->resolvePipeline && m_res->pass == renderTarget()->renderPassDescriptor())
        return;
    m_res->pass = renderTarget()->renderPassDescriptor();
    m_res->resolvePipeline.reset(gpu->newGraphicsPipeline());  // 不混合：直接写进画面
    setupPipeline(m_res->resolvePipeline.get(), m_res->vertexShader, m_res->resolveShader, m_res->resolve.bindings.get(),
                  m_res->pass);
}

void WaveformGpuLayer::setupPipeline(QRhiGraphicsPipeline *pipeline, const QShader &vertex, const QShader &fragment,
                                     QRhiShaderResourceBindings *bindings, QRhiRenderPassDescriptor *pass,
                                     bool triangles, int vertexStride, bool withColorAttr)
{
    pipeline->setTopology(triangles ? QRhiGraphicsPipeline::Triangles : QRhiGraphicsPipeline::TriangleStrip);
    pipeline->setShaderStages({{QRhiShaderStage::Vertex, vertex}, {QRhiShaderStage::Fragment, fragment}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{quint32(vertexStride)}});
    if (withColorAttr) {
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                              {0, 1, QRhiVertexInputAttribute::Float4, quint32(2 * sizeof(float))}});
    } else {
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
    }
    pipeline->setVertexInputLayout(layout);
    pipeline->setShaderResourceBindings(bindings);
    pipeline->setRenderPassDescriptor(pass);
    pipeline->create();
}

void WaveformGpuLayer::releaseResources()
{
    m_res.reset();
}

// 图片传到这张贴图上：大小变了就换一张新贴图、整张传；没变只传改过的那块(dirty 为空就是整张)
void WaveformGpuLayer::uploadImage(QRhiResourceUpdateBatch *batch, Quad &quad, const QImage &image, const QRect &dirty)
{
    if (image.isNull())
        return;
    QRect region = dirty.isEmpty() ? image.rect() : dirty.intersected(image.rect());
    if (quad.texture->pixelSize() != image.size()) {
        quad.texture->setPixelSize(image.size());
        quad.texture->create();  // 同一个对象换了底下的贴图，绑定照旧可用
        quad.bindings->create();
        region = image.rect();
    }
    if (region.isEmpty())
        return;
    QImage source = borrow(image);
    if (m_res->format == QRhiTexture::RGBA8)
        source = source.copy(region).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    else if (region != image.rect())
        source = source.copy(region);  // 只传这一块：各图形接口按原图行宽取像素，切出来再传最稳妥
    QRhiTextureSubresourceUploadDescription description(source);
    description.setDestinationTopLeft(region.topLeft());
    batch->uploadTexture(quad.texture.get(), QRhiTextureUploadDescription({0, 0, description}));
}

void WaveformGpuLayer::uploadCurveSpans(QRhiResourceUpdateBatch *batch, CurveSpanBuffer &spans)
{
    const QSize texSize(spans.storageWidth(), spans.storageRows());
    if (texSize.width() <= 0 || texSize.height() <= 0)
        return;
    QRect region = spans.takeDirty();
    if (m_res->curveTex->pixelSize() != texSize) {
        m_res->curveTex->setPixelSize(texSize);
        m_res->curveTex->create();
        m_res->curveBindings->create();
        region = QRect(QPoint(0, 0), texSize);
    } else {
        region = region.intersected(QRect(QPoint(0, 0), texSize));
    }
    if (region.isEmpty())
        return;

    if (region == QRect(QPoint(0, 0), texSize)) {
        const quint32 bytes = quint32(size_t(texSize.width()) * size_t(texSize.height()) * 4 * sizeof(float));
        QRhiTextureSubresourceUploadDescription desc(spans.data(), bytes);
        desc.setSourceSize(texSize);
        desc.setDestinationTopLeft(QPoint(0, 0));
        batch->uploadTexture(m_res->curveTex.get(), QRhiTextureUploadDescription({0, 0, desc}));
        return;
    }

    const int w = region.width();
    const int h = region.height();
    m_res->curveUploadScratch.resize(size_t(w) * size_t(h) * 4);
    const int stride = spans.storageWidth() * 4;
    const float *srcBase = spans.data();
    float *dst = m_res->curveUploadScratch.data();
    for (int r = 0; r < h; ++r) {
        const float *srcRow = srcBase + size_t(region.top() + r) * size_t(stride) + size_t(region.left()) * 4;
        std::memcpy(dst + size_t(r) * size_t(w) * 4, srcRow, size_t(w) * 4 * sizeof(float));
    }
    QRhiTextureSubresourceUploadDescription desc(m_res->curveUploadScratch.data(),
                                                 quint32(m_res->curveUploadScratch.size() * sizeof(float)));
    desc.setSourceSize(region.size());
    desc.setDestinationTopLeft(region.topLeft());
    batch->uploadTexture(m_res->curveTex.get(), QRhiTextureUploadDescription({0, 0, desc}));
}

// rect：贴到哪里(物理像素，左上原点)；uv：取贴图的哪一块(0 ~ 1)
void WaveformGpuLayer::setQuad(QRhiResourceUpdateBatch *batch, Quad &quad, const QRectF &rect, const QRectF &uv,
                               double opacity)
{
    const QSize target = renderTarget()->pixelSize();
    const float w = float(qMax(1, target.width()));
    const float h = float(qMax(1, target.height()));
    float data[kUniformSize / 4];
    const QMatrix4x4 corr = rhi()->clipSpaceCorrMatrix();
    std::memcpy(data, corr.constData(), 64);
    data[16] = float(rect.left()) / w * 2.0f - 1.0f;
    data[17] = 1.0f - float(rect.top()) / h * 2.0f;
    data[18] = float(rect.right()) / w * 2.0f - 1.0f;
    data[19] = 1.0f - float(rect.bottom()) / h * 2.0f;
    data[20] = float(uv.left());
    data[21] = float(uv.top());
    data[22] = float(uv.right());
    data[23] = float(uv.bottom());
    data[24] = float(opacity);
    batch->updateDynamicBuffer(quad.uniforms.get(), 0, kUniformSize, data);
}

void WaveformGpuLayer::setCurveUniforms(QRhiResourceUpdateBatch *batch, const QRectF &rect, const CurveSpanBuffer &spans,
                                        const std::vector<QColor> &colors, double yLow, double yHigh, double lineWidth,
                                        double opacity)
{
    const QSize target = renderTarget()->pixelSize();
    const float w = float(qMax(1, target.width()));
    const float h = float(qMax(1, target.height()));
    std::array<float, kCurveUniformSize / 4> data{};
    const QMatrix4x4 corr = rhi()->clipSpaceCorrMatrix();
    std::memcpy(data.data(), corr.constData(), 64);
    // rect
    data[16] = float(rect.left()) / w * 2.0f - 1.0f;
    data[17] = 1.0f - float(rect.top()) / h * 2.0f;
    data[18] = float(rect.right()) / w * 2.0f - 1.0f;
    data[19] = 1.0f - float(rect.bottom()) / h * 2.0f;
    // uv (0..1 across plot rect)
    data[20] = 0.0f;
    data[21] = 0.0f;
    data[22] = 1.0f;
    data[23] = 1.0f;
    // params0: plotWidthPx, plotHeightPx, storageWidth, texHeight
    const float plotWidthPx = float(std::max(1, spans.width()));
    const float plotHeightPx = float(std::max(1.0, rect.height()));
    data[24] = plotWidthPx;
    data[25] = plotHeightPx;
    data[26] = float(std::max(1, spans.storageWidth()));
    data[27] = float(std::max(1, spans.storageRows()));
    // params1: offsetPx, halfWidthPx, channelCount, opacity
    const int chCount = std::min({spans.channelCount(), int(colors.size()), CurveSpanBuffer::kMaxChannels});
    data[28] = float(spans.offset());
    data[29] = float(lineWidth * 0.5);
    data[30] = float(chCount);
    data[31] = float(opacity);

    const double midD = 0.5 * (yLow + yHigh);
    const float yRef = float(midD);
    const float yScale = float(-double(plotHeightPx) / (yHigh - yLow));
    const float yBias = float(0.5 * double(plotHeightPx) + (double(yRef) - midD) * double(yScale));

    constexpr int kColorsOffset = 32;
    constexpr int kTransformsOffset = 32 + CurveSpanBuffer::kMaxChannels * 4;
    for (int i = 0; i < chCount; ++i) {
        const QColor &c = colors[size_t(i)];
        const float a = float(c.alphaF());
        float *dstColor = data.data() + kColorsOffset + i * 4;
        dstColor[0] = float(c.redF()) * a;
        dstColor[1] = float(c.greenF()) * a;
        dstColor[2] = float(c.blueF()) * a;
        dstColor[3] = a;

        float *dstTrans = data.data() + kTransformsOffset + i * 4;
        dstTrans[0] = yScale;
        dstTrans[1] = yBias;
        dstTrans[2] = yRef;
        dstTrans[3] = 0.0f;
    }
    batch->updateDynamicBuffer(m_res->curveUniforms.get(), 0, kCurveUniformSize, data.data());
}

void WaveformGpuLayer::render(QRhiCommandBuffer *cb)
{
    if (!m_res || !m_res->pipeline || !m_res->resolvePipeline)
        return;
    const QSize target = renderTarget()->pixelSize();
    if (m_res->scene->pixelSize() != target) {
        m_res->scene->setPixelSize(target);
        m_res->scene->create();
        m_res->sceneTarget->create();
        m_res->resolve.bindings->create();
    }
    const qreal dpr = devicePixelRatioF();
    const Frame frame = m_source ? m_source(target) : Frame();

    QRhiResourceUpdateBatch *batch = rhi()->nextResourceUpdateBatch();
    if (!m_res->verticesUploaded) {
        batch->uploadStaticBuffer(m_res->vertices.get(), kQuad);
        m_res->verticesUploaded = true;
    }
    const QRectF full(QPointF(0, 0), QSizeF(target));
    const QRectF unit(0, 0, 1, 1);

    // 1. 网格矩形批次顶点与 uniform
    bool drawGrid = false;
    if (frame.gridRects && !frame.gridRects->empty() && m_res->gridPipeline) {
        m_res->gridScratch.clear();
        m_res->gridScratch.reserve(frame.gridRects->size() * 6);
        for (const GridRect &gr : *frame.gridRects) {
            if (gr.rect.width() <= 0.0 || gr.rect.height() <= 0.0)
                continue;
            const float x0 = float(gr.rect.left() * dpr);
            const float y0 = float(gr.rect.top() * dpr);
            const float x1 = float(gr.rect.right() * dpr);
            const float y1 = float(gr.rect.bottom() * dpr);
            const float a = float(gr.color.alphaF());
            const float r = float(gr.color.redF()) * a;
            const float g = float(gr.color.greenF()) * a;
            const float b = float(gr.color.blueF()) * a;
            m_res->gridScratch.push_back({x0, y0, r, g, b, a});
            m_res->gridScratch.push_back({x1, y0, r, g, b, a});
            m_res->gridScratch.push_back({x0, y1, r, g, b, a});
            m_res->gridScratch.push_back({x1, y0, r, g, b, a});
            m_res->gridScratch.push_back({x1, y1, r, g, b, a});
            m_res->gridScratch.push_back({x0, y1, r, g, b, a});
        }
        if (!m_res->gridScratch.empty()) {
            const int needed = int(m_res->gridScratch.size());
            if (needed > m_res->gridVertexCapacity) {
                while (m_res->gridVertexCapacity < needed)
                    m_res->gridVertexCapacity *= 2;
                m_res->gridVertices->setSize(quint32(m_res->gridVertexCapacity * int(sizeof(GridVertex))));
                m_res->gridVertices->create();
            }
            batch->updateDynamicBuffer(m_res->gridVertices.get(), 0, quint32(needed * int(sizeof(GridVertex))),
                                       m_res->gridScratch.data());
            float gridUbo[kGridUniformSize / 4]{};
            const QMatrix4x4 corr = rhi()->clipSpaceCorrMatrix();
            std::memcpy(gridUbo, corr.constData(), 64);
            gridUbo[16] = 2.0f / float(qMax(1, target.width()));
            gridUbo[17] = -2.0f / float(qMax(1, target.height()));
            batch->updateDynamicBuffer(m_res->gridUniforms.get(), 0, kGridUniformSize, gridUbo);
            drawGrid = true;
        }
    }

    // 2. 底层贴图（条件上传 + 目标矩形）
    const bool drawInfo = frame.info && !frame.info->isNull();
    if (drawInfo) {
        auto &quad = m_res->quads[3];
        if (m_res->infoKey != frame.info->cacheKey()) {
            uploadImage(batch, quad, *frame.info, QRect());
            m_res->infoKey = frame.info->cacheKey();
        }
        setQuad(batch, quad, QRectF(frame.infoPos * dpr, QSizeF(frame.info->size())), unit, 1.0);
    }
    bool drawUnder = false;
    if (frame.under && !frame.under->isNull()) {
        if (!m_res->hasUnder || frame.underChanged || m_res->quads[0].texture->pixelSize() != frame.under->size()) {
            uploadImage(batch, m_res->quads[0], *frame.under, QRect());
            m_res->hasUnder = true;
        }
        const QRectF dst = frame.underRect.isEmpty()
            ? full
            : QRectF(frame.underRect.left() * dpr, frame.underRect.top() * dpr, frame.underRect.width() * dpr,
                     frame.underRect.height() * dpr);
        setQuad(batch, m_res->quads[0], dst, unit, 1.0);
        drawUnder = true;
    }

    // 3. 曲线层：优先 RGBA32F GPU 解析着色器，回退 ColumnRaster 贴图
    QRect traceScissor;
    if (!frame.traceClip.isEmpty()) {
        const QRectF clip(frame.traceClip.left() * dpr, frame.traceClip.top() * dpr, frame.traceClip.width() * dpr,
                          frame.traceClip.height() * dpr);
        traceScissor = clip.toAlignedRect().intersected(QRect(QPoint(0, 0), target));
    }
    bool drawCurveShader = false;
    bool drawTraceQuad = false;
    if (!traceScissor.isEmpty() && frame.curveSpans && frame.curveSpans->width() > 0
        && frame.curveSpans->channelCount() > 0 && frame.curveColors && !frame.curveColors->empty()
        && frame.curveYHigh > frame.curveYLow && supportsCurveShader()) {
        uploadCurveSpans(batch, *frame.curveSpans);
        const QRectF rect(frame.traceRect.left() * dpr, frame.traceRect.top() * dpr, frame.traceRect.width() * dpr,
                          frame.traceRect.height() * dpr);
        setCurveUniforms(batch, rect, *frame.curveSpans, *frame.curveColors, frame.curveYLow, frame.curveYHigh,
                         frame.curveLineWidth, frame.traceOpacity);
        drawCurveShader = true;
    } else if (!traceScissor.isEmpty() && frame.traces && !frame.traces->storage().isNull()
               && frame.traces->width() > 0) {
        ColumnRaster &raster = *frame.traces;
        const QImage &storage = raster.storage();
        Quad &quad = m_res->quads[1];
        const QRect dirty = raster.takeDirty();
        if (quad.texture->pixelSize() != storage.size())
            uploadImage(batch, quad, storage, QRect());
        else if (!dirty.isEmpty())
            uploadImage(batch, quad, storage, dirty);
        const double sw = storage.width();
        const QRectF uv(raster.offset() / sw, 0.0, raster.width() / sw, 1.0);
        const QRectF rect(frame.traceRect.left() * dpr, frame.traceRect.top() * dpr, frame.traceRect.width() * dpr,
                          frame.traceRect.height() * dpr);
        setQuad(batch, quad, rect, uv, frame.traceOpacity);
        drawTraceQuad = true;
    }

    // 4. 上层贴图（条件上传 + 局部脏区更新）
    bool drawOver = false;
    if (frame.showOver && frame.over && !frame.over->isNull()) {
        if (!m_res->hasOver || m_res->quads[2].texture->pixelSize() != frame.over->size()) {
            uploadImage(batch, m_res->quads[2], *frame.over, QRect());
            m_res->hasOver = true;
        } else if (frame.overChanged) {
            uploadImage(batch, m_res->quads[2], *frame.over, frame.overDirty);
        }
        setQuad(batch, m_res->quads[2], full, unit, 1.0);
        drawOver = true;
    }

    QColor clear = frame.background.isValid() ? frame.background : QColor(Qt::transparent);
    const float a = clear.alphaF();
    const QColor premultiplied = QColor::fromRgbF(clear.redF() * a, clear.greenF() * a, clear.blueF() * a, a);
    // 最后一步贴中间贴图：OpenGL 渲染到贴图上的画面是上下颠倒存的，取的时候翻回来
    const bool flipped = rhi()->isYUpInFramebuffer();
    setQuad(batch, m_res->resolve, full, flipped ? QRectF(0, 1, 1, -1) : unit, 1.0);

    cb->beginPass(m_res->sceneTarget.get(), premultiplied, {1.0f, 0}, batch);
    cb->setViewport(QRhiViewport(0, 0, float(target.width()), float(target.height())));
    if (drawGrid) {
        cb->setGraphicsPipeline(m_res->gridPipeline.get());
        cb->setShaderResources(m_res->gridBindings.get());
        const QRhiCommandBuffer::VertexInput gridInput(m_res->gridVertices.get(), 0);
        cb->setVertexInput(0, 1, &gridInput);
        cb->draw(quint32(m_res->gridScratch.size()));
    }
    const QRhiCommandBuffer::VertexInput input(m_res->vertices.get(), 0);
    if (drawUnder) {
        cb->setGraphicsPipeline(m_res->pipeline.get());
        cb->setScissor(QRhiScissor(0, 0, target.width(), target.height()));
        cb->setShaderResources(m_res->quads[0].bindings.get());
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    }
    if (drawCurveShader) {
        cb->setGraphicsPipeline(m_res->curvePipeline.get());
        cb->setScissor(QRhiScissor(traceScissor.left(), target.height() - traceScissor.bottom() - 1,
                                   traceScissor.width(), traceScissor.height()));
        cb->setShaderResources(m_res->curveBindings.get());
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    } else if (drawTraceQuad) {
        cb->setGraphicsPipeline(m_res->pipeline.get());
        cb->setScissor(QRhiScissor(traceScissor.left(), target.height() - traceScissor.bottom() - 1,
                                   traceScissor.width(), traceScissor.height()));
        cb->setShaderResources(m_res->quads[1].bindings.get());
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    }
    if (drawInfo) {
        cb->setGraphicsPipeline(m_res->pipeline.get());
        cb->setScissor(QRhiScissor(0, 0, target.width(), target.height()));
        cb->setShaderResources(m_res->quads[3].bindings.get());
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    }
    if (drawOver) {
        cb->setGraphicsPipeline(m_res->pipeline.get());
        cb->setScissor(QRhiScissor(0, 0, target.width(), target.height()));
        cb->setShaderResources(m_res->quads[2].bindings.get());
        cb->setVertexInput(0, 1, &input);
        cb->draw(4);
    }
    cb->endPass();

    cb->beginPass(renderTarget(), Qt::transparent, {1.0f, 0});
    cb->setGraphicsPipeline(m_res->resolvePipeline.get());
    cb->setViewport(QRhiViewport(0, 0, float(target.width()), float(target.height())));
    cb->setShaderResources(m_res->resolve.bindings.get());
    cb->setVertexInput(0, 1, &input);
    cb->draw(4);
    cb->endPass();
}
