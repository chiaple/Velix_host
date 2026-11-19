#include "ui/columnraster.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// 预乘透明度的 ARGB 像素(跟 QImage::Format_ARGB32_Premultiplied 一样)四个通道同时乘 a / 255。
// 跟 Qt 自己混合像素用的整数算法一样：红蓝、透明度绿两组各占 16 位，一次乘法算两个通道，不用浮点
inline QRgb byteMul(QRgb x, uint a)
{
    uint t = (x & 0xff00ff) * a;
    t = (t + ((t >> 8) & 0xff00ff) + 0x800080) >> 8;
    t &= 0xff00ff;
    x = ((x >> 8) & 0xff00ff) * a;
    x = x + ((x >> 8) & 0xff00ff) + 0x800080;
    x &= 0xff00ff00;
    return x | t;
}

// 把颜色 solid(预乘过的)按覆盖 a(0 ~ 255)叠到一个像素上：结果 = 颜色 × 覆盖 + 底下 × (1 - 颜色的透明度 × 覆盖)
inline QRgb blendAlpha(QRgb destination, QRgb solid, uint a)
{
    const QRgb source = byteMul(solid, a);
    return source + byteMul(destination, 255 - qAlpha(source));
}

} // namespace

void ColumnRaster::begin(const QSize &size, qreal dpr)
{
    const size_t strips = size_t(qMax(0, (size.width() + kStripWidth - 1) / kStripWidth));
    if (m_image.size() != size) {
        m_image = QImage(size, QImage::Format_ARGB32_Premultiplied);
        m_image.fill(Qt::transparent);
        m_low.assign(size_t(qMax(0, size.width())), kInf);
        m_high.assign(size_t(qMax(0, size.width())), -kInf);
    } else {
        // 上次每个竖条只画了这几行，只清这几行
        for (size_t i = 0; i < m_stripTop.size(); ++i) {
            const int x = int(i) * kStripWidth;
            const size_t bytes = size_t(std::min(kStripWidth, m_image.width() - x)) * sizeof(QRgb);
            for (int y = m_stripTop[i]; y <= m_stripBottom[i]; ++y)
                std::memset(m_image.scanLine(y) + size_t(x) * sizeof(QRgb), 0, bytes);
        }
    }
    m_image.setDevicePixelRatio(dpr);
    m_stripTop.assign(strips, size.height());
    m_stripBottom.assign(strips, -1);
    m_firstColumn = m_image.width();
    m_lastColumn = -1;
}

void ColumnRaster::markColumn(int column, double low, double high)
{
    double &l = m_low[size_t(column)];
    double &h = m_high[size_t(column)];
    l = std::min(l, low);
    h = std::max(h, high);
    m_firstColumn = std::min(m_firstColumn, column);
    m_lastColumn = std::max(m_lastColumn, column);
}

void ColumnRaster::drawPolyline(const std::vector<QPointF> &points, const QColor &color, double lineWidth)
{
    const int width = m_image.width();
    if (width <= 0 || m_image.height() <= 0)
        return;

    QPointF previous;
    bool connected = false;
    for (const QPointF &point : points) {
        if (!std::isfinite(point.x()) || !std::isfinite(point.y())) {
            connected = false;  // NaN：断线
            continue;
        }
        // 点本身落在哪一列(前后都断线的孤立点也要画出来)
        const double column = std::floor(point.x());
        if (column >= 0 && column < width)
            markColumn(int(column), point.y(), point.y());

        if (connected) {
            QPointF a = previous, b = point;
            if (b.x() < a.x())
                std::swap(a, b);
            if (b.x() >= 0 && a.x() < width) {
                const int first = int(std::max(0.0, std::floor(a.x())));
                const int last = int(std::min(double(width - 1), std::floor(b.x())));
                const double dx = b.x() - a.x();
                const double slope = dx > 0 ? (b.y() - a.y()) / dx : 0.0;
                for (int c = first; c <= last; ++c) {
                    // 这条线段在第 c 列里的那一截：两头的纵坐标
                    double y1 = a.y(), y2 = b.y();
                    if (dx > 0) {
                        y1 = a.y() + (std::max(a.x(), double(c)) - a.x()) * slope;
                        y2 = a.y() + (std::min(b.x(), double(c + 1)) - a.x()) * slope;
                    }
                    markColumn(c, std::min(y1, y2), std::max(y1, y2));
                }
            }
        }
        previous = point;
        connected = true;
    }
    fillColumns(color, lineWidth);
}

void ColumnRaster::fillColumns(const QColor &color, double lineWidth)
{
    if (m_firstColumn > m_lastColumn)
        return;
    const int width = m_image.width();
    const int height = m_image.height();
    const double half = lineWidth / 2.0;
    // 线有粗细，竖着的那一截也要左右各宽出半个线宽：线宽 2(Retina)时左右相邻两列各盖住一半。
    // 只算紧挨着的两列，线宽再大也够用(一般是 1 ~ 2 个物理像素)
    const double side = std::clamp(half - 0.5, 0.0, 1.0);
    const QRgb solid = qPremultiply(color.rgba());
    const bool opaque = color.alpha() == 255;
    QRgb *bits = reinterpret_cast<QRgb *>(m_image.bits());
    const qsizetype stride = m_image.bytesPerLine() / qsizetype(sizeof(QRgb));  // 一行多少个像素

    // 1. 每列加上线宽、裁到画布里的范围 [top, bottom)，top >= bottom 表示这列没东西。
    //    下标比列号多 1，左右各留一个空位，取相邻列时不用判断越界
    const int from = std::max(0, m_firstColumn - 1);
    const int to = std::min(width - 1, m_lastColumn + 1);
    const size_t count = size_t(to - from + 3);
    m_spanTop.assign(count, 0.0);
    m_spanBottom.assign(count, 0.0);
    for (int c = m_firstColumn; c <= m_lastColumn; ++c) {
        double &low = m_low[size_t(c)];
        double &high = m_high[size_t(c)];
        if (low <= high) {
            // 纵坐标往下增大：low 是这列最上面，high 是最下面
            m_spanTop[size_t(c - from + 1)] = std::max(0.0, low - half);
            m_spanBottom[size_t(c - from + 1)] = std::min(double(height), high + half);
        }
        low = kInf;
        high = -kInf;
    }

    // 2. 每列要写哪几行、每行盖住多少，先换成整数算好，逐个像素时只做整数比较：
    //    自己整格盖满的几行(直接涂)、自己最上和最下那一格(按小数部分)、左右相邻列盖到的几行(盖住 side)
    m_rowFirst.assign(count, 0);
    m_rowLast.assign(count, -1);
    m_fullFirst.assign(count, 0);
    m_fullLast.assign(count, -1);
    m_edgeTop.assign(count, -1);
    m_edgeBottom.assign(count, -1);
    m_edgeTopAlpha.assign(count, 0);
    m_edgeBottomAlpha.assign(count, 0);
    m_sideFirst.assign(count, 0);
    m_sideLast.assign(count, -1);
    const uint sideAlpha = uint(side * 255.0 + 0.5);
    auto alpha = [](double coverage) { return uint(std::clamp(coverage, 0.0, 1.0) * 255.0 + 0.5); };
    for (int c = from; c <= to; ++c) {
        const size_t i = size_t(c - from + 1);
        int first = height, last = -1;
        const double top = m_spanTop[i], bottom = m_spanBottom[i];
        if (top < bottom) {
            const int topRow = int(std::floor(top));
            const int bottomRow = std::min(height - 1, int(std::ceil(bottom)) - 1);
            first = topRow;
            last = bottomRow;
            if (topRow == bottomRow) {
                m_edgeTop[i] = topRow;
                m_edgeTopAlpha[i] = alpha(bottom - top);  // 整段落在一格里
            } else {
                m_edgeTop[i] = topRow;
                m_edgeTopAlpha[i] = alpha(double(topRow + 1) - top);
                m_edgeBottom[i] = bottomRow;
                m_edgeBottomAlpha[i] = alpha(bottom - double(bottomRow));
                m_fullFirst[i] = topRow + 1;
                m_fullLast[i] = bottomRow - 1;
            }
        }
        if (sideAlpha > 0) {
            // 相邻列盖到的行(两头不足一格的也按 side 算，差别看不出来)
            int sideFirst = height, sideLast = -1;
            for (size_t n : {i - 1, i + 1}) {
                if (m_spanTop[n] < m_spanBottom[n]) {
                    sideFirst = std::min(sideFirst, int(std::floor(m_spanTop[n])));
                    sideLast = std::max(sideLast, std::min(height - 1, int(std::ceil(m_spanBottom[n])) - 1));
                }
            }
            m_sideFirst[i] = sideFirst;
            m_sideLast[i] = sideLast;
            first = std::min(first, sideFirst);
            last = std::max(last, sideLast);
        }
        m_rowFirst[i] = first;
        m_rowLast[i] = last;
    }

    // 3. 一列一列按段写：整格涂满的一段、左右相邻列盖到(自己没盖到)的上下两段、自己最上最下两格。
    //    每段在一个循环里连续写，不用逐个像素判断(数据是噪声时相邻像素情况各不相同，逐个判断很慢)。
    //    相邻的列在内存里挨着，一列写完下一列还在缓存里
    auto paintRows = [&](QRgb *column, int firstRow, int lastRow, uint a) {
        QRgb *pixel = column + stride * firstRow;
        if (a >= 255 && opaque) {
            for (int y = firstRow; y <= lastRow; ++y, pixel += stride)
                *pixel = solid;
        } else if (a > 0) {
            for (int y = firstRow; y <= lastRow; ++y, pixel += stride)
                *pixel = blendAlpha(*pixel, solid, a);
        }
    };
    for (int c = from; c <= to; ++c) {
        const size_t i = size_t(c - from + 1);
        if (m_rowFirst[i] > m_rowLast[i])
            continue;
        const size_t strip = size_t(c / kStripWidth);
        m_stripTop[strip] = std::min(m_stripTop[strip], m_rowFirst[i]);
        m_stripBottom[strip] = std::max(m_stripBottom[strip], m_rowLast[i]);
        QRgb *column = bits + c;
        const bool own = m_edgeTop[i] >= 0;
        // 自己没盖到的行里，相邻列盖到的部分：自己范围的上面一段、下面一段(自己整列没东西时就是整段)
        if (m_sideFirst[i] <= m_sideLast[i]) {
            const int ownFirst = own ? m_edgeTop[i] : height;
            const int ownLast = own ? std::max(m_edgeTop[i], m_edgeBottom[i]) : height - 1;
            paintRows(column, m_sideFirst[i], std::min(m_sideLast[i], ownFirst - 1), sideAlpha);
            paintRows(column, std::max(m_sideFirst[i], ownLast + 1), m_sideLast[i], sideAlpha);
        }
        if (!own)
            continue;
        paintRows(column, m_fullFirst[i], m_fullLast[i], 255);
        // 最上、最下那一格：自己盖住的小数部分，跟相邻列盖到的比，取大的
        auto edge = [&](int y, uint a) {
            if (y < 0)
                return;
            if (y >= m_sideFirst[i] && y <= m_sideLast[i])
                a = std::max(a, sideAlpha);
            paintRows(column, y, y, a);
        };
        edge(m_edgeTop[i], m_edgeTopAlpha[i]);
        if (m_edgeBottom[i] != m_edgeTop[i])
            edge(m_edgeBottom[i], m_edgeBottomAlpha[i]);
    }
    m_firstColumn = width;
    m_lastColumn = -1;
}

std::vector<QRect> ColumnRaster::paintedRects() const
{
    std::vector<QRect> rects;
    for (size_t i = 0; i < m_stripTop.size(); ++i) {
        if (m_stripTop[i] > m_stripBottom[i])
            continue;
        const int x = int(i) * kStripWidth;
        const QRect strip(x, m_stripTop[i], std::min(kStripWidth, m_image.width() - x), m_stripBottom[i] - m_stripTop[i] + 1);
        // 跟前一块挨着、合起来也没多出太多空白(多贴的面积不到 1/4)：并成一块，少调几次合成
        if (!rects.empty() && rects.back().right() + 1 == x) {
            const QRect merged = rects.back().united(strip);
            const qint64 separate = qint64(rects.back().width()) * rects.back().height() + qint64(strip.width()) * strip.height();
            if (qint64(merged.width()) * merged.height() * 4 <= separate * 5) {
                rects.back() = merged;
                continue;
            }
        }
        rects.push_back(strip);
    }
    return rects;
}

QRect ColumnRaster::paintedBounds() const
{
    QRect bounds;
    for (const QRect &rect : paintedRects())
        bounds = bounds.united(rect);
    return bounds;
}
