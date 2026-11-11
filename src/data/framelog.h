#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>

#include <deque>

// 最近收到的几百条消息的原始字节和解析结果，给工作台的「协议帧」控件看：
// 每一帧原来是哪些字节、按哪种协议解析出了什么值、哪些字节被丢掉了、为什么。
//
// 解码器(StreamDecoder)解析的时候往这里记，控件每秒来取几次新的。
// 每帧都拷一份原始字节有开销，所以只在有控件在看(users > 0)时才记。
// 是 QObject 只为了让控件用 QPointer 拿着它：程序退出时它可能比控件先删掉
class FrameLog : public QObject
{
    Q_OBJECT

public:
    explicit FrameLog(QObject *parent = nullptr) : QObject(parent) {}

    enum class Kind {
        Frame,      // 一帧数据
        Text,       // 一行文字
        Info,       // #CH、#DT 这类描述行
        Discarded,  // 格式像，但不能信(校验不对、帧尾不对、通道数对不上)
        Unknown,    // 谁都认不出的字节(连着的合成一条)
    };

    struct Record
    {
        qint64 sequence = 0;  // 第几条(从 1 数，清空后接着数)，控件靠它知道哪些是新的
        qint64 msecs = 0;     // 收到的时间(从 1970 年起的毫秒)
        Kind kind = Kind::Frame;
        QString source;       // 按什么解析的：JustFloat、FireWater、文字、自定义协议的名字……
        QByteArray raw;       // 原始字节(太长的只留开头 kMaxRawBytes 个)
        qsizetype length = 0; // 实际有多少字节
        QList<float> values;  // Frame：解析出的值
        QString note;         // Discarded：为什么丢掉；Text / Info：那一行文字
    };

    static constexpr int kCapacity = 500;
    static constexpr int kMaxRawBytes = 1024;

    // 有几个控件在看。0 个时 add 什么都不做
    void acquire() { ++m_users; }
    void release() { m_users = qMax(0, m_users - 1); }
    bool isActive() const { return m_users > 0; }

    void add(Record record);
    void clear() { m_records.clear(); }
    // 第 sequence 条之后的(不含)，最多 kCapacity 条。传 0 拿全部
    QList<Record> since(qint64 sequence) const;
    qint64 lastSequence() const { return m_next - 1; }

private:
    std::deque<Record> m_records;
    qint64 m_next = 1;
    int m_users = 0;
};
