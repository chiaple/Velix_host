#include "ui/columnraster.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr int kSub = ColumnRaster::kSubsamples;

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

// 一个子列在某一列像素里盖住哪几行：整格盖满的几行，最上、最下那一格各盖住多少(0 ~ 255)
struct SubSpan
{
    bool empty = true;
    int topRow = 0, bottomRow = -1;      // 盖到的第一行、最后一行
    int fullFirst = 0, fullLast = -1;    // 整格盖满的几行
    uint topAlpha = 0, bottomAlpha = 0;  // 最上、最下那一格盖住多少(只有一格时都在 topAlpha)

    uint at(int y) const
    {
        if (y >= fullFirst && y <= fullLast)
            return 255;
        if (y == topRow)
            return topAlpha;
        if (y == bottomRow)
            return bottomAlpha;
        return 0;
    }
};

template <typename MarkSubFn>
void accumulatePolyline(const std::vector<QPointF> &points, int floorSub, int subs, MarkSubFn &&markSub)
{
    QPointF previous;
    bool connected = false;
    for (const QPointF &original : points) {
        if (!std::isfinite(original.x()) || !std::isfinite(original.y())) {
            connected = false;  // NaN：断线
            continue;
        }
        // 横坐标换成子列：一个像素列分成 kSub 个子列
        const QPointF point(original.x() * kSub, original.y());
        // 点本身落在哪个子列(前后都断线的孤立点也要画出来)
        const double sub = std::floor(point.x());
        if (sub >= floorSub && sub < subs)
            markSub(int(sub), point.y(), point.y());

        if (connected) {
            QPointF a = previous, b = point;
            if (b.x() < a.x())
                std::swap(a, b);
            if (b.x() >= floorSub && a.x() < subs) {
                const int first = int(std::max(double(floorSub), std::floor(a.x())));
                const int last = int(std::min(double(subs - 1), std::floor(b.x())));
                const double dx = b.x() - a.x();
                const double slope = dx > 0 ? (b.y() - a.y()) / dx : 0.0;
                for (int s = first; s <= last; ++s) {
                    // 这条线段在第 s 个子列里的那一截：两头的纵坐标
                    double y1 = a.y(), y2 = b.y();
                    if (dx > 0) {
                        y1 = a.y() + (std::max(a.x(), double(s)) - a.x()) * slope;
                        y2 = a.y() + (std::min(b.x(), double(s + 1)) - a.x()) * slope;
                    }
                    markSub(s, std::min(y1, y2), std::max(y1, y2));
                }
            }
        }
        previous = point;
        connected = true;
    }
}

} // namespace

void ColumnRaster::begin(const QSize &size, qreal dpr)
{
    if (m_width != size.width() || m_storage.height() != size.height()) {
        m_width = qMax(0, size.width());
        // 多出来一半宽：左移时只挪起点，挪到头才搬一次(见 beginScrolled)
        const int storage = m_width > 0 ? m_width + qMax(kStripWidth, m_width / 2) : 0;
        m_storage = QImage(QSize(storage, size.height()), QImage::Format_ARGB32_Premultiplied);
        m_storage.fill(Qt::transparent);
        m_offset = 0;
        m_low.assign(size_t(m_width) * kSub, kInf);
        m_high.assign(m_low.size(), -kInf);
        m_colTop.assign(size_t(storage), size.height());
        m_colBottom.assign(m_colTop.size(), -1);
        markDirty(0, storage - 1);
    } else {
        clearColumns(0, m_width - 1);  // 上次画过的地方清掉
    }
    m_storage.setDevicePixelRatio(dpr);
    m_writeFrom = 0;
    markDirty(m_offset, m_offset + m_width - 1);
    m_firstSub = int(m_low.size());
    m_lastSub = -1;
}

QImage ColumnRaster::image() const
{
    if (m_storage.isNull() || m_width <= 0)
        return {};
    QImage view(m_storage.constBits() + size_t(m_offset) * sizeof(QRgb), m_width, m_storage.height(), m_storage.bytesPerLine(),
                m_storage.format());
    view.setDevicePixelRatio(m_storage.devicePixelRatio());
    return view;
}

bool ColumnRaster::beginScrolled(const QSize &size, qreal dpr, int shift, int redrawFrom)
{
    const int width = size.width();
    if (width != m_width || m_storage.height() != size.height() || m_storage.devicePixelRatio() != dpr || shift < 0
        || shift >= width || redrawFrom < 0 || redrawFrom > width - shift)
        return false;
    const int storage = m_storage.width();
    if (shift > 0 && m_offset + shift + width <= storage) {
        m_offset += shift;  // 只挪起点：右边新露出来的列画过什么都记着，下面清的时候按记录清
    } else if (shift > 0) {
        // 挪到头了：把看得见的(左移之后的)那一段搬回画布最左边，其余的清掉
        const int from = m_offset + shift;  // 留下的那段在画布上从这列开始，共 width - shift 列
        const int keep = width - shift;
        int top = m_storage.height(), bottom = -1;
        for (int p = from; p < from + keep; ++p) {
            top = std::min(top, m_colTop[size_t(p)]);
            bottom = std::max(bottom, m_colBottom[size_t(p)]);
        }
        clearPhysical(0, from - 1);           // 左边不要的(搬过来的地方先清干净)
        clearPhysical(from + keep, storage - 1);  // 右边还没露出来的
        for (int y = top; y <= bottom; ++y) {
            QRgb *row = reinterpret_cast<QRgb *>(m_storage.scanLine(y));
            std::memmove(row, row + from, size_t(keep) * sizeof(QRgb));
        }
        // 每列画过哪几行跟着搬；搬完原地还留着旧像素的那几列记成画过(下次清)
        for (int p = 0; p < keep; ++p) {
            m_colTop[size_t(p)] = m_colTop[size_t(p + from)];
            m_colBottom[size_t(p)] = m_colBottom[size_t(p + from)];
        }
        for (int p = keep; p < from + keep; ++p) {
            const bool stale = p >= from;
            m_colTop[size_t(p)] = stale ? top : m_storage.height();
            m_colBottom[size_t(p)] = stale ? bottom : -1;
        }
        m_offset = 0;
    }
    clearColumns(redrawFrom, width - 1);
    m_writeFrom = redrawFrom;
    markDirty(m_offset + redrawFrom, m_offset + width - 1);
    m_firstSub = int(m_low.size());
    m_lastSub = -1;
    return true;
}

void ColumnRaster::clearColumns(int from, int to)
{
    if (from <= to)
        clearPhysical(from + m_offset, to + m_offset);
}

void ColumnRaster::clearPhysical(int from, int to)
{
    from = std::max(0, from);
    to = std::min(m_storage.width() - 1, to);
    markDirty(from, to);
    // 按竖条清：竖条里取画过的最上、最下一行，一行一行清掉竖条那一段(连着的内存)
    for (int x0 = from; x0 <= to; x0 = (x0 / kStripWidth + 1) * kStripWidth) {
        const int x1 = std::min(to, (x0 / kStripWidth + 1) * kStripWidth - 1);
        int top = m_storage.height(), bottom = -1;
        for (int c = x0; c <= x1; ++c) {
            top = std::min(top, m_colTop[size_t(c)]);
            bottom = std::max(bottom, m_colBottom[size_t(c)]);
            m_colTop[size_t(c)] = m_storage.height();
            m_colBottom[size_t(c)] = -1;
        }
        const size_t bytes = size_t(x1 - x0 + 1) * sizeof(QRgb);
        for (int y = top; y <= bottom; ++y)
            std::memset(m_storage.scanLine(y) + size_t(x0) * sizeof(QRgb), 0, bytes);
    }
}

void ColumnRaster::markDirty(int from, int to)
{
    if (from > to)
        return;
    if (m_dirtyFrom > m_dirtyTo) {
        m_dirtyFrom = from;
        m_dirtyTo = to;
    } else {
        m_dirtyFrom = std::min(m_dirtyFrom, from);
        m_dirtyTo = std::max(m_dirtyTo, to);
    }
}

QRect ColumnRaster::takeDirty()
{
    const int from = std::max(0, m_dirtyFrom);
    const int to = std::min(m_storage.width() - 1, m_dirtyTo);
    m_dirtyFrom = 0;
    m_dirtyTo = -1;
    if (from > to || m_storage.isNull())
        return {};
    return QRect(from, 0, to - from + 1, m_storage.height());
}

void ColumnRaster::markSub(int sub, double low, double high)
{
    double &l = m_low[size_t(sub)];
    double &h = m_high[size_t(sub)];
    l = std::min(l, low);
    h = std::max(h, high);
    m_firstSub = std::min(m_firstSub, sub);
    m_lastSub = std::max(m_lastSub, sub);
}

void ColumnRaster::drawPolyline(const std::vector<QPointF> &points, const QColor &color, double lineWidth)
{
    const int subs = int(m_low.size());
    if (subs <= 0 || m_storage.height() <= 0)
        return;
    // 接着上一帧画时，只要写的那几列和它左边线宽能影响到的子列，再往左的不用算
    const int floorSub = std::max(0, (m_writeFrom - 1) * kSub - int(std::ceil(lineWidth * kSub)) - kSub);
    accumulatePolyline(points, floorSub, subs, [this](int sub, double low, double high) {
        markSub(sub, low, high);
    });
    fillColumns(color, lineWidth);
}

void ColumnRaster::fillColumns(const QColor &color, double lineWidth)
{
    if (m_firstSub > m_lastSub)
        return;
    const int subs = int(m_low.size());
    const int height = m_storage.height();
    const double half = lineWidth / 2.0;
    // 线有粗细：每个子列的范围再并上左右 radius 个子列的(横向加粗)，上下各加半个线宽(纵向加粗)。
    // 子列宽 1 / kSub 像素，加粗后线宽约 (2 × radius + 1) / kSub 像素
    const int radius = std::max(0, int(std::ceil((lineWidth * kSub - 1.0) / 2.0)));
    const QRgb solid = qPremultiply(color.rgba());
    const bool opaque = color.alpha() == 255;
    QRgb *bits = reinterpret_cast<QRgb *>(m_storage.bits()) + m_offset;  // 看得见的第 0 列
    const qsizetype stride = m_storage.bytesPerLine() / qsizetype(sizeof(QRgb));  // 一行多少个像素

    // 1. 横向加粗后每个子列的上下范围(上面小、下面大)，再上下各加半个线宽、裁到画布里
    const int from = std::max(0, m_firstSub - radius);
    const int to = std::min(subs - 1, m_lastSub + radius);
    m_spanTop.assign(size_t(to - from + 1), 0.0);
    m_spanBottom.assign(m_spanTop.size(), 0.0);
    for (int s = from; s <= to; ++s) {
        double low = kInf, high = -kInf;
        const int left = std::max(m_firstSub, s - radius), right = std::min(m_lastSub, s + radius);
        for (int n = left; n <= right; ++n) {
            low = std::min(low, m_low[size_t(n)]);
            high = std::max(high, m_high[size_t(n)]);
        }
        if (low <= high) {
            m_spanTop[size_t(s - from)] = std::max(0.0, low - half);
            m_spanBottom[size_t(s - from)] = std::min(double(height), high + half);
        }
    }
    for (int s = m_firstSub; s <= m_lastSub; ++s) {
        m_low[size_t(s)] = kInf;
        m_high[size_t(s)] = -kInf;
    }
    m_firstSub = subs;
    m_lastSub = -1;

    auto alpha = [](double coverage) { return uint(std::clamp(coverage, 0.0, 1.0) * 255.0 + 0.5); };

    // 2. 按 kTileWidth(16 列 = 64 字节 / 行)水平分块，块内逐行扫描写入：
    //    既保留按子列算覆盖的抗锯齿与全满直涂语义，又让内存写入始终沿行序落在单一缓存行里
    const int colFirst = std::max(m_writeFrom, from / kSub);
    const int colLast = std::min(m_width - 1, to / kSub);
    for (int tileStart = colFirst; tileStart <= colLast; tileStart += kTileWidth) {
        const int tileCount = std::min(kTileWidth, colLast - tileStart + 1);
        SubSpan tileSpans[kTileWidth][kSub];
        int rowFirst[kTileWidth];
        int rowLast[kTileWidth];
        int solidFirst[kTileWidth];
        int solidLast[kTileWidth];
        int tileRowFirst = height;
        int tileRowLast = -1;

        for (int t = 0; t < tileCount; ++t) {
            const int c = tileStart + t;
            int rf = height, rl = -1;
            int sf = 0, sl = height - 1;
            for (int k = 0; k < kSub; ++k) {
                const int s = c * kSub + k;
                SubSpan &sub = tileSpans[t][k];
                if (s < from || s > to || !(m_spanTop[size_t(s - from)] < m_spanBottom[size_t(s - from)])) {
                    sl = -1;  // 有子列没东西：这一列没有整格盖满的行
                    continue;
                }
                const double top = m_spanTop[size_t(s - from)], bottom = m_spanBottom[size_t(s - from)];
                sub.empty = false;
                sub.topRow = int(std::floor(top));
                sub.bottomRow = std::min(height - 1, int(std::ceil(bottom)) - 1);
                if (sub.topRow == sub.bottomRow) {
                    sub.topAlpha = alpha(bottom - top);  // 整段落在一格里
                    sub.bottomRow = -1;
                } else {
                    sub.topAlpha = alpha(double(sub.topRow + 1) - top);
                    sub.bottomAlpha = alpha(bottom - double(sub.bottomRow));
                    sub.fullFirst = sub.topRow + 1;
                    sub.fullLast = sub.bottomRow - 1;
                }
                rf = std::min(rf, sub.topRow);
                rl = std::max(rl, std::max(sub.topRow, sub.bottomRow));
                sf = std::max(sf, sub.fullFirst);
                sl = std::min(sl, sub.fullLast);
            }
            rowFirst[t] = rf;
            rowLast[t] = rl;
            solidFirst[t] = sf;
            solidLast[t] = sl;
            if (rf <= rl) {
                m_colTop[size_t(c + m_offset)] = std::min(m_colTop[size_t(c + m_offset)], rf);
                m_colBottom[size_t(c + m_offset)] = std::max(m_colBottom[size_t(c + m_offset)], rl);
                tileRowFirst = std::min(tileRowFirst, rf);
                tileRowLast = std::max(tileRowLast, rl);
            }
        }
        if (tileRowFirst > tileRowLast)
            continue;

        auto writePixel = [&](QRgb *pixel, int t, int y) {
            uint a;
            if (y >= solidFirst[t] && y <= solidLast[t]) {
                a = 255;
            } else {
                uint sum = 0;
                for (const SubSpan &sub : tileSpans[t])
                    if (!sub.empty)
                        sum += sub.at(y);
                a = (sum + kSub / 2) / kSub;
            }
            if (a >= 255 && opaque)
                *pixel = solid;
            else if (a > 0)
                *pixel = blendAlpha(*pixel, solid, a);
        };
        // 陡的曲线：这一块里各列画的行互相错开，几列合起来从上到下几乎整个高度，每列自己却只占几十行。
        // 这时按行扫大部分时间在跳过没画的列(窗口越高越慢)，改成每列只扫自己那几行
        qsizetype painted = 0;
        for (int t = 0; t < tileCount; ++t)
            painted += rowFirst[t] <= rowLast[t] ? rowLast[t] - rowFirst[t] + 1 : 0;
        if (painted * 4 < qsizetype(tileRowLast - tileRowFirst + 1) * tileCount) {
            for (int t = 0; t < tileCount; ++t) {
                QRgb *column = bits + tileStart + t;
                for (int y = rowFirst[t]; y <= rowLast[t]; ++y)
                    writePixel(column + qsizetype(y) * stride, t, y);
            }
            continue;
        }

        for (int y = tileRowFirst; y <= tileRowLast; ++y) {
            QRgb *row = bits + qsizetype(y) * stride + tileStart;
            for (int t = 0; t < tileCount; ++t) {
                if (y >= rowFirst[t] && y <= rowLast[t])
                    writePixel(row + t, t, y);
            }
        }
    }
}

std::vector<QRect> ColumnRaster::paintedRects() const
{
    std::vector<QRect> rects;
    for (int x = 0; x < m_width; x += kStripWidth) {
        const int x1 = std::min(m_width, x + kStripWidth);
        int top = m_storage.height(), bottom = -1;
        for (int c = x; c < x1; ++c) {
            top = std::min(top, m_colTop[size_t(c + m_offset)]);
            bottom = std::max(bottom, m_colBottom[size_t(c + m_offset)]);
        }
        if (top > bottom)
            continue;
        const QRect strip(x, top, x1 - x, bottom - top + 1);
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

void CurveSpanBuffer::begin(int width, int channelCount)
{
    const int w = qMax(0, width);
    const int channels = qBound(0, channelCount, kMaxChannels);
    const int storage = w > 0 ? w + qMax(ColumnRaster::kStripWidth, w / 2) : 0;
    if (m_width != w || m_channelCount != channels || m_storageWidth != storage) {
        m_width = w;
        m_channelCount = channels;
        m_storageWidth = storage;
        m_offset = 0;
        m_spans.resize(size_t(storageRows()) * size_t(m_storageWidth) * 4);
        m_low.assign(size_t(m_width) * kSubsamples, kInf);
        m_high.assign(m_low.size(), -kInf);
        clearPhysical(0, m_storageWidth - 1);
    } else {
        clearColumns(0, m_width - 1);
    }
    m_writeFrom = 0;
    markDirty(m_offset, m_offset + m_width - 1);
    ++m_generation;
}

bool CurveSpanBuffer::beginScrolled(int width, int channelCount, int shift, int redrawFrom)
{
    if (width != m_width || channelCount != m_channelCount || m_channelCount <= 0 || m_channelCount > kMaxChannels
        || shift < 0 || shift >= width || redrawFrom < 0 || redrawFrom > width - shift)
        return false;
    if (shift > 0 && m_offset + shift + width <= m_storageWidth) {
        m_offset += shift;
    } else if (shift > 0) {
        const int from = m_offset + shift;
        const int keep = width - shift;
        for (int r = 0; r < storageRows(); ++r) {
            float *row = m_spans.data() + size_t(r) * size_t(m_storageWidth) * 4;
            std::memmove(row, row + size_t(from) * 4, size_t(keep) * 4 * sizeof(float));
        }
        clearPhysical(keep, m_storageWidth - 1);
        m_offset = 0;
        markDirty(0, width - 1);
    }
    clearColumns(redrawFrom, width - 1);
    m_writeFrom = redrawFrom;
    markDirty(m_offset + redrawFrom, m_offset + width - 1);
    ++m_generation;
    return true;
}

void CurveSpanBuffer::clearColumns(int from, int to)
{
    if (from <= to)
        clearPhysical(from + m_offset, to + m_offset);
}

void CurveSpanBuffer::clearPhysical(int from, int to)
{
    from = std::max(0, from);
    to = std::min(m_storageWidth - 1, to);
    markDirty(from, to);
    for (int r = 0; r < storageRows(); ++r) {
        float *row = m_spans.data() + size_t(r) * size_t(m_storageWidth) * 4;
        for (int x = from; x <= to; ++x) {
            float *px = row + size_t(x) * 4;
            px[0] = kEmptyLow;
            px[1] = kEmptyHigh;
            px[2] = kEmptyLow;
            px[3] = kEmptyHigh;
        }
    }
}

void CurveSpanBuffer::markDirty(int from, int to)
{
    if (from > to)
        return;
    if (m_dirtyFrom > m_dirtyTo) {
        m_dirtyFrom = from;
        m_dirtyTo = to;
    } else {
        m_dirtyFrom = std::min(m_dirtyFrom, from);
        m_dirtyTo = std::max(m_dirtyTo, to);
    }
}

QRect CurveSpanBuffer::takeDirty()
{
    const int from = std::max(0, m_dirtyFrom);
    const int to = std::min(m_storageWidth - 1, m_dirtyTo);
    m_dirtyFrom = 0;
    m_dirtyTo = -1;
    if (from > to || m_storageWidth <= 0 || m_channelCount <= 0)
        return {};
    return QRect(from, 0, to - from + 1, storageRows());
}

void CurveSpanBuffer::drawPolyline(int channel, const std::vector<QPointF> &points, double lineWidth)
{
    if (channel < 0 || channel >= m_channelCount || m_width <= 0 || m_storageWidth <= 0)
        return;
    const int subs = m_width * kSubsamples;
    const int radius = std::max(0, int(std::ceil((lineWidth * kSubsamples - 1.0) / 2.0)));
    const int floorSub = std::max(0, (m_writeFrom - 1) * kSubsamples - int(std::ceil(lineWidth * kSubsamples)) - kSubsamples);
    int firstSub = subs;
    int lastSub = -1;
    accumulatePolyline(points, floorSub, subs, [&](int sub, double low, double high) {
        double &l = m_low[size_t(sub)];
        double &h = m_high[size_t(sub)];
        l = std::min(l, low);
        h = std::max(h, high);
        firstSub = std::min(firstSub, sub);
        lastSub = std::max(lastSub, sub);
    });
    if (firstSub > lastSub)
        return;

    const int from = std::max(0, firstSub - radius);
    const int to = std::min(subs - 1, lastSub + radius);
    const int colFirst = std::max(m_writeFrom, from / kSubsamples);
    const int colLast = std::min(m_width - 1, to / kSubsamples);
    float *row0 = m_spans.data() + size_t(channel * 2) * size_t(m_storageWidth) * 4;
    float *row1 = m_spans.data() + size_t(channel * 2 + 1) * size_t(m_storageWidth) * 4;

    for (int c = colFirst; c <= colLast; ++c) {
        const int phys = m_offset + c;
        for (int k = 0; k < kSubsamples; ++k) {
            const int s = c * kSubsamples + k;
            if (s < from || s > to)
                continue;
            double low = kInf, high = -kInf;
            const int left = std::max(firstSub, s - radius);
            const int right = std::min(lastSub, s + radius);
            for (int n = left; n <= right; ++n) {
                low = std::min(low, m_low[size_t(n)]);
                high = std::max(high, m_high[size_t(n)]);
            }
            if (low <= high) {
                float *dst = (k < 2 ? row0 : row1) + size_t(phys) * 4 + size_t((k & 1) * 2);
                if (dst[0] <= dst[1]) {
                    dst[0] = std::min(dst[0], float(low));
                    dst[1] = std::max(dst[1], float(high));
                } else {
                    dst[0] = float(low);
                    dst[1] = float(high);
                }
            }
        }
    }

    for (int s = firstSub; s <= lastSub; ++s) {
        m_low[size_t(s)] = kInf;
        m_high[size_t(s)] = -kInf;
    }
    markDirty(m_offset + colFirst, m_offset + colLast);
}

QImage CurveSpanBuffer::renderCpuReference(int height, qreal dpr, const std::vector<QColor> &colors,
                                           double yLow, double yHigh, double lineWidth) const
{
    if (m_width <= 0 || height <= 0 || m_channelCount <= 0 || !(yHigh > yLow))
        return {};
    QImage image(m_width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(dpr);

    const int count = std::min(m_channelCount, int(colors.size()));
    if (count <= 0)
        return image;
    const float half = float(lineWidth * 0.5);
    const double midD = 0.5 * (yLow + yHigh);
    const float yRef = float(midD);
    const float yScale = float(-double(height) / (yHigh - yLow));
    const float yBias = float(0.5 * double(height) + (double(yRef) - midD) * double(yScale));
    const float fHeight = float(height);

    struct Premul
    {
        float r, g, b, a;
    };
    std::vector<Premul> premul(static_cast<size_t>(count));
    for (int c = 0; c < count; ++c) {
        const float a = float(colors[size_t(c)].alphaF());
        premul[size_t(c)] = {float(colors[size_t(c)].redF()) * a, float(colors[size_t(c)].greenF()) * a,
                             float(colors[size_t(c)].blueF()) * a, a};
    }

    for (int y = 0; y < height; ++y) {
        QRgb *dst = reinterpret_cast<QRgb *>(image.scanLine(y));
        const float py = float(y);
        for (int x = 0; x < m_width; ++x) {
            const int phys = m_offset + x;
            float outR = 0.0f, outG = 0.0f, outB = 0.0f, outA = 0.0f;
            for (int ch = 0; ch < count; ++ch) {
                const float *s01 = m_spans.data() + (size_t(ch * 2) * size_t(m_storageWidth) + size_t(phys)) * 4;
                const float *s23 = m_spans.data() + (size_t(ch * 2 + 1) * size_t(m_storageWidth) + size_t(phys)) * 4;
                const float pairs[8] = {s01[0], s01[1], s01[2], s01[3], s23[0], s23[1], s23[2], s23[3]};
                float cov = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    const float lo = pairs[k * 2];
                    const float hi = pairs[k * 2 + 1];
                    if (lo <= hi) {
                        const float y0 = (lo - yRef) * yScale + yBias;
                        const float y1 = (hi - yRef) * yScale + yBias;
                        const float top = std::max(0.0f, std::min(y0, y1) - half);
                        const float bottom = std::min(fHeight, std::max(y0, y1) + half);
                        if (top < bottom)
                            cov += std::clamp(std::min(bottom, py + 1.0f) - std::max(top, py), 0.0f, 1.0f);
                    }
                }
                const float avg = cov * 0.25f;
                if (avg > 0.0f) {
                    const Premul &p = premul[size_t(ch)];
                    const float sa = p.a * avg;
                    const float inv = 1.0f - sa;
                    outR = p.r * avg + outR * inv;
                    outG = p.g * avg + outG * inv;
                    outB = p.b * avg + outB * inv;
                    outA = sa + outA * inv;
                }
            }
            if (outA > 0.0f) {
                const int a = std::clamp(int(std::lround(outA * 255.0f)), 0, 255);
                const int r = std::clamp(int(std::lround(outR * 255.0f)), 0, 255);
                const int g = std::clamp(int(std::lround(outG * 255.0f)), 0, 255);
                const int b = std::clamp(int(std::lround(outB * 255.0f)), 0, 255);
                dst[x] = qRgba(r, g, b, a);
            }
        }
    }
    return image;
}

