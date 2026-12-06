#pragma once

#include <QColor>
#include <QImage>
#include <QRectF>
#include <QRhiWidget>

#include <functional>
#include <memory>

class ColumnRaster;
class QRhiBuffer;
class QRhiGraphicsPipeline;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;
class QRhiRenderPassDescriptor;
class QShader;

// 示波器的显卡绘制层：盖在 WaveformView 上面，大小跟它一样，鼠标事件穿过去给 WaveformView。
//
// CPU 画全部内容时，窗口放大后每帧要逐像素混合一整张曲线图、再把底下的控件和窗口背景重画一遍、
// 整块交给系统，面积翻几倍耗时就翻几倍(Retina 屏上还要乘 4)。这里改成三张贴图由显卡叠起来：
//   底层  网格、刻度、参考波形(CPU 用 QPainter 画到图片上)
//   曲线  ColumnRaster 的画布：每帧只上传新画的几列，纵轴滑动时的拉伸、淡入也交给显卡
//   上层  纵轴数字、提示、游标、测量表、鼠标十字线
// 控件区域由显卡合成，底下的控件和窗口背景不用每帧重画。
//
// 每帧要画时 WaveformView 调 update()；render() 里回调 WaveformView 画好两张图片、说明曲线贴在哪里。
// 显卡初始化不了(没有可用的图形接口)时发 renderFailed，WaveformView 收到后删掉这一层改回 CPU 画
class WaveformGpuLayer : public QRhiWidget
{
public:
    struct Frame
    {
        const QImage *under = nullptr;   // 底层(预乘透明度，物理像素，跟控件一样大)
        const QImage *over = nullptr;    // 上层
        ColumnRaster *traces = nullptr;  // 曲线画布；空的就是这一帧不画曲线
        QRectF traceRect;                // 曲线画布看得见的那段贴到哪里(逻辑像素，纵向已按纵轴滑动拉伸)
        QRectF traceClip;                // 曲线只画在这块里面(绘图区，逻辑像素)
        double traceOpacity = 1.0;
        QColor background;               // 底色(透明就是透出底下的控件)
    };
    using FrameSource = std::function<Frame(QSize pixels)>;  // pixels：画面多大(物理像素)

    explicit WaveformGpuLayer(QWidget *parent, FrameSource source);
    ~WaveformGpuLayer() override;

    // 这次启动要不要用：环境变量 VELIX_WAVEFORM_GPU=1 / 0 强制开 / 关，不然按「设置」里的开关
    // (Smoothing::waveformGpu，默认只在 macOS 上开)。没有窗口系统(单元测试用的 offscreen)时不开。
    // 第一次调时定下来，这次运行中途改设置不变(窗口用不用显卡合成在启动时就定了)
    static bool wanted();

protected:
    void initialize(QRhiCommandBuffer *cb) override;
    void render(QRhiCommandBuffer *cb) override;
    void releaseResources() override;

private:
    struct Quad;
    void uploadImage(QRhiResourceUpdateBatch *batch, Quad &quad, const QImage &image, const QRect &dirty);
    void setQuad(QRhiResourceUpdateBatch *batch, Quad &quad, const QRectF &rect, const QRectF &uv, double opacity);
    void setupPipeline(QRhiGraphicsPipeline *pipeline, const QShader &fragment, QRhiShaderResourceBindings *bindings,
                       QRhiRenderPassDescriptor *pass);

    FrameSource m_source;
    struct Resources;
    std::unique_ptr<Resources> m_res;
};
