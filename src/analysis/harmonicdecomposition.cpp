#include "analysis/harmonicdecomposition.h"
#include <QCoreApplication>
#include "analysis/spectrum.h"
#include <cmath>
#include <complex>
#include <algorithm>
#include <limits>
namespace HarmonicDecomposition {
namespace {
    constexpr double pi = 3.14159265358979323846;
}
double Component::amplitude() const
{
    return order == 0 ? std::abs(cosine) : std::hypot(cosine, sine);
}
double Component::phaseDeg() const
{
    return std::atan2(-sine, cosine) * 180 / pi;
}
double Component::value(double seconds) const
{
    if (order == 0)
        return cosine;
    const double angle = 2 * pi * hz * seconds;
    return cosine * std::cos(angle) + sine * std::sin(angle);
}
QVector<double> Result::reconstruct(const QSet<int> &orders) const
{
    QVector<double> result(original.size(), 0);
    if (!(sampleRate > 0))
        return result;
    for (const auto &component : components) {
        if (!orders.contains(component.order))
            continue;
        for (int i = 0; i < result.size(); ++i)
            result[i] += component.value(i / sampleRate);
    }
    return result;
}
double Result::rmsError(const QSet<int> &orders) const
{
    const auto fitted = reconstruct(orders);
    double sum = 0;
    int count = 0;
    for (int i = 0; i < original.size(); ++i)
        if (std::isfinite(original[i])) {
            sum += (original[i] - fitted[i]) * (original[i] - fitted[i]);
            ++count;
        }
    return count ? std::sqrt(sum / count) : std::numeric_limits<double>::quiet_NaN();
}
Result analyze(const std::vector<float> &samples, double rate, double fundamentalHz, int maximumOrder)
{
    Result result;
    result.sampleRate = rate;
    if (!std::isfinite(rate) || rate <= 0) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "采样率未知，请在示波器设置中填写频谱采样率或设置 Δt。");
        return result;
    }
    if (samples.size() < 64 || samples.size() > 8192) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "需要 64～8192 个样本。");
        return result;
    }
    if (!std::isfinite(fundamentalHz) || fundamentalHz < 0 || maximumOrder < 1 || maximumOrder > 16) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "基频需为非负有限数，谐波次数为 1～16。");
        return result;
    }
    QVector<int> valid;
    double mean = 0;
    for (int i = 0; i < int(samples.size()); ++i) {
        result.original.append(samples[size_t(i)]);
        if (std::isfinite(samples[size_t(i)])) {
            valid.append(i);
            mean += samples[size_t(i)];
        }
    }
    if (valid.size() < 64) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "有效样本不足。");
        return result;
    }
    mean /= valid.size();
    if (fundamentalHz == 0) {
        const auto spectrum = Spectrum::compute(samples, rate);
        const auto peak = Spectrum::findPeak(spectrum);
        fundamentalHz = peak.frequency;
        if (!(fundamentalHz > 0) || !(peak.amplitude > 0)) {
            result.error = QCoreApplication::translate("HarmonicDecomposition", "未找到可分析的周期信号，可手动填写基频。");
            return result;
        }
        // 汉宁窗仅用于估频，幅值和相位随后在原始样本上拟合。
        auto energy = [&](double hz) {
            std::complex<double> sum(0, 0);
            for (int i : valid) {
                const double angle = -2 * pi * hz * i / rate;
                const double window = 0.5 - 0.5 * std::cos(2 * pi * i / samples.size());
                sum += (samples[size_t(i)] - mean) * window * std::complex<double>(std::cos(angle), std::sin(angle));
            }
            return std::norm(sum);
        };
        double low = std::max(rate / samples.size(), fundamentalHz - spectrum.resolutionHz * 0.5);
        double high = std::min(rate * 0.499999, fundamentalHz + spectrum.resolutionHz * 0.5);
        if (high > low) {
            constexpr double golden = 0.6180339887498948;
            double a = high - golden * (high - low), b = low + golden * (high - low);
            double ea = energy(a), eb = energy(b);
            for (int step = 0; step < 24; ++step) {
                if (ea > eb) {
                    high = b;
                    b = a;
                    eb = ea;
                    a = high - golden * (high - low);
                    ea = energy(a);
                } else {
                    low = a;
                    a = b;
                    ea = eb;
                    b = low + golden * (high - low);
                    eb = energy(b);
                }
            }
            fundamentalHz = (low + high) * 0.5;
        }
    }
    result.fundamentalHz = fundamentalHz;
    if (fundamentalHz >= rate / 2) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "基频必须低于奈奎斯特频率（采样率的一半）。");
        return result;
    }
    if (samples.size() * fundamentalHz / rate < 1.95) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "当前分析区间不足约 2 个周期，请增大显示窗口；最多分析最新 8192 点。");
        return result;
    }
    const int order = std::min(maximumOrder, int(std::floor(rate * 0.499999 / fundamentalHz)));
    if (order < 1) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "基频过于接近奈奎斯特频率，无法分离正弦与余弦分量。");
        return result;
    }
    const int columns = 1 + 2 * order, n = int(valid.size());
    if (n < 3 * columns) {
        result.error = QCoreApplication::translate("HarmonicDecomposition", "样本相对谐波次数不足，请减少次数或增加数据。");
        return result;
    }
    QVector<QVector<double>> q(columns, QVector<double>(n));
    QVector<QVector<double>> r(columns, QVector<double>(columns, 0));
    QVector<double> projection(columns);
    // 每个采样点只计算一次 sin/cos，再递推各次谐波。
    // 提前分离 Qt 的共享数组，用连续内存做 QR，避免内层循环反复触发 detach 检查。
    QVector<double *> basis(columns);
    for (int j = 0; j < columns; ++j)
        basis[j] = q[j].data();
    const int *indices = valid.constData();
    const float *input = samples.data();
    for (int row = 0; row < n; ++row) {
        basis[0][row] = 1;
        const double angle = 2 * pi * fundamentalHz * indices[row] / rate;
        const double c = std::cos(angle), s = std::sin(angle);
        double cosine = 1, sine = 0;
        for (int k = 1; k <= order; ++k) {
            const double nextCosine = cosine * c - sine * s;
            sine = sine * c + cosine * s;
            cosine = nextCosine;
            basis[2 * k - 1][row] = cosine;
            basis[2 * k][row] = sine;
        }
    }
    // 保留二次正交化，精度要求与原算法相同。
    for (int j = 0; j < columns; ++j) {
        double *current = basis[j];
        for (int pass = 0; pass < 2; ++pass)
            for (int k = 0; k < j; ++k) {
                const double *previous = basis[k];
                double dot = 0;
                for (int row = 0; row < n; ++row)
                    dot += previous[row] * current[row];
                r[k][j] += dot;
                for (int row = 0; row < n; ++row)
                    current[row] -= dot * previous[row];
            }
        double norm = 0;
        for (int row = 0; row < n; ++row)
            norm += current[row] * current[row];
        norm = std::sqrt(norm);
        if (norm < std::sqrt(double(n)) * 1e-7) {
            result.error = QCoreApplication::translate("HarmonicDecomposition", "数据不足以区分这些分量，请调整窗口、基频或次数。");
            return result;
        }
        r[j][j] = norm;
        double dot = 0;
        for (int row = 0; row < n; ++row) {
            current[row] /= norm;
            dot += current[row] * input[indices[row]];
        }
        projection[j] = dot;
    }
    QVector<double> coefficients(columns);
    for (int j = columns - 1; j >= 0; --j) {
        double value = projection[j];
        for (int k = j + 1; k < columns; ++k)
            value -= r[j][k] * coefficients[k];
        coefficients[j] = value / r[j][j];
    }
    result.components.append({0, 0, coefficients[0], 0});
    for (int k = 1; k <= order; ++k)
        result.components.append({k, k * fundamentalHz, coefficients[2 * k - 1], coefficients[2 * k]});
    return result;
}
} // namespace HarmonicDecomposition
