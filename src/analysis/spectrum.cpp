#include "analysis/spectrum.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Spectrum {

namespace {

constexpr double kPi = 3.14159265358979323846;

} // namespace

// 基 2 的 Cooley-Tukey 算法：N 点的变换拆成两个 N/2 点(偶数下标一组、奇数下标一组)，
// 一直拆到 1 点，再一层层合并回来。直接按定义算要 N² 次乘法，这样只要 N·log₂N 次，
// 65536 点从 40 亿次降到 100 万次
void fft(std::vector<std::complex<double>> &data)
{
    const size_t n = data.size();

    // 1. 位反转重排：下标的二进制倒过来，比如 8 点时 1(001) 和 4(100) 互换。
    //    排完之后，每次要合并的两组数正好挨在一起，可以原地算，不用另开数组
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(data[i], data[j]);
    }

    // 2. 蝶形运算：先把相邻两个 1 点合成 2 点，再合成 4 点、8 点……直到 N 点
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * kPi / double(len);
        const std::complex<double> step(std::cos(angle), std::sin(angle));  // 每次旋转的角度
        for (size_t start = 0; start < n; start += len) {
            std::complex<double> twiddle(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> even = data[start + k];
                const std::complex<double> odd = data[start + k + len / 2] * twiddle;
                data[start + k] = even + odd;
                data[start + k + len / 2] = even - odd;
                twiddle *= step;
            }
        }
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

    // FFT 要求 2 的整数次方个点：不够就在后面补 0。补 0 不增加信息，只是把频点算得更密
    size_t size = 1;
    while (size < n)
        size <<= 1;
    std::vector<std::complex<double>> data(size);  // 默认全是 0

    // 汉宁窗：两头压到 0、中间是 1 的钟形。数据截出来的两头一般接不上，
    // 直接做 FFT 会在频谱上拖出一大片"裙边"(泄漏)，乘上窗以后两头平滑地落到 0，裙边就小了
    double windowSum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double window = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(n));
        windowSum += window;
        const float v = samples[i];
        data[i] = std::isfinite(v) ? (double(v) - mean) * window : 0.0;
    }

    fft(data);

    // 换算成原信号的幅值：除以窗的总和(窗把信号压小了，要补回来)，
    // 再乘 2(正负频率各分走一半，单边谱要加回来；0 Hz 和最高频率只有一份，不乘)
    result.amplitude.resize(size / 2 + 1);
    for (size_t k = 0; k <= size / 2; ++k) {
        const double scale = (k == 0 || k == size / 2) ? 1.0 : 2.0;
        result.amplitude[k] = float(std::abs(data[k]) * scale / windowSum);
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
