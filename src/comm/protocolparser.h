#pragma once

#include <QByteArrayView>
#include <QList>
#include <QString>

#include "comm/imageframe.h"

// 设备用 "#CH 名称[单位],..." 描述的一个通道
struct ChannelMeta
{
    QString name;
    QString unit;
};

// 解析器从字节流里解析出的一条消息
struct Message
{
    enum class Kind {
        Frame,        // 一帧数据：每个通道一个值
        Text,         // 一行文字：显示到命令行
        ChannelInfo,  // 设备发来的通道名称和单位
        FrameInterval,  // 设备发来的每帧间隔(#DT 100us)
        DeviceId,       // 设备发来的代号(#ID 电机板v2)：上位机按代号套用用户存的通道名、单位
        StaticValues,   // 静态通道(#VAL 模式=2,故障码=1)：channels 是名字 / 单位，values 是值，变了才发
        Discarded,    // 格式上像，但不能信(比如通道数对不上的一帧)：吃掉这些字节，计入"未识别"
        Consumed,     // 认得、有用，但不出数(心跳、应答、只更新解析器内部状态的语句)：吃掉，不计入"未识别"
        Image,        // 一张图(VXIM 图像帧)
    };

    Kind kind = Kind::Text;
    QList<float> values;          // Frame 用
    QString text;                 // Text 用；文字行解析出来的其它几种(数字行、#CH、#DT)也带着原文，命令行照样显示
    QList<ChannelMeta> channels;  // ChannelInfo 用
    double intervalUs = 0.0;      // FrameInterval 用：每帧多少微秒
    QString deviceId;             // DeviceId 用：代号(去掉前后空白)
    ImageFrame image;             // Image 用
};

// probe() 的判断结果
struct Match
{
    enum Status {
        NoMatch,   // 开头这段肯定不是我的格式
        NeedMore,  // 可能是，但数据还没收全
        Weak,      // 是，但不排除也像别的格式
        Strong,    // 肯定是
    };

    Status status = NoMatch;
    qsizetype length = 0;  // Weak / Strong 时，这条消息占多少字节
};

// 解析器接口。每种协议格式写一个子类，StreamDecoder 轮流问它们"开头这段是不是你的"。
// 以后的自定义协议(读 JSON 描述来解析)也只是再多一个子类
class ProtocolParser
{
public:
    virtual ~ProtocolParser() = default;  // 有虚函数的基类，析构函数也要是虚的

    // 看 data 开头能不能解析出一条消息。只判断，不改变解析器状态(所以是 const)
    virtual Match probe(QByteArrayView data) const = 0;

    // probe() 的结果被采用后调用：把开头 length 个字节真正解析成消息
    virtual Message take(QByteArrayView data, qsizetype length) = 0;

    // 谁都不认识开头的字节时，解码器问：从开头算起，至少几个字节肯定不是这种格式的开头(probe 一定是 NoMatch)。
    // 解码器跳过所有解析器都同意的那么多字节，不用一个字节一个字节地重新 probe。
    // 默认 1(只敢跳一个)。JustFloat 这类要往后找帧尾的格式，一大段认不出的数据(比如只认 JustFloat 时收到图像帧)
    // 每个字节都重新往后找几百字节，主线程会被拖慢，所以算出能跳多远
    virtual qsizetype skippableBytes(QByteArrayView data) const
    {
        Q_UNUSED(data);
        return 1;
    }

    // 重新连接时清掉记住的状态(比如 JustFloat 锁定的通道数)
    virtual void reset() {}
    // 不完整消息最多允许等待多少字节。各解析器按协议声明，避免长帧被通用上限截断。
    virtual qsizetype maxPendingBytes() const { return 4096; }
    // 是不是按文字行解析的(自定义协议的文本模板)：是的话，没换行的半截文字停一会儿也先显示出来，
    // 终端模式下也照样显示，跟内置的文字行一样
    virtual bool producesText() const { return false; }
    // 「协议帧」控件里显示的协议名(JustFloat、自定义协议的名字)。文字行按内容分(文字、FireWater、#CH)，由解码器定
    virtual QString displayName() const { return {}; }
};
