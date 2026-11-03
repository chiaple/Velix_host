#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>

class ChannelStore;

// 实测帧率：看最近几秒一共收到多少帧，算出平均每秒多少帧。频谱的横轴(Hz)靠它换算。
//
// 只用长时间的平均值，不看每一帧是什么时候到的：USB 转串口是攒一包发一包，
// 单看一帧的到达时刻会抖好几毫秒；但 5 秒平均下来，抖动摊得很小
// (比如 1250 帧/秒，5 秒差一包十几帧，误差 0.3%)。
// 设备丢帧也不影响频谱的频率：这里数的是实际收到的帧，跟频谱用的数据是同一批
class FrameRateMeter : public QObject
{
    Q_OBJECT

public:
    explicit FrameRateMeter(ChannelStore *store, QObject *parent = nullptr);

    // 每秒多少帧，还没测出来是 0。数据停了保持最后测到的值，暂停后看频谱也有数
    double rate() const { return m_rate; }

    // 数据还在来吗：最近 kReceivingMs 毫秒里收到过新帧。数据停了、断开了就是 false
    // (rate() 那时还保持着最后的值，但已经不能拿来跟现在比了)
    static constexpr qint64 kReceivingMs = 2000;
    bool isReceiving() const { return m_lastChangeMs >= 0 && m_lastSampleMs - m_lastChangeMs <= kReceivingMs; }

    // 是不是"连续数据"：最近 kStreamingMs 毫秒里，每次采样(0.2 秒一次)都有新帧。
    // 波形设备一开始发就源源不断；终端输出、偶尔打印的数字行来一阵停一阵，中间有空档就从头算。
    // 「Δt」跟实测比之前先看这个：零散数据算出来的"间隔"没意义，不该提示 Δt 不对
    static constexpr qint64 kStreamingMs = 2000;
    bool isStreaming() const { return m_streamStartMs >= 0 && m_lastSampleMs - m_streamStartMs >= kStreamingMs; }

    // 记一笔"到第 ms 毫秒时一共收到 totalFrames 帧"。
    // 内部定时器每 200 ms 调一次；单元测试直接调它，自己编时间，不用真等
    void addSample(qint64 ms, qint64 totalFrames);

private:
    struct Sample
    {
        qint64 ms;
        qint64 frames;
    };

    ChannelStore *m_store;
    QElapsedTimer m_clock;
    QList<Sample> m_history;  // 最近几秒里帧数有变化的时刻
    qint64 m_lastFrames = 0;
    qint64 m_lastSampleMs = 0;   // 最近一次 addSample 的时刻
    qint64 m_lastChangeMs = -1;  // 最近一次帧数有变化(收到新帧)的时刻，-1 = 还没收到过
    qint64 m_streamStartMs = -1; // 这一段"每次采样都有新帧"从什么时候开始，-1 = 现在没有
    double m_rate = 0.0;
};
