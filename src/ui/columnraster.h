#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QRect>

#include <vector>

// 按列填像素画波形，示波器的画法。
//
// 波形的横坐标只增不减，一条连续的折线在一个像素列里扫过的一定是一整段竖直区间(从最低点到最高点)。
// 所以不用描线：每列算出这段区间，上下各加半个线宽，中间整格涂满，两头按覆盖比例半透明(相当于抗锯齿)。
// 左右方向的抗锯齿：每列再细分成 kSubsamples 个子列分别算，一个像素的覆盖是它几个子列的平均。
// 数据剧烈跳变时，降采样后几乎每列都是一条从底到顶的竖线，QPainter 抗锯齿描线的耗时跟覆盖的像素数成正比，
// 一个通道要几十毫秒；按列填只是逐行写内存，快一个数量级，纵轴每帧都变、整屏重画也不卡。
class ColumnRaster
{
public:
    // 画到 size(物理像素)的透明画布上，尺寸变了才重新分配。dpr：画布贴到窗口上时一个逻辑像素几个物理像素
    void begin(const QSize &size, qreal dpr);

    // 实时滚动时接着上一帧画：上一帧的图整体左移 shift 列，只清掉并重画第 redrawFrom 列往右的部分
    // (新进来的数据，加上旧图最右边还没收全的那几列)。左边的列跟上一帧画的是同样的数据，原样留着。
    // 画布比看得见的宽一半：左移只是把「看得见的从画布第几列开始」往右挪，挪到头了才把看得见的那段搬回最左边，
    // 不用每帧把整张图在内存里挪一遍(那一步原来占了画波形三成的时间)。
    // 跟 begin 一样要先调它，再对每个通道 drawPolyline(传完整的折线，左边的部分会跳过)。
    // 画布尺寸、dpr 变了，或者移的列数不合理时返回 false，什么都不做，调用的人改用 begin 整个重画
    bool beginScrolled(const QSize &size, qreal dpr, int shift, int redrawFrom);

    // 画一条折线。坐标是物理像素，横坐标从左到右；纵坐标是 NaN 的点断线(前后不连)。
    // 画布外的部分裁掉。lineWidth：线宽(物理像素)，Retina 上 1 个逻辑像素 = 2
    void drawPolyline(const std::vector<QPointF> &points, const QColor &color, double lineWidth);

    // 画好的图(看得见的那一段，不拷贝，直接指着画布的内存)
    QImage image() const;
    // 画了东西的几块地方。画布按 kStripWidth 列分成竖条，每条只算曲线经过的那几行，相邻差不多高的竖条并成一块。
    // 合成到窗口时只贴这几块：平滑的细曲线只占画布很小一部分，整张透明画布贴上去要多混合好几倍的像素
    std::vector<QRect> paintedRects() const;
    QRect paintedBounds() const;  // 上面几块合起来的范围(测试用)

    // 显卡绘制用(见 WaveformGpuLayer)：整张画布、看得见的那段从第几列开始，
    // 以及上次取过之后改过的列(画布坐标，整列高)。贴图只上传改过的这几列
    const QImage &storage() const { return m_storage; }
    int offset() const { return m_offset; }
    int width() const { return m_width; }
    QRect takeDirty();

    static constexpr int kStripWidth = 32;
    static constexpr int kTileWidth = 16;  // 16 列 × RGBA = 64 字节，恰好占 1 条缓存行，逐行写避免跨列跳转掉缓存
    // 一个像素列分成几个子列分别算，再按子列盖住的比例混合：陡的线段(数据突变)左右边缘也是平滑的，
    // 不会因为每列画成一根竖条而出现台阶
    static constexpr int kSubsamples = 4;

private:
    void markSub(int sub, double low, double high);
    void fillColumns(const QColor &color, double lineWidth);
    void clearColumns(int from, int to);  // 清掉这几列(看得见的第几列)画过的像素
    void clearPhysical(int from, int to);  // 清掉画布上这几列(按竖条一段一段清)

    QImage m_storage;  // 画布：比看得见的宽一半
    int m_width = 0;   // 看得见的宽度
    int m_offset = 0;  // 看得见的第 0 列在画布的第几列
    // 画布上每列画了哪几行(top > bottom 表示没画)：合成时只贴这几行，下次只清这几行
    std::vector<int> m_colTop;
    std::vector<int> m_colBottom;
    int m_writeFrom = 0;  // 这一帧从第几列开始写(整个重画是 0)
    void markDirty(int from, int to);  // 画布上这几列改过
    int m_dirtyFrom = 0;
    int m_dirtyTo = -1;
    // 一条折线在每个子列扫过的最低、最高纵坐标(画一条线时用，画完清掉)
    std::vector<double> m_low;
    std::vector<double> m_high;
    int m_firstSub = 0;
    int m_lastSub = -1;
    // 横向加粗、纵向加上线宽之后每个子列的上下范围(填像素时临时用)
    std::vector<double> m_spanTop;
    std::vector<double> m_spanBottom;
};

// GPU 曲线渲染用的 1D 跨度环形缓冲：按物理列与子列保存原始信号值域 [low, high]，
// 纵轴缩放和平移留给片元着色器实时计算，纵轴滑动拉伸时无需重算或重传历史列，也保持清晰线宽。
class CurveSpanBuffer
{
public:
    static constexpr int kMaxChannels = 32;
    static constexpr int kSubsamples = ColumnRaster::kSubsamples;
    static constexpr float kEmptyLow = 1.0f;
    static constexpr float kEmptyHigh = -1.0f;

    void begin(int width, int channelCount);
    bool beginScrolled(int width, int channelCount, int shift, int redrawFrom);
    void drawPolyline(int channel, const std::vector<QPointF> &points, double lineWidth);

    int width() const { return m_width; }
    int channelCount() const { return m_channelCount; }
    int storageWidth() const { return m_storageWidth; }
    int storageRows() const { return m_channelCount * 2; }
    int offset() const { return m_offset; }
    int generation() const { return m_generation; }
    const float *data() const { return m_spans.data(); }
    QRect takeDirty();

    // 与 waveformcurve.frag 完全同源的 CPU 参考光栅化，用于单元测试校验像素一致性
    QImage renderCpuReference(int height, qreal dpr, const std::vector<QColor> &colors, double yLow, double yHigh,
                              double lineWidth) const;

private:
    void clearColumns(int from, int to);
    void clearPhysical(int from, int to);
    void markDirty(int from, int to);

    int m_width = 0;
    int m_channelCount = 0;
    int m_storageWidth = 0;
    int m_offset = 0;
    int m_writeFrom = 0;
    int m_dirtyFrom = 0;
    int m_dirtyTo = -1;
    int m_generation = 0;
    std::vector<float> m_spans;  // storageRows × storageWidth × 4 floats (RGBA32F)
    std::vector<double> m_low;
    std::vector<double> m_high;
};
