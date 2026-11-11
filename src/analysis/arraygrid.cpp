#include "analysis/arraygrid.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QRegularExpression>

namespace ArrayGrid {

Comparison compare(const QList<double> &current, const QList<double> &reference, double threshold)
{
    Comparison result;
    const qsizetype n = current.size();
    result.diffs.resize(n);
    for (qsizetype i = 0; i < n; ++i) {
        const double now = current[i];
        const double ref = i < reference.size() ? reference[i] : std::numeric_limits<double>::quiet_NaN();
        if (!std::isfinite(now) || !std::isfinite(ref)) {
            result.diffs[i] = std::numeric_limits<double>::quiet_NaN();
            continue;
        }
        const double diff = std::abs(now - ref);
        result.diffs[i] = diff;
        ++result.compared;
        result.maxDiff = std::max(result.maxDiff, diff);
        if (diff > threshold)
            ++result.over;
    }
    return result;
}

QList<double> bucketMax(const QList<double> &values, int buckets)
{
    if (buckets <= 0 || buckets >= values.size())
        return values;
    QList<double> result(buckets, std::numeric_limits<double>::quiet_NaN());
    for (qsizetype i = 0; i < values.size(); ++i) {
        if (!std::isfinite(values[i]))
            continue;
        const int b = int(i * buckets / values.size());
        result[b] = std::isfinite(result[b]) ? std::max(result[b], values[i]) : values[i];
    }
    return result;
}

namespace {

// 编号的 n 个格子排成几行几列：最接近正方形，列 ≥ 行
void squarish(int n, int *rows, int *columns)
{
    int best = 1;
    for (int r = 1; r * r <= n; ++r) {
        if (n % r == 0)
            best = r;
    }
    *rows = best;
    *columns = n / best;
}

}  // namespace

QList<double> upsample(const QList<double> &values, int rows, int columns, int factor)
{
    if (factor <= 1 || rows <= 0 || columns <= 0)
        return values;
    const int outRows = rows * factor, outColumns = columns * factor;
    QList<double> result(qsizetype(outRows) * outColumns, std::numeric_limits<double>::quiet_NaN());
    auto at = [&](int r, int c) {
        const qsizetype i = qsizetype(r) * columns + c;
        return i < values.size() ? values[i] : std::numeric_limits<double>::quiet_NaN();
    };
    for (int r = 0; r < outRows; ++r) {
        // 小格的中心对应到原来格子的坐标(原来格子的中心是整数)，夹在边上：最外面一圈不往外推
        const double y = std::clamp((r + 0.5) / factor - 0.5, 0.0, double(rows - 1));
        const int r0 = int(std::floor(y)), r1 = std::min(r0 + 1, rows - 1);
        const double fy = y - r0;
        for (int c = 0; c < outColumns; ++c) {
            const double x = std::clamp((c + 0.5) / factor - 0.5, 0.0, double(columns - 1));
            const int c0 = int(std::floor(x)), c1 = std::min(c0 + 1, columns - 1);
            const double fx = x - c0;
            const double corners[4] = {at(r0, c0), at(r0, c1), at(r1, c0), at(r1, c1)};
            const double weights[4] = {(1 - fy) * (1 - fx), (1 - fy) * fx, fy * (1 - fx), fy * fx};
            double sum = 0.0, weight = 0.0;
            for (int k = 0; k < 4; ++k) {
                if (std::isfinite(corners[k]) && weights[k] > 0) {
                    sum += corners[k] * weights[k];
                    weight += weights[k];
                }
            }
            if (weight > 1e-12)
                result[qsizetype(r) * outColumns + c] = sum / weight;
        }
    }
    return result;
}

Detected detect(const QStringList &names)
{
    static const QRegularExpression rowColumn(QStringLiteral(R"(^(.*?)(\d+)\s*[-_.x×:]\s*(\d+)$)"));
    static const QRegularExpression numbered(QStringLiteral(R"(^(.*?)(\d+)$)"));
    Detected best;
    auto consider = [&best](int first, int rows, int columns) {
        if (rows * columns >= 4 && rows * columns > best.rows * best.columns)
            best = {true, first, rows, columns};
    };

    // 行列写法：从每个「第一行第一列」开始往后数，能连成多大一块完整的行优先阵列
    const int n = int(names.size());
    for (int start = 0; start < n; ++start) {
        const QRegularExpressionMatch head = rowColumn.match(names[start]);
        if (!head.hasMatch())
            continue;
        const QString prefix = head.captured(1);
        const int row0 = head.captured(2).toInt();
        const int col0 = head.captured(3).toInt();
        // 先数第一行有几列
        int columns = 0;
        while (start + columns < n) {
            const QRegularExpressionMatch m = rowColumn.match(names[start + columns]);
            if (!m.hasMatch() || m.captured(1) != prefix || m.captured(2).toInt() != row0
                || m.captured(3).toInt() != col0 + columns)
                break;
            ++columns;
        }
        if (columns < 1)
            continue;
        // 再数有几行完整的
        int rows = 1;
        for (;; ++rows) {
            bool complete = true;
            for (int c = 0; c < columns && complete; ++c) {
                const int index = start + rows * columns + c;
                const QRegularExpressionMatch m = index < n ? rowColumn.match(names[index]) : QRegularExpressionMatch();
                complete = m.hasMatch() && m.captured(1) == prefix && m.captured(2).toInt() == row0 + rows
                           && m.captured(3).toInt() == col0 + c;
            }
            if (!complete)
                break;
        }
        if (rows >= 2 && columns >= 2)
            consider(start, rows, columns);
    }
    if (best.found)
        return best;

    // 编号写法：前缀一样、编号一个接一个
    for (int start = 0; start < n;) {
        const QRegularExpressionMatch head = numbered.match(names[start]);
        if (!head.hasMatch()) {
            ++start;
            continue;
        }
        const QString prefix = head.captured(1);
        const int number0 = head.captured(2).toInt();
        int count = 1;
        while (start + count < n) {
            const QRegularExpressionMatch m = numbered.match(names[start + count]);
            if (!m.hasMatch() || m.captured(1) != prefix || m.captured(2).toInt() != number0 + count)
                break;
            ++count;
        }
        // 「CH0、CH1 …」是没起名的通道，不当阵列
        if (prefix.compare(QLatin1String("CH"), Qt::CaseInsensitive) != 0) {
            int rows = 0, columns = 0;
            squarish(count, &rows, &columns);
            if (rows >= 2)
                consider(start, rows, columns);
        }
        start += count;
    }
    return best;
}

}  // namespace ArrayGrid
