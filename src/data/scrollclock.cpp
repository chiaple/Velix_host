#include "data/scrollclock.h"

#include <algorithm>
#include <cmath>

void ScrollClock::reset(qint64 frames, double nowMs)
{
    m_samples.clear();
    m_latest = std::max<qint64>(0, frames);
    m_anchorFrame = double(m_latest);
    m_anchorMs = m_lastUpdate = nowMs;
    m_velocity = 0;
    m_lastDataMs = m_lastRawDataMs = m_dataOffset = 0;
    m_ready = false;
}

double ScrollClock::position(double nowMs) const
{
    const double elapsed = std::isfinite(nowMs) ? std::max(0.0, nowMs - m_anchorMs) : 0.0;
    // 短录制或稀疏数据不足以估计速率：缓冲时间到了也要显示，不能永远等下一包。
    if (!m_ready && elapsed >= kBufferMs) return double(m_latest);
    return std::clamp(m_anchorFrame + elapsed * m_velocity, 0.0, double(m_latest));
}

void ScrollClock::observe(qint64 frames, double nowMs, double dataMs, double speed)
{
    if (frames < 0 || !std::isfinite(nowMs) || !std::isfinite(dataMs)
        || !std::isfinite(speed) || speed <= 0) return;
    if (frames < m_latest || nowMs < m_anchorMs) {
        reset(frames, nowMs);
        return;
    }
    if (frames == m_latest) return;
    // 先按旧的接收上限取位置，再接纳新一批，避免恢复收包时突然跳过积压数据。
    m_anchorFrame = position(nowMs);
    m_anchorMs = nowMs;
    // 把循环的录制时间接成连续时间，短于缓冲的录制循环也能估计速率。
    if (!m_samples.empty() && dataMs < m_lastRawDataMs)
        m_dataOffset += m_lastRawDataMs - dataMs;
    m_lastRawDataMs = dataMs;
    dataMs += m_dataOffset;
    if (!m_samples.empty() && dataMs - m_lastDataMs > 250.0) {
        m_samples.clear();
        m_ready = false;
        m_velocity = 0; // 原始长停顿照常停止，恢复后重新攒显示缓冲。
    }
    m_latest = frames;
    m_lastDataMs = dataMs;
    if (m_samples.empty() || dataMs - m_samples.back().ms >= 20.0)
        m_samples.push_back({dataMs, frames});
    while (m_samples.size() > 2 && dataMs - m_samples[1].ms >= 1000.0)
        m_samples.pop_front();
    const double span = dataMs - m_samples.front().ms;
    if (span < kBufferMs * speed) return;
    const double nominal = double(frames - m_samples.front().frames) / span * speed;
    if (nominal <= 0) return;
    if (!m_ready) {
        m_ready = true;
        m_velocity = nominal;
        m_lastUpdate = nowMs;
        return;
    }
    const double elapsed = nowMs - m_lastUpdate;
    if (elapsed < 50.0) return;
    m_lastUpdate = nowMs;
    // 速率从较长录制时间跨度估计。缓冲相位只缓慢校正，不能把每包帧数的抖动变成速度变化。
    const double phase = double(frames) - nominal * kBufferMs - m_anchorFrame;
    // 即使界面曾短暂停顿，也不能通过明显加速“追赶”把忽快忽慢重新带回来。
    const double wanted = std::clamp(nominal + phase / 1000.0, nominal * 0.99, nominal * 1.01);
    m_velocity += (wanted - m_velocity) * (1.0 - std::exp(-elapsed / 200.0));
}

double LiveScrollClock::position(double nowMs) const
{
    const double elapsed = nowMs - m_start;
    if (m_duration <= 0 || elapsed >= m_duration)
        return double(m_latest);
    return m_from + (double(m_latest) - m_from) * std::max(0.0, elapsed) / m_duration;
}

void LiveScrollClock::observe(qint64 frames, double nowMs)
{
    if (frames == m_latest) return;
    const double gap = nowMs - m_start;
    // 首包、高频连续收包直接显示。长时间静默后不把停顿当成采样周期。
    if (m_latest <= 0 || frames < m_latest || gap < 16.0) {
        m_duration = 0;
    } else {
        m_from = position(nowMs); // 下一包提前到达时从当前画面续上，避免跳到上一个终点。
        const double period = gap > 2000.0 && m_duration > 0 ? m_duration : gap;
        m_duration = std::min(period, 1000.0);
    }
    m_latest = frames;
    m_start = nowMs;
}

double RemoteScrollClock::position(double nowMs) const
{
    if (m_stepMs <= 0) return double(m_latest);
    const double elapsed = std::max(0.0, nowMs - m_startMs);
    return std::min(double(m_latest), m_anchor + elapsed * m_speed / m_stepMs);
}

void RemoteScrollClock::observe(qint64 frames, double nowMs, double intervalUs, qsizetype buffered)
{
    if (frames <= 0 || buffered <= 0 || !std::isfinite(nowMs) || frames == m_latest) return;
    const bool reset = !m_latest || frames < m_latest || nowMs < m_lastMs;
    const double gap = nowMs - m_lastMs;
    const double before = reset ? 0.0 : position(nowMs);
    const double previousStep = m_stepMs;
    const bool restart = reset || gap > std::max(1500.0, 3 * previousStep);
    if (restart) {
        m_rateFrame = frames;
        m_rateMs = nowMs;
        m_stepMs = 0;
        m_extraMs = 0;
    }
    if (std::isfinite(intervalUs) && intervalUs > 0) {
        m_stepMs = intervalUs / 1000.0;
    } else if (frames > m_rateFrame && nowMs > m_rateMs) {
        // 没有 Δt 时用累计帧数估速，避免拿单个网络包的间隔当作采样间隔。
        const double span = nowMs - m_rateMs;
        if (span >= 250 || (m_stepMs == 0 && span >= 50))
            m_stepMs = span / double(frames - m_rateFrame);
        if (span >= 2000) {
            m_rateMs = nowMs;
            m_rateFrame = frames;
        }
    }
    const double remaining = (double(m_latest) - before) * previousStep;
    m_lastMs = nowMs;
    m_latest = frames;
    if (m_stepMs <= 0) return;

    // 稀疏输入至少另留一个采样间隔，保证两点之间也能连续滚动。
    const double base = m_stepMs >= 40 ? m_stepMs + 50.0 : 50.0;
    const double ahead = (double(frames) - before) * m_stepMs;
    const bool relock = restart || previousStep <= 0 || ahead > base + 1500.0;
    if (relock) {
        const double oldest = double(frames) - double(buffered) + 1;
        m_anchor = std::max({before, oldest, double(frames) - base / m_stepMs});
        m_startMs = nowMs + std::max(0.0, base - (double(frames) - m_anchor) * m_stepMs);
        m_speed = 1;
        m_extraMs = 0;
        return;
    }

    m_anchor = before;
    if (nowMs < m_startMs) return; // 启动/欠载时等待原定开播时刻，不能每次收包都延后
    m_startMs = nowMs;
    if (remaining <= 0 && gap > 0) {
        // 已画到最后一帧。先补足余量，不外推不存在的样本，也不向后倒退。
        // 补帧已带回足够的数据时立即走，单次卡顿不应再额外延迟一包。
        m_extraMs = std::max(m_extraMs, std::clamp(gap - base, 0.0, 250.0));
        m_startMs += std::max(0.0, base + m_extraMs - ahead);
        m_speed = 1;
        return;
    }
    m_extraMs *= std::exp(-gap / 10000.0);
    // 小幅抖动只消耗缓冲。长期相位偏差才缓慢调速，最大 ±1%。
    const double error = ahead - base - m_extraMs;
    const double correction = std::abs(error) < 12 ? 0.0 : std::clamp(error / 5000.0, -0.01, 0.01);
    m_speed += (1.0 + correction - m_speed) * (1.0 - std::exp(-gap / 500.0));
}
