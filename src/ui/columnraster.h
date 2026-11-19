#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>

#include <vector>

// 按列填像素画波形，示波器的画法。
//
// 波形的横坐标只增不减，一条连续的折线在一个像素列里扫过的一定是一整段竖直区间(从最低点到最高点)。
// 所以不用描线：每列算出这段区间，上下各加半个线宽，中间整格涂满，两头按覆盖比例半透明(相当于抗锯齿)。
// 数据剧烈跳变时，降采样后几乎每列都是一条从底到顶的竖线，QPainter 抗锯齿描线的耗时跟覆盖的像素数成正比，
// 一个通道要几十毫秒；按列填只是逐行写内存，快一个数量级，纵轴每帧都变、整屏重画也不卡。
class ColumnRaster
{
public:
    // 画到 size(物理像素)的透明画布上，尺寸变了才重新分配。dpr：画布贴到窗口上时一个逻辑像素几个物理像素
    void begin(const QSize &size, qreal dpr);

    // 画一条折线。坐标是物理像素，横坐标从左到右；纵坐标是 NaN 的点断线(前后不连)。
    // 画布外的部分裁掉。lineWidth：线宽(物理像素)，Retina 上 1 个逻辑像素 = 2
    void drawPolyline(const std::vector<QPointF> &points, const QColor &color, double lineWidth);

    // 画好的图
    const QImage &image() const { return m_image; }
    // 画了东西的几块地方。画布按 kStripWidth 列分成竖条，每条只算曲线经过的那几行，相邻差不多高的竖条并成一块。
    // 合成到窗口时只贴这几块：平滑的细曲线只占画布很小一部分，整张透明画布贴上去要多混合好几倍的像素
    std::vector<QRect> paintedRects() const;
    QRect paintedBounds() const;  // 上面几块合起来的范围(测试用)

    static constexpr int kStripWidth = 32;

private:
    void markColumn(int column, double low, double high);
    void fillColumns(const QColor &color, double lineWidth);

    QImage m_image;
    // 每个竖条这次画了哪几行(top > bottom 表示没画)：合成时只贴这几行，下次 begin 只清这几行
    std::vector<int> m_stripTop;
    std::vector<int> m_stripBottom;
    // 一条折线在每列扫过的最低、最高纵坐标(画一条线时用，画完清掉)
    std::vector<double> m_low;
    std::vector<double> m_high;
    int m_firstColumn = 0;
    int m_lastColumn = -1;
    // 填像素时用(按需要的列数临时分配)：每列加上线宽后的上下范围、要写的行、整格涂满的行
    std::vector<double> m_spanTop;
    std::vector<double> m_spanBottom;
    std::vector<int> m_rowFirst;
    std::vector<int> m_rowLast;
    std::vector<int> m_fullFirst;
    std::vector<int> m_fullLast;
    std::vector<int> m_edgeTop;
    std::vector<int> m_edgeBottom;
    std::vector<uint> m_edgeTopAlpha;
    std::vector<uint> m_edgeBottomAlpha;
    std::vector<int> m_sideFirst;
    std::vector<int> m_sideLast;
};
