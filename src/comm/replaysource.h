#pragma once

#include <QList>
#include <QElapsedTimer>

#include "comm/datasource.h"

#include <QJsonObject>
#include "comm/recording.h"

class QTimer;

// 回放文件：把录制的 .vxrec 按原来的时间间隔重新"收"一遍，后面的解析、波形、命令行、流程跟真设备完全一样。
// 速度可以调(0.5 倍、2 倍……，0 表示不等，越快越好)；放完可以从头再放
class ReplaySource : public DataSource
{
    Q_OBJECT

public:
    explicit ReplaySource(QObject *parent = nullptr);

    // speed：倍速，0 = 不等直接全放完
    bool open(const QString &path, double speed, bool loop);
    int progressPercent() const;
    const QList<Recording::Marker> &markers() const { return m_markers; }
    bool seekToMs(quint32 timeMs);
    bool isSeeking() const { return m_seeking; }
    double playbackSpeed() const { return m_speed; }
    bool hasPlaybackTiming() const {
        return m_speed > 0 && !m_chunks.isEmpty() && m_chunks.last().timeMs > m_chunks.first().timeMs;
    }

signals:
    void seekFinished(quint32 timeMs);

public:

    void close() override;
    bool isOpen() const override { return m_open; }
    qint64 write(const QByteArray &data) override;  // 回放时发不出去，提示一下
    QString description() const override;
    QJsonObject metadata() const { return m_metadata; }
    double timestampSeconds() const { return m_timestampSeconds; }

private:
    void playNext();
    void scheduleNext();
    double remainingDelayMs() const;

    quint64 m_generation = 0; // 接收回调可关闭、重开或定位，旧调度不能继续操作新会话。
    QTimer *m_timer;
    QList<Recording::Chunk> m_chunks;
    QList<Recording::Marker> m_markers;
    bool m_seeking = false;
    quint32 m_seekTarget = 0;
    QElapsedTimer m_clock; // 单调时钟：解码和界面耗时也算已经播放的时间，不逐段累加等待。
    quint32 m_clockOriginMs = 0;
    qsizetype m_next = 0;  // 下一段要放第几段
    double m_speed = 1.0;
    bool m_loop = false;
    bool m_open = false;
    QString m_name;
    QJsonObject m_metadata;
    double m_timestampSeconds = 0.0;
};
