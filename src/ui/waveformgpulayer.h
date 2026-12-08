#pragma once

#include <QColor>
#include <QImage>
#include <QRectF>
#include <QRhiWidget>

#include <functional>
#include <memory>
#include <vector>

class ColumnRaster;
class CurveSpanBuffer;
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
// 显卡合成管线（单通道渲染到 scene 离屏纹理再 resolve 到控件）：
//   1. 网格与坐标框：GPU 批次矩形单次 draw call（无需 CPU 画底图）
//   2. 底层（X 轴标签条 / 可选参考波形）：按需局部画入 QImage 并按 changed 标志上传
//   3. 曲线：首选 CurveSpanBuffer(RGBA32F 跨度增量上传) + 4x 子采样着色器直接算屏幕像素覆盖，
//      纵轴伸缩不变模糊也不重传历史列；若设备不支持 RGBA32F 或通道数 > 32 则自动回退 ColumnRaster
//   4. 上层（Y 轴数字、游标、触发线、测量面板、鼠标十字线）：键缓存 + 脏矩形增量上传
class WaveformGpuLayer : public QRhiWidget
{
public:
    struct GridRect
    {
        QRectF rect;  // 逻辑像素
        QColor color;
    };

    struct Frame
    {
        const QImage *under = nullptr;   // 底层（预乘透明度，物理像素）
        QRectF underRect;                // 底层贴图目标逻辑坐标；空则铺满整块控件
        bool underChanged = true;        // false 时复用 GPU 已有底层纹理
        const QImage *over = nullptr;    // 上层（预乘透明度，物理像素）
        QRect overDirty;                 // 非空且 overChanged=true 时仅上传该脏区域
        bool overChanged = true;         // false 时复用 GPU 已有上层纹理
        bool showOver = true;            // 是否需要绘制上层
        const std::vector<GridRect> *gridRects = nullptr;  // 逻辑像素矩形列表

        // 曲线方案 A：GPU 解析 4x 子采样着色器
        CurveSpanBuffer *curveSpans = nullptr;
        const std::vector<QColor> *curveColors = nullptr;
        double curveYLow = 0.0;
        double curveYHigh = 1.0;
        double curveLineWidth = 1.0;  // 物理像素

        // 曲线方案 B：回退 ColumnRaster 贴图
        ColumnRaster *traces = nullptr;  // 曲线画布；空且无 curveSpans 时不画曲线
        QRectF traceRect;                // 逻辑像素
        QRectF traceClip;                // 逻辑像素
        double traceOpacity = 1.0;
        QColor background;               // 底色(透明就是透出底下的控件)
    };
    using FrameSource = std::function<Frame(QSize pixels)>;  // pixels：画面多大(物理像素)

    explicit WaveformGpuLayer(QWidget *parent, FrameSource source);
    ~WaveformGpuLayer() override;

    bool supportsCurveShader() const;

    // 这次启动要不要用：环境变量 VELIX_WAVEFORM_GPU=1 / 0 强制开 / 关，不然按「设置」里的开关
    // (Smoothing::waveformGpu，默认关)。没有窗口系统(单元测试用的 offscreen)时不开。
    // 第一次调时定下来，这次运行中途改设置不变(窗口用不用显卡合成在启动时就定了)
    static bool wanted();

protected:
    void initialize(QRhiCommandBuffer *cb) override;
    void render(QRhiCommandBuffer *cb) override;
    void releaseResources() override;

private:
    struct Quad;
    void uploadImage(QRhiResourceUpdateBatch *batch, Quad &quad, const QImage &image, const QRect &dirty);
    void uploadCurveSpans(QRhiResourceUpdateBatch *batch, CurveSpanBuffer &spans);
    void setQuad(QRhiResourceUpdateBatch *batch, Quad &quad, const QRectF &rect, const QRectF &uv, double opacity);
    void setCurveUniforms(QRhiResourceUpdateBatch *batch, const QRectF &rect, const CurveSpanBuffer &spans,
                          const std::vector<QColor> &colors, double yLow, double yHigh, double lineWidth,
                          double opacity);
    void setupPipeline(QRhiGraphicsPipeline *pipeline, const QShader &vertex, const QShader &fragment,
                       QRhiShaderResourceBindings *bindings, QRhiRenderPassDescriptor *pass,
                       bool triangles = false, int vertexStride = 2 * sizeof(float), bool withColorAttr = false);

    FrameSource m_source;
    struct Resources;
    std::unique_ptr<Resources> m_res;
};
