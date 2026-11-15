#include "analysis/binning.h"

#include <algorithm>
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

namespace {

template <typename Visit>
std::vector<EnvelopePoint> envelope(qsizetype count, qint64 firstFrame, double framesPerBin, Visit visit)
{
    std::vector<EnvelopePoint> result;
    if (count <= 0 || !std::isfinite(framesPerBin) || framesPerBin <= 0) return result;
    framesPerBin = std::max(1.0, framesPerBin);
    const double bins = std::ceil(double(count) / framesPerBin) + 2;
    result.reserve(size_t(std::min(double(count), bins * 4)));
    EnvelopePoint first, last, minimum, maximum;
    bool active = false;
    auto append = [&](const EnvelopePoint &point) {
        if (result.empty() || result.back().offset != point.offset) result.push_back(point);
    };
    auto flush = [&] {
        if (!active) return;
        append(first);
        if (minimum.offset < maximum.offset) { append(minimum); append(maximum); }
        else { append(maximum); append(minimum); }
        append(last);
        active = false;
    };
    double nextStart = (std::floor(double(firstFrame) / framesPerBin) + 1) * framesPerBin;
    qsizetype offset = 0;
    visit([&](float value) {
        const EnvelopePoint point{offset++, value};
        const double frame = double(firstFrame) + double(point.offset);
        if (frame >= nextStart) {
            flush();
            nextStart = (std::floor(frame / framesPerBin) + 1) * framesPerBin;
        }
        if (!std::isfinite(value)) {
            flush();
            if (result.empty() || std::isfinite(result.back().value))
                result.push_back({point.offset, std::numeric_limits<float>::quiet_NaN()});
            return;
        }
        if (!active) {
            first = last = minimum = maximum = point;
            active = true;
        } else {
            last = point;
            if (value < minimum.value) minimum = point;
            if (value > maximum.value) maximum = point;
        }
    });
    flush();
    return result;
}

} // namespace

std::vector<EnvelopePoint> orderedEnvelope(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                          qint64 firstFrame, double framesPerBin)
{
    if (first < 0 || first >= samples.size()) return {};
    count = std::min(count, samples.size() - first);
    return envelope(count, firstFrame, framesPerBin, [&](auto consume) { samples.forEach(first, count, consume); });
}

std::vector<EnvelopePoint> orderedEnvelope(const std::vector<float> &samples, qsizetype first, qsizetype count,
                                          qint64 firstFrame, double framesPerBin)
{
    if (first < 0 || first >= qsizetype(samples.size())) return {};
    count = std::min(count, qsizetype(samples.size()) - first);
    return envelope(count, firstFrame, framesPerBin, [&](auto consume) {
        for (qsizetype i = 0; i < count; ++i) consume(samples[size_t(first + i)]);
    });
}

std::vector<EnvelopePoint> EnvelopeCache::update(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                               qint64 firstFrame, double framesPerBin)
{
    if (first < 0 || first >= samples.size() || count <= 0 || !std::isfinite(framesPerBin) || framesPerBin <= 0) {
        m_bins.clear();
        return {};
    }
    count = std::min(count, samples.size() - first);
    framesPerBin = std::max(1.0, framesPerBin);
    if (m_framesPerBin != framesPerBin) m_bins.clear();
    m_framesPerBin = framesPerBin;
    const qint64 oldFirst = m_bins.empty() ? 0 : m_bins.front().number;
    std::vector<Bin> next;
    std::vector<EnvelopePoint> result;
    next.reserve(size_t(std::ceil(double(count) / framesPerBin)) + 2);
    result.reserve(next.capacity() * 4);
    for (qsizetype offset = 0; offset < count;) {
        Bin bin;
        bin.firstFrame = firstFrame + offset;
        bin.number = qint64(std::floor(double(bin.firstFrame) / framesPerBin));
        const double boundary = (double(bin.number) + 1) * framesPerBin;
        bin.count = qBound<qsizetype>(1, qsizetype(std::ceil(boundary - double(bin.firstFrame))), count - offset);
        bin.revision = samples.rangeRevision(first + offset, bin.count);
        const qint64 index = bin.number - oldFirst;
        Bin *old = index >= 0 && index < qint64(m_bins.size()) ? &m_bins[size_t(index)] : nullptr;
        if (old && old->number == bin.number && old->firstFrame == bin.firstFrame && old->count == bin.count
            && old->revision == bin.revision) {
            bin.points = std::move(old->points);
        } else {
            bin.points = orderedEnvelope(samples, first + offset, bin.count, bin.firstFrame, framesPerBin);
            m_recomputed += quint64(bin.count);
        }
        for (const auto &point : bin.points) {
            // 相邻分组的连续 NaN 在原算法中也只保留一次断线标记。
            if (!std::isfinite(point.value) && !result.empty() && !std::isfinite(result.back().value)) continue;
            result.push_back({point.offset + offset, point.value});
        }
        offset += bin.count;
        next.push_back(std::move(bin));
    }
    m_bins = std::move(next);
    return result;
}

}  // namespace Binning
