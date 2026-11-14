#include "comm/replaysource.h"

#include <QFileInfo>
#include <QTimer>

#include <cmath>
#include <limits>

ReplaySource::ReplaySource(QObject *parent)
    : DataSource(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);  // 每段放完再按下一段的时间重新定时
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &ReplaySource::playNext);
}

bool ReplaySource::open(const QString &path, double speed, bool loop)
{
    close();
    QString error;
    m_metadata = QJsonObject();
    if (!Recording::load(path, &m_chunks, &error, &m_metadata, &m_markers)) {
        if (m_chunks.isEmpty()) {
            emit errorOccurred(tr("回放打不开 %1：%2").arg(QFileInfo(path).fileName(), error));
            return false;
        }
        emit notice(error);  // 结尾坏了：前面的照样放
    }
    if (m_chunks.isEmpty()) {
        emit errorOccurred(tr("录制文件里没有可回放的原始数据"));
        return false;
    }
    m_name = QFileInfo(path).fileName();
    m_speed = std::isfinite(speed) ? qMax(0.0, speed) : 1.0;
    m_loop = loop;
    m_next = 0;
    m_clockOriginMs = m_chunks.first().timeMs;
    m_seeking = false;
    m_open = true;
    emit opened();
    m_clock.start(); // 文件加载和 opened 中的界面重置不计入回放时长；第一段仍立即播放。
    scheduleNext();
    return true;
}

void ReplaySource::scheduleNext()
{
    if (!m_open)
        return;
    if (m_seeking) { m_timer->start(0); return; }
    if (m_next >= m_chunks.size()) {
        if (m_loop) {
            m_next = 0;
            m_clockOriginMs = m_chunks.first().timeMs;
            m_clock.start();
            emit notice(tr("回放完一遍，从头再放"));
        } else {
            emit notice(tr("回放完了"));
            close();
            return;
        }
    }
    if (!m_open || m_seeking) return; // notice 的接收方可能关闭或重新定位了回放。
    // 对齐本轮播放的绝对截止时间，而不是在 bytesReceived 的处理耗时后再等完整间隔。
    // 已经过期的片段只等 0 ms，仍逐个保留时间边界，并让事件循环有机会处理界面。
    const double wait = qBound(0.0, std::ceil(remainingDelayMs()), double(std::numeric_limits<int>::max()));
    m_timer->start(int(wait));
}

double ReplaySource::remainingDelayMs() const
{
    if (m_speed <= 0.0) return 0.0;
    const double recorded = qMax(0.0, double(m_chunks.at(m_next).timeMs) - double(m_clockOriginMs));
    return recorded / m_speed - double(m_clock.nsecsElapsed()) / 1000000.0;
}

void ReplaySource::playNext()
{
    if (!m_open) return;
    if (m_seeking && (m_next >= m_chunks.size() || m_chunks.at(m_next).timeMs > m_seekTarget)) {
        m_seeking = false;
        m_clockOriginMs = m_seekTarget;
        m_clock.start(); // 重建完成后从目标时刻重新计时，不追赶重建阶段已经过去的墙钟时间。
        emit seekFinished(m_seekTarget);
        scheduleNext();
        return;
    }
    if (m_next >= m_chunks.size()) return;
    if (!m_seeking && remainingDelayMs() > 0.0) {
        scheduleNext(); // 超长间隔分段定时，或者定时器提前唤醒时，不能提前发下一段。
        return;
    }
    // 不等的模式下(或者很多段挤在同一毫秒)：一次把到点的都放掉，免得定时器跑一万次
    QByteArray batch;
    const quint32 now = m_chunks.at(m_next).timeMs;
    // 最快回放也保留时间边界，虚拟通道才能按录制时间计算，而不是按机器运行速度计算。
    while (m_next < m_chunks.size() && m_chunks.at(m_next).timeMs == now && batch.size() < 65536)
        batch += m_chunks.at(m_next++).data;
    m_timestampSeconds = m_metadata.value(QStringLiteral("virtualTimeOrigin")).toDouble()
                         + double(now) / 1000.0;
    emit bytesReceived(batch);
    scheduleNext();
}

bool ReplaySource::seekToMs(quint32 timeMs)
{
    if (m_chunks.isEmpty()) return false;
    m_timer->stop();
    m_next = 0;
    m_seekTarget = timeMs;
    m_seeking = true;
    m_open = true;
    emit opened(); // 先重置解码器、通道和脚本状态，再从头重建到目标时间。
    scheduleNext();
    return true;
}

int ReplaySource::progressPercent() const
{
    return m_chunks.isEmpty() ? 0 : int(100 * m_next / m_chunks.size());
}

void ReplaySource::close()
{
    if (!m_open)
        return;
    m_open = false;
    m_seeking = false;
    m_timer->stop();
    emit closed();
}

qint64 ReplaySource::write(const QByteArray &)
{
    emit errorOccurred(tr("回放时没有真设备，发不出去"));
    return -1;
}

QString ReplaySource::description() const
{
    const QString speed = m_speed <= 0.0 ? tr("最快") : tr("%1 倍速").arg(m_speed);
    return tr("回放 %1 · %2%3").arg(m_name, speed, m_loop ? tr(" · 循环") : QString());
}
