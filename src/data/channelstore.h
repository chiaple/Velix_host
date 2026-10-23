#pragma once

#include <QColor>
#include <QObject>
#include <QString>

#include <vector>

#include "comm/protocolparser.h"
#include "data/ringbuffer.h"

// 通道数据中心：所有通道的名称、单位、颜色，以及每个通道最近的数据。
// 波形、通道列表，以及以后的数值、仪表盘等控件，都从这里读数据。
// 哪个图显示哪些通道不归这里管，由各个波形图自己记住。
//
// 所有通道的缓冲区始终一样长：一帧数据给每个通道各存一个值，
// 这一帧没带到的通道存 NaN(画波形时跳过)，这样同一个下标在各通道里就是同一时刻
class ChannelStore : public QObject
{
    Q_OBJECT

public:
    static constexpr int kMaxChannels = 64;

    struct Channel
    {
        QString name;
        QString unit;
        QColor color;
        RingBuffer<float> samples;
    };

    explicit ChannelStore(qsizetype capacity = 200000, QObject *parent = nullptr);

    int count() const { return int(m_channels.size()); }
    const Channel &channel(int index) const { return m_channels[size_t(index)]; }

    // 缓冲区最多存多少帧，以及现在存了多少帧(不超过容量)
    qsizetype capacity() const { return m_capacity; }
    qsizetype bufferedFrames() const;
    // 从开始到现在一共收到多少帧，波形横轴的编号用它
    qint64 totalFrames() const { return m_totalFrames; }

    void appendFrames(const QList<QList<float>> &frames);
    void applyMeta(const QList<ChannelMeta> &meta);
    void clear();  // 清空数据，保留通道
    void reset();  // 连通道一起删掉，从零开始(换了一种数据源时用)

signals:
    void channelsChanged();  // 通道数量、名称、单位变了，或者数据被清空

private:
    void ensureChannels(int count);

    std::vector<Channel> m_channels;
    qsizetype m_capacity;
    qint64 m_totalFrames = 0;
};
