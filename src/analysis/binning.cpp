#include "analysis/binning.h"

#include <cmath>
#include <limits>

namespace Binning {

Result summarize(const RingBuffer<float> &samples, qsizetype first, qsizetype count, int bins, qsizetype maxSamples)
{
    Result result;
    bins = qMax(1, bins);
    QList<double> sums(bins, 0.0);
    QList<int> counts(bins, 0);
    result.minimum = std::numeric_limits<float>::max();
    result.maximum = std::numeric_limits<float>::lowest();

    first = qMax<qsizetype>(0, first);
    const qsizetype end = qMin(first + qMax<qsizetype>(0, count), samples.size());
    const qsizetype length = end - first;
    const qsizetype step = qMax<qsizetype>(1, length / qMax<qsizetype>(1, maxSamples));
    for (qsizetype i = first; i < end; i += step) {
        const float value = samples.at(i);
        if (!std::isfinite(value))
            continue;
        // 按在整段里的位置分格(用 count 而不是实际读到的长度：缓冲区还没满时，右边的格子是空的)
        const int bin = int(qMin<qsizetype>(bins - 1, (i - first) * bins / qMax<qsizetype>(1, count)));
        sums[bin] += value;
        ++counts[bin];
        result.minimum = qMin(result.minimum, value);
        result.maximum = qMax(result.maximum, value);
        result.valid = true;
    }
    result.means.resize(bins);
    for (int b = 0; b < bins; ++b)
        result.means[b] = counts[b] > 0 ? float(sums[b] / counts[b]) : std::numeric_limits<float>::quiet_NaN();
    if (!result.valid)
        result.minimum = result.maximum = 0;
    return result;
}

}  // namespace Binning
