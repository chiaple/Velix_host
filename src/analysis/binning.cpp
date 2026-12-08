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

namespace {

void computeBin(EnvelopeCache::Bin &bin, const RingBuffer<float> &samples, qsizetype sampleFirst, qsizetype binCount)
{
    bin.inlineCount = 0;
    bin.extraPts.clear();
    bin.low = std::numeric_limits<float>::max();
    bin.high = std::numeric_limits<float>::lowest();

    EnvelopePoint firstPt, lastPt, minPt, maxPt;
    bool active = false;
    auto pushPoint = [&](const EnvelopePoint &pt) {
        if (bin.extraPts.empty()) {
            if (bin.inlineCount < bin.inlinePts.size()) {
                bin.inlinePts[size_t(bin.inlineCount++)] = pt;
                return;
            }
            bin.extraPts.assign(bin.inlinePts.begin(), bin.inlinePts.end());
            bin.inlineCount = 0;
        }
        bin.extraPts.push_back(pt);
    };
    auto appendUnique = [&](const EnvelopePoint &pt) {
        const qsizetype n = bin.pointCount();
        if (n == 0 || bin.pointAt(n - 1).offset != pt.offset)
            pushPoint(pt);
    };
    auto flush = [&] {
        if (!active)
            return;
        appendUnique(firstPt);
        if (minPt.offset < maxPt.offset) {
            appendUnique(minPt);
            appendUnique(maxPt);
        } else {
            appendUnique(maxPt);
            appendUnique(minPt);
        }
        appendUnique(lastPt);
        active = false;
    };

    qsizetype localOffset = 0;
    samples.forEach(sampleFirst, binCount, [&](float value) {
        const EnvelopePoint pt{localOffset++, value};
        if (!std::isfinite(value)) {
            flush();
            const qsizetype n = bin.pointCount();
            if (n == 0 || std::isfinite(bin.pointAt(n - 1).value))
                pushPoint({pt.offset, std::numeric_limits<float>::quiet_NaN()});
            return;
        }
        bin.low = std::min(bin.low, value);
        bin.high = std::max(bin.high, value);
        if (!active) {
            firstPt = lastPt = minPt = maxPt = pt;
            active = true;
        } else {
            lastPt = pt;
            if (value < minPt.value)
                minPt = pt;
            if (value > maxPt.value)
                maxPt = pt;
        }
    });
    flush();
}

}  // namespace

const std::deque<EnvelopeCache::Bin> &EnvelopeCache::updateBins(
    const RingBuffer<float> &samples, qsizetype first, qsizetype count, qint64 firstFrame, double framesPerBin)
{
    auto resetEmpty = [&]() -> const std::deque<Bin> & {
        m_bins.clear();
        m_revision = 0;
        m_lastSamples = nullptr;
        m_framesPerBin = 0;
        m_low = std::numeric_limits<float>::max();
        m_high = std::numeric_limits<float>::lowest();
        return m_bins;
    };

    if (first < 0 || first >= samples.size() || count <= 0 || !std::isfinite(framesPerBin) || framesPerBin <= 0)
        return resetEmpty();

    count = std::min(count, samples.size() - first);
    framesPerBin = std::max(1.0, framesPerBin);
    if (m_lastSamples != &samples || m_framesPerBin != framesPerBin) {
        m_bins.clear();
        m_revision = 0;
        m_lastSamples = &samples;
        m_framesPerBin = framesPerBin;
    }

    const qint64 targetFirstNumber = qint64(std::floor(double(firstFrame) / framesPerBin));
    if (!m_bins.empty() && m_bins.back().number < targetFirstNumber)
        m_bins.clear();
    while (!m_bins.empty() && m_bins.front().number < targetFirstNumber)
        m_bins.pop_front();

    const qsizetype firstChanged = m_bins.empty() ? qsizetype(0) : samples.firstChangedSince(first, count, m_revision);

    qsizetype offset = 0;
    size_t idx = 0;
    if (!m_bins.empty() && targetFirstNumber < m_bins.front().number) {
        const qint64 oldFrontNumber = m_bins.front().number;
        std::vector<Bin> prefix;
        while (offset < count) {
            const qint64 binFirstFrame = firstFrame + offset;
            const qint64 binNumber = qint64(std::floor(double(binFirstFrame) / framesPerBin));
            if (binNumber >= oldFrontNumber)
                break;
            const double boundary = (double(binNumber) + 1.0) * framesPerBin;
            const qsizetype binCount = qBound<qsizetype>(
                1, qsizetype(std::ceil(boundary - double(binFirstFrame))), count - offset);
            Bin bin;
            bin.number = binNumber;
            bin.firstFrame = binFirstFrame;
            bin.count = binCount;
            bin.revision = samples.rangeRevision(first + offset, binCount);
            computeBin(bin, samples, first + offset, binCount);
            m_recomputed += quint64(binCount);
            prefix.push_back(std::move(bin));
            offset += binCount;
        }
        idx = prefix.size();
        for (auto it = prefix.rbegin(); it != prefix.rend(); ++it)
            m_bins.push_front(std::move(*it));
    }

    quint64 maxRev = m_revision;
    if (firstChanged >= 0)
        maxRev = std::max(maxRev, samples.rangeRevision(first + firstChanged, count - firstChanged));
    for (size_t k = 0; k < idx; ++k)
        maxRev = std::max(maxRev, m_bins[k].revision);

    while (offset < count) {
        const qint64 binFirstFrame = firstFrame + offset;
        const qint64 binNumber = qint64(std::floor(double(binFirstFrame) / framesPerBin));
        const double boundary = (double(binNumber) + 1.0) * framesPerBin;
        const qsizetype binCount = qBound<qsizetype>(
            1, qsizetype(std::ceil(boundary - double(binFirstFrame))), count - offset);

        while (idx < m_bins.size() && m_bins[idx].number < binNumber)
            m_bins.erase(m_bins.begin() + std::ptrdiff_t(idx));

        if (idx < m_bins.size() && m_bins[idx].number == binNumber && m_bins[idx].firstFrame == binFirstFrame
            && m_bins[idx].count == binCount) {
            if (firstChanged < 0 || offset + binCount <= firstChanged) {
                offset += binCount;
                ++idx;
                continue;
            }
            const quint64 rev = samples.rangeRevision(first + offset, binCount);
            if (rev == m_bins[idx].revision) {
                offset += binCount;
                ++idx;
                continue;
            }
            Bin &bin = m_bins[idx];
            bin.revision = rev;
            computeBin(bin, samples, first + offset, binCount);
            m_recomputed += quint64(binCount);
            maxRev = std::max(maxRev, rev);
            offset += binCount;
            ++idx;
            continue;
        }

        const quint64 rev = samples.rangeRevision(first + offset, binCount);
        maxRev = std::max(maxRev, rev);
        if (idx < m_bins.size() && m_bins[idx].number == binNumber) {
            Bin &bin = m_bins[idx];
            bin.firstFrame = binFirstFrame;
            bin.count = binCount;
            bin.revision = rev;
            computeBin(bin, samples, first + offset, binCount);
            m_recomputed += quint64(binCount);
        } else {
            Bin bin;
            bin.number = binNumber;
            bin.firstFrame = binFirstFrame;
            bin.count = binCount;
            bin.revision = rev;
            computeBin(bin, samples, first + offset, binCount);
            m_recomputed += quint64(binCount);
            if (idx >= m_bins.size())
                m_bins.push_back(std::move(bin));
            else
                m_bins.insert(m_bins.begin() + std::ptrdiff_t(idx), std::move(bin));
        }
        offset += binCount;
        ++idx;
    }
    while (m_bins.size() > idx)
        m_bins.pop_back();

    m_revision = maxRev;
    m_low = std::numeric_limits<float>::max();
    m_high = std::numeric_limits<float>::lowest();
    for (const Bin &bin : m_bins) {
        if (bin.hasFinite()) {
            m_low = std::min(m_low, bin.low);
            m_high = std::max(m_high, bin.high);
        }
    }
    return m_bins;
}

std::vector<EnvelopePoint> EnvelopeCache::update(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                               qint64 firstFrame, double framesPerBin)
{
    updateBins(samples, first, count, firstFrame, framesPerBin);
    std::vector<EnvelopePoint> result;
    result.reserve(m_bins.size() * 4);
    qsizetype binOffset = 0;
    for (const Bin &bin : m_bins) {
        const qsizetype n = bin.pointCount();
        for (qsizetype j = 0; j < n; ++j) {
            const EnvelopePoint &point = bin.pointAt(j);
            // 相邻分组的连续 NaN 在原算法中也只保留一次断线标记。
            if (!std::isfinite(point.value) && !result.empty() && !std::isfinite(result.back().value))
                continue;
            result.push_back({point.offset + binOffset, point.value});
        }
        binOffset += bin.count;
    }
    return result;
}

}  // namespace Binning
