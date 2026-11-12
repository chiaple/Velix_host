#include "analysis/imagecontour.h"
#include <QHash>
#include <cmath>
#include <algorithm>

QVector<QPointF> ImageContour::extract(const QImage &input, int threshold, bool dark, int samples)
{
    if (input.isNull()) return {};
    const QImage reduced = input.width() > 512 || input.height() > 512
        ? input.scaled(512, 512, Qt::KeepAspectRatio, Qt::FastTransformation) : input;
    const QImage image = reduced.convertToFormat(QImage::Format_ARGB32);
    const int w = image.width(), h = image.height(), stride = w + 1;
    QVector<bool> foreground(w * h);
    threshold = qBound(0, threshold, 255);
    for (int y = 0; y < h; ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const int alpha = qAlpha(row[x]);
            const int gray = (qGray(row[x]) * alpha + 255 * (255 - alpha)) / 255;
            foreground[y * w + x] = dark ? gray < threshold : gray >= threshold;
        }
    }
    auto inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && foreground[y * w + x]; };
    struct Edge { int from, to, direction; bool used = false; };
    QVector<Edge> edges;
    QHash<int, QVector<int>> outgoing;
    auto add = [&](int x, int y, int xx, int yy, int direction) {
        const int from = y * stride + x;
        outgoing[from].append(int(edges.size()));
        edges.append({from, yy * stride + xx, direction, false});
    };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        if (!inside(x, y)) continue;
        if (!inside(x, y - 1)) add(x, y, x + 1, y, 0);
        if (!inside(x + 1, y)) add(x + 1, y, x + 1, y + 1, 1);
        if (!inside(x, y + 1)) add(x + 1, y + 1, x, y + 1, 2);
        if (!inside(x - 1, y)) add(x, y + 1, x, y, 3);
    }
    QVector<QPointF> best;
    double bestArea = 0;
    for (int start = 0; start < edges.size(); ++start) {
        if (edges[start].used) continue;
        QVector<QPointF> loop;
        int current = start;
        bool closed = false;
        while (current >= 0 && !edges[current].used) {
            auto &edge = edges[current];
            edge.used = true;
            loop.append(QPointF(edge.from % stride, edge.from / stride));
            if (edge.to == edges[start].from) { closed = true; break; }
            int next = -1, priority = 5;
            for (int candidate : outgoing.value(edge.to)) {
                if (edges[candidate].used) continue;
                const int turn = (edges[candidate].direction - edge.direction + 4) % 4;
                const int rank = turn == 1 ? 0 : turn == 0 ? 1 : turn == 3 ? 2 : 3;
                if (rank < priority) { priority = rank; next = candidate; }
            }
            current = next;
        }
        if (!closed || loop.size() < 4) continue;
        double area = 0;
        for (int i = 0; i < loop.size(); ++i) {
            const auto &a = loop[i];
            const auto &b = loop[(i + 1) % loop.size()];
            area += a.x() * b.y() - b.x() * a.y();
        }
        // 外轮廓为顺时针正面积，孔洞为负面积，不能当作新目标。
        if (area > bestArea) { bestArea = area; best = std::move(loop); }
    }
    if (best.isEmpty()) return {};
    samples = qBound(16, samples, 4096);
    QVector<QPointF> result;
    result.reserve(samples + 1);
    const double sx = double(input.width()) / w, sy = double(input.height()) / h;
    // 边界由单位像素边组成，因此顶点索引即累计弧长。
    for (int i = 0; i < samples; ++i) {
        const double at = double(i) * double(best.size()) / samples;
        const int index = int(at);
        const QPointF p = best[index] + (best[(index + 1) % best.size()] - best[index]) * (at - index);
        result.append({p.x() * sx - input.width() * 0.5, input.height() * 0.5 - p.y() * sy});
    }
    result.append(result.first());
    return result;
}
