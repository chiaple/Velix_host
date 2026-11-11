#include "analysis/threephase.h"

#include <algorithm>
#include <cmath>

namespace ThreePhase {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSqrt3 = 1.7320508075688772;
} // namespace

Vector clarke(double a, double b, double c)
{
    // 等幅值 Clarke：不假设 a + b + c = 0(有零序分量时也不会把它算进矢量里)
    return {(2.0 / 3.0) * (a - 0.5 * (b + c)), (b - c) / kSqrt3};
}

std::array<double, 3> inverseClarke(const Vector &v)
{
    return {v.alpha, -0.5 * v.alpha + 0.5 * kSqrt3 * v.beta, -0.5 * v.alpha - 0.5 * kSqrt3 * v.beta};
}

int closestAngle(const std::vector<Vector> &trail, double target, size_t lookback)
{
    if (trail.empty())
        return -1;
    const size_t first = trail.size() > lookback ? trail.size() - lookback : 0;
    int best = int(trail.size()) - 1;
    double bestDistance = 1e9;
    for (size_t i = trail.size(); i-- > first;) {
        double distance = std::remainder(std::atan2(trail[i].beta, trail[i].alpha) - target, 2.0 * kPi);
        distance = std::abs(distance);
        if (distance < bestDistance - 1e-12) {
            bestDistance = distance;
            best = int(i);
        }
    }
    return best;
}

Vector atAngle(const std::vector<Vector> &trail, double target, size_t lookback)
{
    if (trail.empty())
        return {};
    const size_t first = trail.size() > lookback ? trail.size() - lookback : 0;
    for (size_t i = trail.size() - 1; i > first; --i) {
        const Vector &from = trail[i - 1];
        const Vector &to = trail[i];
        const double start = std::atan2(from.beta, from.alpha);
        const double step = std::remainder(std::atan2(to.beta, to.alpha) - start, 2.0 * kPi);
        const double offset = std::remainder(target - start, 2.0 * kPi);
        if (std::abs(step) < 1e-12)
            continue;
        const double t = offset / step;
        if (t >= 0.0 && t <= 1.0)
            return {from.alpha + (to.alpha - from.alpha) * t, from.beta + (to.beta - from.beta) * t};
    }
    return trail[size_t(closestAngle(trail, target, lookback))];
}

Result analyze(const std::vector<float> &a, const std::vector<float> &b, const std::vector<float> &c,
               double sampleRate)
{
    Result result;
    const size_t n = std::min({a.size(), b.size(), c.size()});
    double squares[3] = {0, 0, 0};
    double turned = 0.0;  // 矢量一共转了多少弧度(展开的，不在 ±π 处跳)
    bool hasPrevious = false;
    double previousAngle = 0.0;
    double peak = 0.0;
    result.trail.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(a[i]) || !std::isfinite(b[i]) || !std::isfinite(c[i]))
            continue;
        const double va = a[i], vb = b[i], vc = c[i];
        squares[0] += va * va;
        squares[1] += vb * vb;
        squares[2] += vc * vc;
        ++result.count;
        const Vector v = clarke(va, vb, vc);
        result.trail.push_back(v);
        const double length = std::hypot(v.alpha, v.beta);
        peak = std::max(peak, length);
        const double angle = std::atan2(v.beta, v.alpha);
        if (hasPrevious) {
            double step = angle - previousAngle;
            if (step > kPi)
                step -= 2.0 * kPi;
            else if (step < -kPi)
                step += 2.0 * kPi;
            turned += step;
        }
        previousAngle = angle;
        hasPrevious = true;
        result.latest = v;
    }
    if (result.count == 0)
        return result;
    double sum = 0.0;
    for (int p = 0; p < 3; ++p) {
        result.rms[p] = std::sqrt(squares[p] / result.count);
        sum += result.rms[p];
    }
    const double mean = sum / 3.0;
    const double high = std::max({result.rms[0], result.rms[1], result.rms[2]});
    const double low = std::min({result.rms[0], result.rms[1], result.rms[2]});
    result.imbalance = mean > 0.0 ? (high - low) / mean : 0.0;
    result.magnitude = std::hypot(result.latest.alpha, result.latest.beta);
    // 转了不到半圈、或者矢量几乎是 0(停机)时不报频率，免得噪声算出一个乱跳的数
    if (sampleRate > 0.0 && result.count > 1 && std::abs(turned) > kPi && peak > 1e-9)
        result.frequency = turned / (2.0 * kPi) * sampleRate / double(result.count - 1);
    return result;
}

} // namespace ThreePhase
