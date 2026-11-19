#include "analysis/measuredresponse.h"
#include <QCoreApplication>
#include "analysis/spectrum.h"
#include <algorithm>
#include <cmath>
#include <complex>
namespace MeasuredResponse {
Result calculate(const std::vector<float> &input, const std::vector<float> &output, double rate, const Options &options)
{
    Result result;
    const int n = options.segmentSize;
    constexpr double pi = 3.14159265358979323846;
    const double maximum = options.maximumHz > 0 ? std::min(options.maximumHz, rate / 2) : rate / 2;
    if (!std::isfinite(rate) || rate <= 0 || n < 32 || n > 16384 || (n & (n - 1)) != 0 ||
        !std::isfinite(options.maximumHz) || options.maximumHz < 0 || !std::isfinite(options.minimumHz) ||
        !std::isfinite(maximum) || options.minimumHz <= 0 || maximum <= options.minimumHz ||
        !std::isfinite(options.minimumCoherence) || options.minimumCoherence < 0 || options.minimumCoherence > 1 ||
        !std::isfinite(options.minimumInputDb) || options.minimumInputDb > 0 || options.minimumInputDb < -160) {
        result.error = QCoreApplication::translate("MeasuredResponse", "请检查采样率、频率范围、FFT 分段长度和相干度门限。");
        return result;
    }
    if (input.size() != output.size() || input.size() < size_t(n + 3 * (n / 2))) {
        result.error = QCoreApplication::translate("MeasuredResponse", "至少需要 4 个重叠分段；请增大显示时间范围，或减小 FFT 分段长度。");
        return result;
    }
    std::vector<double> xx(size_t(n / 2 + 1), 0), yy(xx.size(), 0), window(size_t(n), 0);
    std::vector<std::complex<double>> yx(xx.size()), x(size_t(n), 0), y(size_t(n), 0);
    for (int i = 0; i < n; ++i)
        window[size_t(i)] = 0.5 - 0.5 * std::cos(2 * pi * i / n);
    for (size_t from = 0; from + size_t(n) <= input.size(); from += size_t(n / 2)) {
        ++result.attemptedSegments;
        double mx = 0, my = 0;
        bool finite = true;
        for (int i = 0; i < n; ++i) {
            const auto at = from + size_t(i);
            if (!std::isfinite(input[at]) || !std::isfinite(output[at])) {
                finite = false;
                break;
            }
            mx += input[at];
            my += output[at];
        }
        if (!finite)
            continue;
        mx /= n;
        my /= n;
        for (int i = 0; i < n; ++i) {
            x[size_t(i)] = (input[from + size_t(i)] - mx) * window[size_t(i)];
            y[size_t(i)] = (output[from + size_t(i)] - my) * window[size_t(i)];
        }
        Spectrum::fft(x);
        Spectrum::fft(y);
        for (size_t k = 1; k < xx.size(); ++k) {
            xx[k] += std::norm(x[k]);
            yy[k] += std::norm(y[k]);
            yx[k] += y[k] * std::conj(x[k]);
        }
        ++result.segments;
    }
    if (result.segments < 4) {
        result.error = QCoreApplication::translate("MeasuredResponse", "有效分段不足 4 个；缺失值所在分段已跳过，请增加连续采样数据。");
        return result;
    }
    const double peak = *std::max_element(xx.begin() + 1, xx.end());
    if (!(peak > 0)) {
        result.error = QCoreApplication::translate("MeasuredResponse", "输入没有有效的交流激励，无法测量频率响应。");
        return result;
    }
    const double floor = peak * std::pow(10.0, options.minimumInputDb / 10);
    result.binHz = rate / n;
    bool havePhase = false;
    double previous = 0;
    for (int k = 1; k <= n / 2; ++k) {
        Point point;
        point.hz = k * result.binHz;
        if (point.hz < options.minimumHz || point.hz > maximum)
            continue;
        const auto at = size_t(k);
        point.inputDb = xx[at] > 0 ? 10 * std::log10(xx[at] / peak) : -std::numeric_limits<double>::infinity();
        if (xx[at] > 0 && yy[at] > 0)
            point.coherence = std::clamp(std::norm(yx[at]) / (xx[at] * yy[at]), 0.0, 1.0);
        if (xx[at] >= floor && xx[at] > 0 && point.coherence >= options.minimumCoherence) {
            const auto transfer = yx[at] / xx[at];
            const double gain = std::abs(transfer);
            if (gain > 0 && std::isfinite(gain)) {
                point.magnitudeDb = 20 * std::log10(gain);
                point.phaseDeg = std::arg(transfer) * 180 / pi;
                if (havePhase)
                    point.phaseDeg += 360 * std::round((previous - point.phaseDeg) / 360);
                previous = point.phaseDeg;
                havePhase = true;
                point.accepted = true;
                ++result.validPoints;
            }
        }
        if (!point.accepted)
            havePhase = false;
        result.points.append(point);
    }
    if (result.validPoints == 0)
        result.error =
            QCoreApplication::translate("MeasuredResponse", "没有通过门限的频点：请检查输入激励、输出信号和相干度。单频信号只能测量附近频段。");
    return result;
}
} // namespace MeasuredResponse
