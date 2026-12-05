#include "data/signalops.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.14159265358979323846;
}  // namespace

SignalState::SignalState(Kind kind, int window)
    : m_kind(kind)
    , m_peak(kNaN)
{
    if (usesWindow(kind)) {
        m_n = qBound(1, window, kind == PeakFrequency || kind == FftAmplitude ? kMaxFftWindow : kMaxWindow);
        m_buffer.assign(size_t(m_n), 0.0);
    }
}

bool SignalState::usesWindow(Kind kind)
{
    switch (kind) {
    case Average:
    case Rms:
    case WindowMax:
    case WindowMin:
    case Delay:
    case PeakFrequency:
    case FftAmplitude:
        return true;
    default:
        return false;
    }
}

void SignalState::reset()
{
    std::fill(m_buffer.begin(), m_buffer.end(), 0.0);
    m_pos = m_count = m_sinceExact = m_sinceFft = 0;
    m_sum = m_y = m_prev = 0.0;
    m_p = 1.0;
    m_started = false;
    m_index = 0;
    m_extreme.clear();
    m_rng.seed(12345u);
    m_spectrum = {};
    m_peak = kNaN;
}

void SignalState::push(double x)
{
    m_buffer[size_t(m_pos)] = x;
    m_pos = (m_pos + 1) % m_n;
    m_count = qMin(m_count + 1, m_n);
}

double SignalState::step(double x, double p1, double p2, double dt, double sampleRate)
{
    if (m_kind != Noise && std::isnan(x))  // 没有值的帧不进状态，输出沿用
        return current();
    switch (m_kind) {
    case LowPass:
        if (!m_started) {
            m_y = x;
            m_started = true;
        } else if (dt > 0 && p1 > 0) {
            const double rc = 1.0 / (2.0 * kPi * p1);
            m_y += dt / (rc + dt) * (x - m_y);
        }
        return m_y;
    case HighPass:
        if (!m_started) {
            m_y = 0.0;
            m_prev = x;
            m_started = true;
            return m_y;
        }
        if (dt > 0 && p1 > 0) {
            const double rc = 1.0 / (2.0 * kPi * p1);
            m_y = rc / (rc + dt) * (m_y + x - m_prev);
        }
        m_prev = x;
        return m_y;
    case Smooth: {
        const double a = qBound(0.0, p1, 1.0);
        if (!m_started) {
            m_y = x;
            m_started = true;
        } else if (!std::isnan(a)) {
            m_y += a * (x - m_y);
        }
        return m_y;
    }
    case SmoothHigh: {
        const double a = qBound(0.0, p1, 1.0);
        if (!m_started) {
            m_started = true;
            m_y = 0.0;
        } else if (!std::isnan(a)) {
            m_y = a * (m_y + x - m_prev);
        }
        m_prev = x;
        return m_y;
    }
    case Average:
    case Rms: {
        const double v = m_kind == Rms ? x * x : x;
        if (m_count == m_n)
            m_sum -= m_buffer[size_t(m_pos)];
        push(v);
        m_sum += v;
        if (++m_sinceExact >= m_n) {  // 每满一圈重新求和，累加误差不会越积越大
            m_sinceExact = 0;
            m_sum = 0.0;
            for (int i = 0; i < m_count; ++i)
                m_sum += m_buffer[size_t(i)];
        }
        m_started = true;
        return current();
    }
    case WindowMax:
    case WindowMin:
        while (!m_extreme.empty()
               && (m_kind == WindowMax ? m_extreme.back().second <= x : m_extreme.back().second >= x))
            m_extreme.pop_back();
        m_extreme.emplace_back(m_index, x);
        while (m_extreme.front().first <= m_index - m_n)
            m_extreme.pop_front();
        ++m_index;
        m_started = true;
        return m_extreme.front().second;
    case Delay: {
        const double out = m_count == m_n ? m_buffer[size_t(m_pos)] : (m_count > 0 ? m_buffer[0] : x);
        push(x);
        m_started = true;
        m_y = out;
        return out;
    }
    case Derivative:
        if (!m_started) {
            m_started = true;
            m_prev = x;
            m_y = 0.0;
            return m_y;
        }
        if (dt > 0)
            m_y = (x - m_prev) / dt;
        m_prev = x;
        return m_y;
    case Integral:
        if (!m_started) {
            m_started = true;
            m_prev = x;
            m_y = 0.0;
            return m_y;
        }
        m_y += (x + m_prev) * 0.5 * dt;
        m_prev = x;
        return m_y;
    case Accumulate:
        m_started = true;
        m_y += x;
        return m_y;
    case Kalman: {
        const double q = std::isnan(p1) ? 1e-3 : p1;
        const double r = std::isnan(p2) ? 0.1 : p2;
        if (!m_started) {
            m_started = true;
            m_y = x;
            m_p = 1.0;
            return m_y;
        }
        m_p += q;
        const double k = (m_p + r) != 0.0 ? m_p / (m_p + r) : 0.0;
        m_y += k * (x - m_y);
        m_p *= 1.0 - k;
        return m_y;
    }
    case PeakFrequency:
    case FftAmplitude: {
        push(x);
        m_started = true;
        const int hop = qMax(1, m_n / 8);  // 每进来 1/8 窗口重算一次频谱，中间沿用
        if (m_count == m_n && (++m_sinceFft >= hop || m_spectrum.sampleCount == 0)) {
            m_sinceFft = 0;
            m_samples.resize(size_t(m_n));
            for (int i = 0; i < m_n; ++i)
                m_samples[size_t(i)] = float(m_buffer[size_t((m_pos + i) % m_n)]);
            m_spectrum = Spectrum::compute(m_samples, sampleRate);
            const Spectrum::Peak found = Spectrum::findPeak(m_spectrum);
            m_peak = found.amplitude > 0 ? found.frequency : kNaN;
        }
        if (m_kind == PeakFrequency)
            return m_peak;
        if (m_spectrum.sampleCount == 0 || m_spectrum.binHz <= 0 || m_spectrum.amplitude.empty())
            return kNaN;
        const long bin = std::lround(p1 / m_spectrum.binHz);
        return bin >= 0 && bin < long(m_spectrum.amplitude.size()) ? double(m_spectrum.amplitude[size_t(bin)]) : kNaN;
    }
    case Noise: {
        std::uniform_real_distribution<double> uniform(-1.0, 1.0);
        return (std::isnan(p1) ? 1.0 : p1) * uniform(m_rng);
    }
    }
    return kNaN;
}

double SignalState::current() const
{
    if (!m_started)
        return kNaN;
    switch (m_kind) {
    case Average:
        return m_count > 0 ? m_sum / m_count : kNaN;
    case Rms:
        return m_count > 0 ? std::sqrt(qMax(0.0, m_sum) / m_count) : kNaN;
    case WindowMax:
    case WindowMin:
        return m_extreme.empty() ? kNaN : m_extreme.front().second;
    case PeakFrequency:
        return m_peak;
    case FftAmplitude:
        return kNaN;
    default:
        return m_y;
    }
}
