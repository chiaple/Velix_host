#pragma once

#include <QObject>

class ChannelStore;

// 所有波形图共用的时间窗口：显示最近多少帧、是否暂停、暂停时往回翻了多少。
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
        qint64 scrolledBack = 0;      // 实际往回翻了多少帧(翻到最老的数据就停住)
    };

    static constexpr qsizetype kMinSize = 10;  // 横轴最少显示多少帧，再放大就没意义了

    explicit TimeWindow(ChannelStore *store, QObject *parent = nullptr);

    // 显示多少帧，限制在 kMinSize ~ 缓冲区容量之间
    qsizetype size() const { return m_size; }
    void setSize(qsizetype frames);

    // 暂停：画面停在暂停那一刻，数据照样接收；继续时回到最新
    bool isPaused() const { return m_paused; }
    void setPaused(bool paused);

    // 暂停时翻看历史：正数往更早的数据翻，负数往更新的数据翻。没暂停时不起作用
    void scrollBy(qint64 frames);

    // 时间轴滑块用：最多能往回翻多少帧(窗口左边碰到最老的数据)，以及直接跳到往回第几帧
    qint64 maxScrollBack() const;
    void setScrollBack(qint64 frames);

    Range currentRange() const;

signals:
    void changed();

private:
    ChannelStore *m_store;
    qsizetype m_size = 5000;
    bool m_paused = false;
    qint64 m_pausedTotal = 0;  // 暂停那一刻一共收到了多少帧
    qint64 m_scrollBack = 0;   // 暂停后往回翻了多少帧
};
