#include "analysis/arraygrid.h"

#include <algorithm>
#include <cmath>
#include <limits>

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

}  // namespace ArrayGrid
