#pragma once

#include <QObject>

class ChannelStore;

// 所有波形图共用的时间窗口：显示最近多少帧、是否暂停。
// 几个图读的是同一个对象，算出来的是同一段数据，横轴自然同步，不用互相通知
class TimeWindow : public QObject
{
    Q_OBJECT

public:
    // 这次该画缓冲区里的哪一段：第 first 帧起的 count 帧
    struct Range
    {
        qsizetype first = 0;
        qsizetype count = 0;
        qint64 firstFrameNumber = 0;  // 这一段第一帧的编号(从连接开始数)，横轴刻度用
    };

    explicit TimeWindow(ChannelStore *store, QObject *parent = nullptr);

    qsizetype size() const { return m_size; }
    void setSize(qsizetype frames);

    // 暂停：画面停在暂停那一刻，数据照样接收
    bool isPaused() const { return m_paused; }
    void setPaused(bool paused);

    Range currentRange() const;

signals:
    void changed();

private:
    ChannelStore *m_store;
    qsizetype m_size = 5000;
    bool m_paused = false;
    qint64 m_pausedTotal = 0;  // 暂停那一刻一共收到了多少帧
};
