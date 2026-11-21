#pragma once

#include <QHash>
#include <QList>
#include <QString>

#include <functional>

#include "comm/canbus.h"

// .dbc 文件(CAN 数据库)：哪个 ID 的报文里哪几位是什么信号、怎么换算成物理值(系数、偏移、单位)。
// 只读用得上的部分：BO_(报文)和 SG_(信号，含复用 M / m1)，其余(节点、注释、值表……)跳过
class Dbc
{
public:
    struct Signal
    {
        QString name;
        QString unit;
        int startBit = 0;
        int length = 1;
        bool intel = true;     // @1 小端(Intel)，@0 大端(Motorola)
        bool isSigned = false;
        double factor = 1.0;
        double offset = 0.0;
        bool multiplexor = false;  // M：这条报文用它区分后面哪些信号有效
        int multiplexValue = -1;   // m3：复用值等于 3 时才有效；-1 = 一直有效
        int channel = -1;          // 在 channels() 里是第几个
    };
    struct Message
    {
        quint32 id = 0;
        bool extended = false;
        QString name;
        QList<Signal> signalList;
    };

    // 读 .dbc 的内容。一条可用的报文都没有算失败
    bool parse(const QString &text, QString *error = nullptr);
    bool load(const QString &path, QString *error = nullptr);

    const QList<Message> &messages() const { return m_messages; }
    // 所有信号排成通道(报文顺序、信号顺序)。名字重复时写成「报文.信号」
    struct Channel
    {
        QString name;
        QString unit;
    };
    const QList<Channel> &channels() const { return m_channels; }
    // 这一帧对应哪条报文，把里面有效的信号逐个交给 write(第几个通道, 物理值)。不认识的 ID 返回 false
    bool decode(const Can::Frame &frame, const std::function<void(int channel, double value)> &write) const;

    // 从数据里取一个信号的原始值(没乘系数)，测试也用
    static double rawValue(const Signal &signal, const QByteArray &data, bool *ok = nullptr);

private:
    QList<Message> m_messages;
    QList<Channel> m_channels;
    QHash<quint64, int> m_byId;  // (扩展 << 32 | id) → m_messages 下标
};
