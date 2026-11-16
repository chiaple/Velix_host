#include "ui/waveformgpurenderer.h"

#include <QGuiApplication>
#include <QPainter>
#include <QPalette>
#include <QScopeGuard>
#include <QDebug>
#include <QElapsedTimer>
#include <cmath>
#if defined(VELIX_HAS_OPENGL)
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QOpenGLPaintDevice>
#include <QSurfaceFormat>
#endif

struct WaveformGpuRenderer::Impl
{
    bool tried = false, ready = false, warmed = false;
    QString description;
    quint64 allocations = 0;
    Timings timings;
#if defined(VELIX_HAS_OPENGL)
    QOffscreenSurface surface;
    QOpenGLContext context;
    std::unique_ptr<QOpenGLFramebufferObject> frame, resolved;
    int maxSize = 0;
#endif
};

WaveformGpuRenderer::WaveformGpuRenderer() : m_impl(std::make_unique<Impl>()) {}
WaveformGpuRenderer::~WaveformGpuRenderer() { releaseFrame(); }
void WaveformGpuRenderer::releaseFrame()
{
#if defined(VELIX_HAS_OPENGL)
    auto &d = *m_impl;
    QOpenGLContext *previous = QOpenGLContext::currentContext();
    QSurface *previousSurface = previous ? previous->surface() : nullptr;
    if ((d.frame || d.resolved) && d.context.makeCurrent(&d.surface)) {
        d.resolved.reset();
        d.frame.reset();
        d.context.doneCurrent();
        if (previous && previous!=&d.context && previousSurface) previous->makeCurrent(previousSurface);
    }
#endif
}
QString WaveformGpuRenderer::description() const { return m_impl->description; }
quint64 WaveformGpuRenderer::frameAllocationCount() const { return m_impl->allocations; }
WaveformGpuRenderer::Timings WaveformGpuRenderer::lastTimings() const { return m_impl->timings; }

bool WaveformGpuRenderer::initialize()
{
    auto &d = *m_impl;
    if (d.tried) return d.ready;
    d.tried = true;
#if defined(VELIX_HAS_OPENGL)
    if (QGuiApplication::platformName() == QLatin1String("offscreen")
        && !qEnvironmentVariableIsSet("VELIX_GPU_ALLOW_SOFTWARE")) {
        d.description = QStringLiteral("无图形显示的平台");
        return false;
    }
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setDepthBufferSize(24); format.setStencilBufferSize(8);
    d.context.setFormat(format);
    if (!d.context.create()) { d.description = QStringLiteral("无法创建 OpenGL 上下文"); return false; }
    d.surface.setFormat(d.context.format()); d.surface.setScreen(d.context.screen()); d.surface.create();
    if (!d.surface.isValid()) { d.description = QStringLiteral("无法创建离屏绘图表面"); return false; }
    QOpenGLContext *previous = QOpenGLContext::currentContext();
    QSurface *previousSurface = previous ? previous->surface() : nullptr;
    if (!d.context.makeCurrent(&d.surface)) { d.description = QStringLiteral("无法激活离屏上下文"); return false; }
    const auto restore = qScopeGuard([&] {
        d.context.doneCurrent();
        if (previous && previousSurface) previous->makeCurrent(previousSurface);
    });
    const auto *name = d.context.functions()->glGetString(GL_RENDERER);
    d.description = name ? QString::fromLatin1(reinterpret_cast<const char *>(name)) : QStringLiteral("OpenGL");
    const QString renderer = d.description.toLower();
    if (!qEnvironmentVariableIsSet("VELIX_GPU_ALLOW_SOFTWARE")
        && (renderer.contains("llvmpipe") || renderer.contains("softpipe") || renderer.contains("swiftshader")
            || renderer.contains("software") || renderer.contains("basic render"))) return false;
    d.context.functions()->glGetIntegerv(GL_MAX_TEXTURE_SIZE,&d.maxSize);
    d.ready = d.maxSize > 0 && QOpenGLFramebufferObject::hasOpenGLFramebufferBlit();
#else
    d.description = QStringLiteral("构建未包含 Qt OpenGL");
#endif
    return d.ready;
}

void WaveformGpuRenderer::warmUp(const QSize &size, double dpr)
{
    if (size.isEmpty() || !(dpr > 0) || !std::isfinite(dpr)) return;
    auto &d = *m_impl;
    if (!initialize()) {
        if (!d.warmed && QGuiApplication::platformName()!=QLatin1String("offscreen"))
            qInfo().noquote()<<QStringLiteral("波形硬件绘制未启用：")+d.description;
        d.warmed = true;
        return;
    }
#if defined(VELIX_HAS_OPENGL)
    if (d.frame && d.frame->size() == size && d.warmed) return;
#endif
    d.warmed = true;
    // 真正的首帧还有密集 drawLines、陡峭线段、透明混合和绘图区裁切，
    // 只画一条短线无法预先准备这些批量顶点 / 裁切路径。
    const QSizeF logical = QSizeF(size) / dpr;
    const QRectF clip = QRectF(QPointF(0,0), logical).adjusted(2,2,-2,-2);
    if (clip.isEmpty()) return;
    const int count = int(qBound(qint64(512), qint64(size.width()) * 4, qint64(32768)));
    const double dx = logical.width() / count;
    const auto palette = QGuiApplication::palette();
    QVector<Stroke> strokes(3);
    strokes[0].color = palette.color(QPalette::WindowText);
    strokes[1].color = palette.color(QPalette::Highlight);
    strokes[2].color = palette.color(QPalette::Link);
    strokes[2].color.setAlphaF(.7);
    for (auto &stroke : strokes) stroke.lines.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double x = i * dx;
        // 细密斜线、近乎竖直的满幅跳变、穿过裁切边界的线段。
        const double a = (i % 32) / 31.0, b = ((i + 1) % 32) / 31.0;
        strokes[0].lines.append(QLineF(x, logical.height() * (.25 + .5*a),
                                      x + dx, logical.height() * (.25 + .5*b)));
        strokes[1].lines.append(QLineF(x, i % 2 ? 3 : logical.height()-3,
                                      x + dx, i % 2 ? logical.height()-3 : 3));
        strokes[2].lines.append(QLineF(x, -4, x + dx, logical.height()+4));
    }
    // 完整清空、描线、MSAA 合成和读回。结果只用于准备驱动，绝不显示到工作台。
    const auto image = render(size, dpr, clip, strokes);
    if (image.isNull()) qInfo().noquote()<<QStringLiteral("波形硬件绘制未启用：")+d.description;
}

QImage WaveformGpuRenderer::render(const QSize &size, double dpr, const QRectF &clip, const QVector<Stroke> &strokes)
{
    m_impl->timings = {};
    if (size.isEmpty() || dpr <= 0 || !initialize()) return {};
    // 超大离屏坐标可能损失 GPU 浮点精度；这些帧保留原来的软件裁切路径。
    for (const auto &stroke : strokes) for (const auto &line : stroke.lines) {
        for (const auto &point : {line.p1(),line.p2()})
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()) || std::abs(point.x())>1e7 || std::abs(point.y())>1e7)
                return {};
    }
#if defined(VELIX_HAS_OPENGL)
    auto &d = *m_impl;
    if (size.width() > d.maxSize || size.height() > d.maxSize) return {};
    QOpenGLContext *previous = QOpenGLContext::currentContext();
    QSurface *previousSurface = previous ? previous->surface() : nullptr;
    QElapsedTimer phase; phase.start();
    if (!d.context.makeCurrent(&d.surface)) return {};
    d.timings.context = phase.nsecsElapsed()/1e6;
    const auto restore = qScopeGuard([&] {
        QElapsedTimer restoreClock; restoreClock.start();
        d.context.doneCurrent();
        if (previous && previousSurface) previous->makeCurrent(previousSurface);
        d.timings.context += restoreClock.nsecsElapsed()/1e6;
    });
    phase.restart();
    if (!d.frame || d.frame->size() != size) {
        ++d.allocations;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        format.setSamples(4);
        d.frame = std::make_unique<QOpenGLFramebufferObject>(size,format);
        QOpenGLFramebufferObjectFormat resolveFormat;
        resolveFormat.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        d.resolved = std::make_unique<QOpenGLFramebufferObject>(size,resolveFormat);
        if (!d.frame->isValid() || !d.resolved->isValid() || d.frame->format().samples()<2) {
            d.frame.reset(); d.resolved.reset(); d.ready = false;
            d.description += QStringLiteral(" · 无可用的多重采样缓冲区");
            return {};
        }
    }
    d.timings.allocation = phase.nsecsElapsed()/1e6;
    phase.restart();
    if (!d.frame->bind()) return {};
    auto *functions = d.context.functions();
    functions->glDisable(GL_SCISSOR_TEST);
    functions->glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    functions->glDepthMask(GL_TRUE);
    functions->glStencilMask(~GLuint(0));
    functions->glClearColor(0,0,0,0);
    functions->glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
    {
        QOpenGLPaintDevice device(size); device.setDevicePixelRatio(dpr);
        QPainter painter(&device);
        if (!painter.isActive()) {
            d.ready=false;
            d.description+=QStringLiteral(" · 无法启动曲线绘图引擎");
            return {};
        }
        painter.setClipRect(clip);
        painter.setRenderHint(QPainter::Antialiasing);
        for (const auto &stroke : strokes) {
            QPen pen(stroke.color,1); pen.setCapStyle(Qt::FlatCap);
            painter.setPen(pen); painter.drawLines(stroke.lines);
        }
    }
    d.timings.drawing = phase.nsecsElapsed()/1e6;
    phase.restart();
    // 保留单采样缓冲区，避免每帧读回时临时分配一张同尺寸 GPU 纹理。
    QOpenGLFramebufferObject::blitFramebuffer(d.resolved.get(),d.frame.get(),GL_COLOR_BUFFER_BIT,GL_NEAREST);
    d.timings.resolve = phase.nsecsElapsed()/1e6;
    phase.restart();
    QImage image = d.resolved->toImage();
    d.timings.readback = phase.nsecsElapsed()/1e6;
    image.setDevicePixelRatio(dpr);
    d.frame->release();
    return image;
#else
    Q_UNUSED(clip); Q_UNUSED(strokes);
    return {};
#endif
}
