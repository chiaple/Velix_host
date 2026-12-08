#include "analysis/spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace Spectrum {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kMaxCachedEntries = 64;

struct FftPlan
{
    size_t n = 0;
    size_t lastStageOffset = 0;
    std::vector<size_t> bitRev;
    std::vector<std::complex<double>> twiddles;
};

struct HannWindow
{
    std::vector<double> weights;
    double sum = 0.0;
};

bool isPowerOfTwo(size_t n)
{
    return n >= 2 && (n & (n - 1)) == 0;
}

std::shared_ptr<const FftPlan> getFftPlan(size_t n)
{
    static std::mutex mutex;
    static std::unordered_map<size_t, std::shared_ptr<const FftPlan>> cache;

    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = cache.find(n);
        if (it != cache.end())
            return it->second;
    }

    auto plan = std::make_shared<FftPlan>();
    plan->n = n;
    plan->bitRev.resize(n);
    for (size_t i = 0, j = 0; i < n; ++i) {
        plan->bitRev[i] = j;
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
    }

    plan->twiddles.reserve(n > 0 ? n - 1 : 0);
    for (size_t half = 1; half < n; half <<= 1) {
        const size_t len = half << 1;
        if (len == n)
            plan->lastStageOffset = plan->twiddles.size();
        const double angleStep = -2.0 * kPi / double(len);
        for (size_t k = 0; k < half; ++k) {
            const double angle = angleStep * double(k);
            plan->twiddles.emplace_back(std::cos(angle), std::sin(angle));
        }
    }

    std::lock_guard<std::mutex> lock(mutex);
    if (cache.size() >= kMaxCachedEntries)
        cache.clear();
    return cache.emplace(n, plan).first->second;
}

std::shared_ptr<const HannWindow> getHannWindow(size_t n)
{
    static std::mutex mutex;
    static std::unordered_map<size_t, std::shared_ptr<const HannWindow>> cache;

    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = cache.find(n);
        if (it != cache.end())
            return it->second;
    }

    auto win = std::make_shared<HannWindow>();
    win->weights.resize(n);
    double sum = 0.0;
    const double step = 2.0 * kPi / double(n);
    for (size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(step * double(i));
        win->weights[i] = w;
        sum += w;
    }
    win->sum = sum;

    std::lock_guard<std::mutex> lock(mutex);
    if (cache.size() >= kMaxCachedEntries)
        cache.clear();
    return cache.emplace(n, win).first->second;
}

} // namespace

// 基 2 的 Cooley-Tukey 算法：查预计算的位反转表和旋转因子表，避免运行时重复三角函数计算
void fft(std::vector<std::complex<double>> &data)
{
    const size_t n = data.size();
    if (!isPowerOfTwo(n))
        return;

    const std::shared_ptr<const FftPlan> plan = getFftPlan(n);

    for (size_t i = 0; i < n; ++i) {
        const size_t j = plan->bitRev[i];
        if (i < j)
            std::swap(data[i], data[j]);
    }

    size_t stageOffset = 0;
    const std::complex<double> *twiddles = plan->twiddles.data();
    for (size_t half = 1; half < n; half <<= 1) {
        const size_t len = half << 1;
        const std::complex<double> *w = twiddles + stageOffset;
        for (size_t start = 0; start < n; start += len) {
            for (size_t k = 0; k < half; ++k) {
                const std::complex<double> even = data[start + k];
                const std::complex<double> odd = data[start + k + half] * w[k];
                data[start + k] = even + odd;
                data[start + k + half] = even - odd;
            }
        }
        stageOffset += half;
    }
}

Result compute(const std::vector<float> &samples, double sampleRate)
{
    Result result;
    const size_t n = samples.size();
    if (n < 8 || !(sampleRate > 0.0))
        return result;

    double sum = 0.0;
    size_t valid = 0;
    for (float v : samples) {
        if (std::isfinite(v)) {
            sum += v;
            ++valid;
        }
    }
    if (valid < 8)
        return result;
    const double mean = sum / double(valid);

    size_t size = 1;
    while (size < n)
        size <<= 1;

    const std::shared_ptr<const HannWindow> win = getHannWindow(n);
    const double *weights = win->weights.data();
    const double windowSum = win->sum;

    if (size >= 4) {
        // 实信号 FFT 压缩技巧：把 2M 个实数装成 M 个复数跑 M 点 FFT，运算量和内存均减半
        const size_t halfSize = size >> 1;
        thread_local std::vector<std::complex<double>> scratch;
        scratch.resize(halfSize);

        const size_t fullPairs = std::min(halfSize, n / 2);
        for (size_t k = 0; k < fullPairs; ++k) {
            const size_t i0 = k * 2;
            const size_t i1 = i0 + 1;
            const float v0 = samples[i0];
            const float v1 = samples[i1];
            const double x0 = std::isfinite(v0) ? (double(v0) - mean) * weights[i0] : 0.0;
            const double x1 = std::isfinite(v1) ? (double(v1) - mean) * weights[i1] : 0.0;
            scratch[k] = std::complex<double>(x0, x1);
        }
        size_t fillFrom = fullPairs;
        if ((n & 1u) != 0u && fullPairs < halfSize) {
            const size_t i0 = fullPairs * 2;
            const float v0 = samples[i0];
            const double x0 = std::isfinite(v0) ? (double(v0) - mean) * weights[i0] : 0.0;
            scratch[fullPairs] = std::complex<double>(x0, 0.0);
            fillFrom = fullPairs + 1;
        }
        std::fill(scratch.begin() + std::ptrdiff_t(fillFrom), scratch.end(), std::complex<double>(0.0, 0.0));

        fft(scratch);

        const std::shared_ptr<const FftPlan> fullPlan = getFftPlan(size);
        const std::complex<double> *wFull = fullPlan->twiddles.data() + fullPlan->lastStageOffset;

        result.amplitude.resize(halfSize + 1);
        result.amplitude[0] = float(std::abs(scratch[0].real() + scratch[0].imag()) / windowSum);
        result.amplitude[halfSize] = float(std::abs(scratch[0].real() - scratch[0].imag()) / windowSum);

        const double twoOverSum = 2.0 / windowSum;
        for (size_t k = 1; k <= halfSize / 2; ++k) {
            const std::complex<double> a = scratch[k];
            const std::complex<double> b = std::conj(scratch[halfSize - k]);
            const std::complex<double> even = 0.5 * (a + b);
            const std::complex<double> diff = a - b;
            const std::complex<double> odd(0.5 * diff.imag(), -0.5 * diff.real());
            const std::complex<double> twiddled = wFull[k] * odd;
            result.amplitude[k] = float(std::abs(even + twiddled) * twoOverSum);
            if (halfSize - k != k)
                result.amplitude[halfSize - k] = float(std::abs(std::conj(even - twiddled)) * twoOverSum);
        }
    } else {
        std::vector<std::complex<double>> data(size);
        for (size_t i = 0; i < n; ++i) {
            const float v = samples[i];
            data[i] = std::isfinite(v) ? (double(v) - mean) * weights[i] : 0.0;
        }
        fft(data);
        result.amplitude.resize(size / 2 + 1);
        for (size_t k = 0; k <= size / 2; ++k) {
            const double scale = (k == 0 || k == size / 2) ? 1.0 : 2.0;
            result.amplitude[k] = float(std::abs(data[k]) * scale / windowSum);
        }
    }

    result.binHz = sampleRate / double(size);
    result.resolutionHz = sampleRate / double(n);
    result.sampleCount = int(n);
    return result;
}

Peak findPeak(const Result &spectrum, double fromHz, double toHz)
{
    const std::vector<float> &a = spectrum.amplitude;
    if (a.size() < 3 || !(spectrum.binHz > 0.0))
        return {};

    // 只在左右都有邻居的点里找，插值要用到
    const double firstBin = std::max(1.0, std::ceil(fromHz / spectrum.binHz));
    const double lastBin = std::min(double(a.size() - 2), std::floor(toHz / spectrum.binHz));
    if (firstBin > lastBin)
        return {};

    size_t k = size_t(firstBin);
    for (size_t i = k + 1; i <= size_t(lastBin); ++i) {
        if (a[i] > a[k])
            k = i;
    }
    if (!(a[k] > 0.0f))
        return {};

    // 汉宁窗的峰形接近高斯曲线，取对数后就是抛物线：用峰顶和左右两点拟合抛物线，
    // 抛物线的顶点就是真正的峰，可以落在两个频点之间
    constexpr double kTiny = 1e-30;  // 防止 log(0)
    const double left = std::log(std::max(double(a[k - 1]), kTiny));
    const double centre = std::log(double(a[k]));
    const double right = std::log(std::max(double(a[k + 1]), kTiny));
    const double curvature = left - 2.0 * centre + right;
    double offset = curvature < 0.0 ? 0.5 * (left - right) / curvature : 0.0;
    offset = std::clamp(offset, -0.5, 0.5);

    Peak peak;
    peak.frequency = (double(k) + offset) * spectrum.binHz;
    peak.amplitude = std::exp(centre - 0.25 * (left - right) * offset);
    return peak;
}

Harmonics harmonics(const Result &spectrum, double fundamentalHz, int maxOrder)
{
    Harmonics result;
    if (spectrum.amplitude.size() < 3 || !(spectrum.binHz > 0.0))
        return result;
    const double nyquist = spectrum.binHz * double(spectrum.amplitude.size() - 1);
    // 找峰的范围：左右各一个半分辨率，至少两个频点(补 0 以后频点比分辨率密)
    const double halfWidth = std::max(1.5 * spectrum.resolutionHz, 2.0 * spectrum.binHz);

    Peak fundamental;
    if (fundamentalHz > 0.0)
        fundamental = findPeak(spectrum, fundamentalHz - halfWidth, fundamentalHz + halfWidth);
    else
        fundamental = findPeak(spectrum);
    if (!(fundamental.amplitude > 0.0))
        return result;
    result.orders.push_back(fundamental);

    double squares = 0.0;
    for (int order = 2; order <= maxOrder; ++order) {
        const double centre = fundamental.frequency * order;
        if (centre + halfWidth > nyquist)
            break;
        Peak peak = findPeak(spectrum, centre - halfWidth, centre + halfWidth);
        // 找到的「最高点」要真是个峰(比范围两头都高)，不然只是基波裙边上的一段斜坡
        const double edge = std::max(double(spectrum.amplitude[size_t(std::max(1.0, std::ceil((centre - halfWidth) / spectrum.binHz)))]),
                                     double(spectrum.amplitude[size_t(std::min(double(spectrum.amplitude.size() - 1),
                                                                               std::floor((centre + halfWidth) / spectrum.binHz)))]));
        if (!(peak.amplitude > edge))
            peak = Peak{centre, 0.0};
        squares += peak.amplitude * peak.amplitude;
        result.orders.push_back(peak);
    }
    result.thd = std::sqrt(squares) / fundamental.amplitude;
    return result;
}

} // namespace Spectrum
