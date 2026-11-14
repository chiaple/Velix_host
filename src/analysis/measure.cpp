#include "analysis/measure.h"

#include <algorithm>
#include <cmath>

namespace Measure {

Result compute(const std::vector<float> &samples, bool extended)
{
    Result result;
    double sum = 0.0;
    double squares = 0.0;
    double varianceMean = 0.0, varianceSum = 0.0;
    double integralPrevious = 0.0;
    bool hasIntegralPrevious = false;
    for (float value : samples) {
        if (!std::isfinite(value)) {
            hasIntegralPrevious = false;
            continue;
        }
        const double v = double(value);
        if (result.count == 0) {
            result.min = result.max = v;
        } else {
            result.min = std::min(result.min, v);
            result.max = std::max(result.max, v);
        }
        sum += v;
        squares += v * v;
        ++result.count;
        if (extended) {
            const double delta = v - varianceMean;
            varianceMean += delta / result.count;
            varianceSum += delta * (v - varianceMean);
            if (hasIntegralPrevious) {
                result.integralFrames += (integralPrevious + v) * 0.5;
                const double a = std::abs(integralPrevious), b = std::abs(v);
                result.absoluteIntegralFrames += integralPrevious * v < 0.0 ? (a * a + b * b) / (2.0 * (a + b))
                                                                           : (a + b) * 0.5;
                ++result.integratedIntervals;
            }
            integralPrevious = v;
            hasIntegralPrevious = true;
        }
    }
    if (result.count == 0)
        return result;
    result.mean = sum / result.count;
    result.rms = std::sqrt(squares / result.count);
    if (extended) result.standardDeviation = std::sqrt(std::max(0.0, varianceSum / result.count));

    const double span = result.max - result.min;
    if (!(span > 0.0))
        return result;  // 一条直线，没有周期
    const double middle = (result.max + result.min) / 2.0;
    const double high = middle + span * 0.1;
    const double low = middle - span * 0.1;

    // 施密特触发器：到过 high 以上才算「高」，到过 low 以下才算「低」。
    // 穿过中间值的时刻先记成候选(candidate)，等信号真的翻到另一边再认它
    int state = 0;  // -1 低，+1 高，0 还不知道
    double riseCandidate = -1.0;
    double fallCandidate = -1.0;
    std::vector<double> rises;
    std::vector<double> falls;
    bool hasPrevious = false;
    double previous = 0.0;
    for (size_t i = 0; i < samples.size(); ++i) {
        if (!std::isfinite(samples[i])) {
            hasPrevious = false;
            continue;
        }
        const double v = double(samples[i]);
        if (hasPrevious && previous < middle && v >= middle)
            riseCandidate = double(i) - 1.0 + (middle - previous) / (v - previous);
        else if (hasPrevious && previous >= middle && v < middle)
            fallCandidate = double(i) - 1.0 + (previous - middle) / (previous - v);
        if (v > high && state <= 0) {
            if (state < 0 && riseCandidate >= 0.0)
                rises.push_back(riseCandidate);
            state = 1;
        } else if (v < low && state >= 0) {
            if (state > 0 && fallCandidate >= 0.0)
                falls.push_back(fallCandidate);
            state = -1;
        }
        previous = v;
        hasPrevious = true;
    }
    if (rises.size() < 2)
        return result;
    const double total = rises.back() - rises.front();
    result.periodFrames = total / double(rises.size() - 1);

    // 占空比：每个周期里从起点到下一次往下穿过中间值的那一段是「高」
    double highTime = 0.0;
    size_t f = 0;
    for (size_t r = 0; r + 1 < rises.size(); ++r) {
        while (f < falls.size() && falls[f] <= rises[r])
            ++f;
        if (f < falls.size() && falls[f] < rises[r + 1])
            highTime += falls[f] - rises[r];
    }
    result.duty = highTime / total;
    return result;
}

} // namespace Measure
