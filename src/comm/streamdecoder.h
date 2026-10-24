#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>

#include "comm/justfloatparser.h"
#include "comm/textlineparser.h"

// 混合流分离：同一条字节流里可能同时有二进制波形帧、文字回复、FireWater 数字行，
// 每收到一批字节，就轮流问各个解析器"开头这段是不是你的"，把消息一条条切出来：
//   数据帧 -> framesDecoded，文字 -> textReceived，通道描述 -> channelInfoReceived
//
// 几个解析器都说"是"时怎么选：
//   1. 有 Strong(确定)的，选它
//   2. 都是 Weak(可能)，选最短的：先把短的那条切走，剩下的还能继续判断
//   3. 都不是，但有人说数据没收全：先停下等下一批
//   4. 谁都不认识：跳过开头一个字节，计入"未识别字节"
class StreamDecoder : public QObject
{
    Q_OBJECT

public:
    enum class Mode {
        Auto,           // 自动识别所有格式
        JustFloatOnly,  // 只认 JustFloat，其它都算未识别
        TextOnly,       // 只认文字行和 FireWater
    };

    // 累计统计，界面每秒取一次，前后相减算速率
    struct Stats
    {
        qint64 bytes = 0;
        qint64 frames = 0;
        qint64 lines = 0;
        qint64 unknownBytes = 0;
    };

    explicit StreamDecoder(QObject *parent = nullptr);

    void setMode(Mode mode);
    Mode mode() const { return m_mode; }

    // 重新连接时调用：清掉缓冲区里的半截数据和 JustFloat 锁定的通道数
    void reset();
    // 只扔掉缓冲区里的半截数据，锁定的通道数留着。
    // 传文件前用：设备一直发的 "CCC" 没有换行，攒在缓冲区里，不扔掉会跟传完后的第一行粘在一起
    void discardPending();

    void feed(QByteArrayView bytes);

    const Stats &stats() const { return m_stats; }
    int lockedChannels() const { return m_justFloat.lockedChannels(); }

signals:
    // 一次 feed 里解析出的所有数据帧一起发出，2 Mbps 下每秒上万帧，逐帧发信号太浪费
    void framesDecoded(const QList<QList<float>> &frames);
    void textReceived(const QString &line);
    void channelInfoReceived(const QList<ChannelMeta> &channels);

private:
    QList<ProtocolParser *> activeParsers();

    JustFloatParser m_justFloat;
    TextLineParser m_textLine;
    Mode m_mode = Mode::Auto;
    QByteArray m_buffer;  // 还没解析完的字节
    Stats m_stats;
};
