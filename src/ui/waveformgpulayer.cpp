#include "ui/waveformgpulayer.h"

#include <QFile>
#include <QGuiApplication>
#include <QMatrix4x4>
#include <rhi/qrhi.h>

#include <array>
#include <cstring>

#include "ui/columnraster.h"
#include "ui/smoothing.h"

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
// 着色器里的 uniform：mat4 + vec4 + vec4 + float(std140)
constexpr int kUniformSize = 64 + 16 + 16 + 4;

// 不带引用计数地指着图片的内存：交给显卡上传时不会让原图在下一帧写的时候整张复制一份
QImage borrow(const QImage &image)
{
    return QImage(image.constBits(), image.width(), image.height(), image.bytesPerLine(), image.format());
}

} // namespace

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
    std::unique_ptr<QRhiGraphicsPipeline> pipeline;  // 三张贴图叠到中间贴图上(预乘透明度混合)
    // 中间贴图：先在这上面按预乘透明度叠好，最后一步换成不预乘的颜色画到控件的画面上
    std::unique_ptr<QRhiTexture> scene;
    std::unique_ptr<QRhiTextureRenderTarget> sceneTarget;
    std::unique_ptr<QRhiRenderPassDescriptor> scenePass;
    std::unique_ptr<QRhiGraphicsPipeline> resolvePipeline;
    QRhiRenderPassDescriptor *pass = nullptr;  // 最后一步的管线是按哪个渲染目标建的
    QShader vertexShader;
    QShader fragmentShader;
    QShader resolveShader;
    std::array<Quad, 3> quads;  // 底层、曲线、上层
    Quad resolve;               // 最后一步：贴中间贴图
    bool verticesUploaded = false;
    QRhiTexture::Format format = QRhiTexture::BGRA8;
    const QImage *traceStorage = nullptr;  // 曲线贴图对应的画布(换了一张就整张重传)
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

bool WaveformGpuLayer::wanted()
{
    static const bool decided = [] {
        const QByteArray forced = qgetenv("VELIX_WAVEFORM_GPU");
        if (forced == "0")
            return false;
        const QString platform = QGuiApplication::platformName();
        if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal"))
            return false;
        return forced == "1" || Smoothing::waveformGpu();
    }();
    return decided;
}

void WaveformGpuLayer::initialize(QRhiCommandBuffer *)
{
    QRhi *gpu = rhi();
    if (!m_res) {
        m_res = std::make_unique<Resources>();
        m_res->vertexShader = loadShader(QStringLiteral("waveformquad.vert.qsb"));
        m_res->fragmentShader = loadShader(QStringLiteral("waveformquad.frag.qsb"));
        m_res->resolveShader = loadShader(QStringLiteral("waveformresolve.frag.qsb"));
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
            QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage
                                                            | QRhiShaderResourceBinding::FragmentStage,
                                                     m_res->resolve.uniforms.get()),
            QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_res->scene.get(),
                                                      m_res->nearest.get()),
        });
        m_res->resolve.bindings->create();
        for (Quad &quad : m_res->quads) {
            quad.bindings.reset(gpu->newShaderResourceBindings());
            quad.bindings->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage
                                                                | QRhiShaderResourceBinding::FragmentStage,
                                                         quad.uniforms.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, quad.texture.get(),
                                                          quad.linear ? m_res->linear.get() : m_res->nearest.get()),
            });
            quad.bindings->create();
        }
        m_res->pipeline.reset(gpu->newGraphicsPipeline());
        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;  // 预乘透明度的混合
        blend.srcColor = QRhiGraphicsPipeline::One;
        blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        blend.srcAlpha = QRhiGraphicsPipeline::One;
        blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        m_res->pipeline->setTargetBlends({blend});
        m_res->pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
        setupPipeline(m_res->pipeline.get(), m_res->fragmentShader, m_res->quads[0].bindings.get(), m_res->scenePass.get());
    }
    // 控件的渲染目标换了(大小变了时可能重建)：最后一步的管线跟着重建
    if (m_res->resolvePipeline && m_res->pass == renderTarget()->renderPassDescriptor())
        return;
    m_res->pass = renderTarget()->renderPassDescriptor();
    m_res->resolvePipeline.reset(gpu->newGraphicsPipeline());  // 不混合：直接写进画面
    setupPipeline(m_res->resolvePipeline.get(), m_res->resolveShader, m_res->resolve.bindings.get(), m_res->pass);
}

void WaveformGpuLayer::setupPipeline(QRhiGraphicsPipeline *pipeline, const QShader &fragment,
                                     QRhiShaderResourceBindings *bindings, QRhiRenderPassDescriptor *pass)
{
    pipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline->setShaderStages({{QRhiShaderStage::Vertex, m_res->vertexShader}, {QRhiShaderStage::Fragment, fragment}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{2 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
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

// rect：贴到哪里(物理像素，左上原点)；uv：取贴图的哪一块(0 ~ 1)
void WaveformGpuLayer::setQuad(QRhiResourceUpdateBatch *batch, Quad &quad, const QRectF &rect, const QRectF &uv, double opacity)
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
    bool draw[3] = {false, false, false};
    if (frame.under && !frame.under->isNull()) {
        uploadImage(batch, m_res->quads[0], *frame.under, QRect());
        setQuad(batch, m_res->quads[0], full, unit, 1.0);
        draw[0] = true;
    }
    if (frame.over && !frame.over->isNull()) {
        uploadImage(batch, m_res->quads[2], *frame.over, QRect());
        setQuad(batch, m_res->quads[2], full, unit, 1.0);
        draw[2] = true;
    }
    QRect traceScissor;
    if (frame.traces && !frame.traces->storage().isNull() && frame.traces->width() > 0) {
        ColumnRaster &raster = *frame.traces;
        const QImage &storage = raster.storage();
        Quad &quad = m_res->quads[1];
        // 画布重新分配过(大小变了)：整张传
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
        const QRectF clip(frame.traceClip.left() * dpr, frame.traceClip.top() * dpr, frame.traceClip.width() * dpr,
                          frame.traceClip.height() * dpr);
        traceScissor = clip.toAlignedRect().intersected(QRect(QPoint(0, 0), target));
        draw[1] = !traceScissor.isEmpty();
    }

    QColor clear = frame.background.isValid() ? frame.background : QColor(Qt::transparent);
    const float a = clear.alphaF();
    const QColor premultiplied = QColor::fromRgbF(clear.redF() * a, clear.greenF() * a, clear.blueF() * a, a);
    // 最后一步贴中间贴图：OpenGL 渲染到贴图上的画面是上下颠倒存的，取的时候翻回来
    const bool flipped = rhi()->isYUpInFramebuffer();
    setQuad(batch, m_res->resolve, full, flipped ? QRectF(0, 1, 1, -1) : unit, 1.0);

    cb->beginPass(m_res->sceneTarget.get(), premultiplied, {1.0f, 0}, batch);
    cb->setGraphicsPipeline(m_res->pipeline.get());
    cb->setViewport(QRhiViewport(0, 0, float(target.width()), float(target.height())));
    const QRhiCommandBuffer::VertexInput input(m_res->vertices.get(), 0);
    for (int i = 0; i < 3; ++i) {
        if (!draw[i])
            continue;
        // 剪裁框的原点在左下角(OpenGL 的习惯，QRhi 在别的图形接口上自己换算)
        const QRect box = i == 1 ? traceScissor : QRect(QPoint(0, 0), target);
        cb->setScissor(QRhiScissor(box.left(), target.height() - box.bottom() - 1, box.width(), box.height()));
        cb->setShaderResources(m_res->quads[size_t(i)].bindings.get());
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
