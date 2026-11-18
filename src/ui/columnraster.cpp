#include "ui/columnraster.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// 把 color 按 coverage(0 ~ 1)叠到一个像素上(预乘透明度的 ARGB，跟 QImage::Format_ARGB32_Premultiplied 一样)
inline QRgb blend(QRgb destination, const QColor &color, double coverage)
{
    const double alpha = color.alphaF() * coverage;
    const double keep = 1.0 - alpha;
    auto mix = [&](int source, int target) { return int(std::lround(source * alpha + target * keep)); };
    return qRgba(mix(color.red(), qRed(destination)), mix(color.green(), qGreen(destination)),
                 mix(color.blue(), qBlue(destination)), mix(255, qAlpha(destination)));
}

} // namespace

void ColumnRaster::begin(const QSize &size, qreal dpr)
{
    if (m_image.size() != size) {
        m_image = QImage(size, QImage::Format_ARGB32_Premultiplied);
        m_image.fill(Qt::transparent);
        m_low.assign(size_t(qMax(0, size.width())), kInf);
        m_high.assign(size_t(qMax(0, size.width())), -kInf);
    } else if (m_bottom >= m_top) {
        // 上次只画了这几行，只清这几行(各行在内存里是连着的，一次清完)
        std::memset(m_image.scanLine(m_top), 0, size_t(m_image.bytesPerLine()) * size_t(m_bottom - m_top + 1));
    }
    m_image.setDevicePixelRatio(dpr);
    m_top = m_image.height();
    m_bottom = -1;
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

    // 先算出每列上下各加半个线宽、裁到画布里的范围(top >= bottom 表示这列没东西)
    const int from = std::max(0, m_firstColumn - 1);
    const int to = std::min(width - 1, m_lastColumn + 1);
    m_spanTop.assign(size_t(to - from + 3), 0.0);
    m_spanBottom.assign(m_spanTop.size(), 0.0);
    auto spanTop = [&](int c) { return m_spanTop[size_t(c - from + 1)]; };
    auto spanBottom = [&](int c) { return m_spanBottom[size_t(c - from + 1)]; };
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

    // 第 y 行被 [top, bottom) 盖住多少：中间的格子 1，两头按小数部分
    auto cover = [](int y, double top, double bottom) {
        return std::max(0.0, std::min(double(y + 1), bottom) - std::max(double(y), top));
    };
    for (int c = from; c <= to; ++c) {
        const double top = spanTop(c), bottom = spanBottom(c);
        double unionTop = top < bottom ? top : kInf;
        double unionBottom = top < bottom ? bottom : -kInf;
        if (side > 0.0) {
            for (int n : {c - 1, c + 1}) {
                if (spanTop(n) < spanBottom(n)) {
                    unionTop = std::min(unionTop, spanTop(n));
                    unionBottom = std::max(unionBottom, spanBottom(n));
                }
            }
        }
        if (!(unionTop < unionBottom))
            continue;
        const int firstRow = int(std::floor(unionTop));
        const int lastRow = std::min(height - 1, int(std::ceil(unionBottom)) - 1);
        m_top = std::min(m_top, firstRow);
        m_bottom = std::max(m_bottom, lastRow);
        // 自己这列整格盖满的几行：直接涂，不用逐格算(数据跳变大时这一段很长，写内存要快)
        const int fullFrom = top < bottom ? int(std::ceil(top)) : 0;
        const int fullTo = top < bottom ? int(std::floor(bottom)) - 1 : -1;
        QRgb *pixel = bits + c + stride * firstRow;
        for (int y = firstRow; y <= lastRow; ++y, pixel += stride) {
            if (y >= fullFrom && y <= fullTo && opaque) {
                *pixel = solid;
                continue;
            }
            double coverage = top < bottom ? cover(y, top, bottom) : 0.0;
            if (coverage < 1.0 && side > 0.0) {
                coverage = std::max({coverage, side * cover(y, spanTop(c - 1), spanBottom(c - 1)),
                                     side * cover(y, spanTop(c + 1), spanBottom(c + 1))});
            }
            if (coverage >= 0.999 && opaque)
                *pixel = solid;
            else if (coverage > 0.0)
                *pixel = blend(*pixel, color, std::min(1.0, coverage));
        }
    }
    m_firstColumn = width;
    m_lastColumn = -1;
}
