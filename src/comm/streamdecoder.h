#pragma once

#include <QByteArray>
#include <QList>
#include <QElapsedTimer>
#include <QObject>

#include <memory>
#include <vector>

#include "comm/imageframeparser.h"
#include "comm/justfloatparser.h"
#include "comm/textlineparser.h"

class QTimer;
class FrameLog;

// 混合流分离：同一条字节流里可能同时有二进制波形帧、文字回复、FireWater 数字行、图像帧(VXIM)，
// 每收到一批字节，就轮流问各个解析器"开头这段是不是你的"，把消息一条条切出来：
//   数据帧 -> framesDecoded，文字 -> textReceived，通道描述 -> channelInfoReceived
//
// 几个解析器都说"是"时怎么选：
//   1. 有 Strong(确定)的，选它
//   2. 都是 Weak(可能)，选最短的：先把短的那条切走，剩下的还能继续判断
//   3. 都不是，但有人说数据没收全：先停下等下一批
//   4. 谁都不认识：跳过开头一个字节，计入"未识别字节"
//
// 开头有认不出的字节(比如板子复位时 TX 线上冒出的 0x00)：JustFloat 会说"可能是一帧波形的开头，还没收全"，
// 解码器只好停下来等，后面的文字也跟着扣住。一帧波形是一口气发完的，数据停了 idleFlushMs 还没等到帧尾，
// 就不是波形：按"数据已经收完"再过一遍(见 onIdle)，跳过认不出的字节，后面的文字照常交出去。
//
// 没有换行的文字：设备打印提示符("> ")、Bootloader 一直发 'C' 这类都不换行，
// 一直等换行就永远显示不出来。所以数据停了 idleFlushMs(默认 100 ms)还没等到换行，就把攒着的文字先交出去：
//   textReceived  给规则、流程：这一段当成一行，"Password:" 这种不换行的提示也能等到
//   textDisplayed 给命令行：lineEnded 为 false，命令行接在同一行后面显示，
//                 一直发的 C 显示成 "CCCC"，跟超级终端一样，等真正换行了才另起一行
class StreamDecoder : public QObject
{
    Q_OBJECT

public:
    enum class Mode {
        Auto,           // 自动识别所有格式
        JustFloatOnly,  // 只认 JustFloat，其它都算未识别
        TextOnly,       // 只认文字行和 FireWater
        Custom,         // 只认选中的自定义协议（见 setCustomParser）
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

    // 自定义协议（Issue #6）：按表单定义解析的解析器。传 nullptr 表示不用了。
    // 换解析器会把缓冲区里的半截数据清掉，免得按旧格式留下的字节被新格式误读
    void setCustomParser(std::unique_ptr<ProtocolParser> parser);
    // 说明行(#CH / #DT / #ID / #VAL)怎么写：自定义协议可以改前缀和分隔符，别的协议用默认的
    void setDescriptorSyntax(const DescriptorSyntax &syntax);
    const DescriptorSyntax &descriptorSyntax() const { return m_syntax; }

    // 重新连接时调用：清掉缓冲区里的半截数据和 JustFloat 锁定的通道数
    void reset();
    // 数据停了这么久还没等到换行，就把半截文字当成一行交出去。默认 kIdleFlushMs，可以改；
    // 设成 0 表示不提前交出去，一直等到换行
    static constexpr int kIdleFlushMs = 100;
    static constexpr int kLateToleranceMs = 50;  // 停顿定时器迟到超过这么多：界面线程卡过，不算设备停了
    void setIdleFlushMs(int ms);
    int idleFlushMs() const { return m_idleFlushMs; }

    // 只扔掉缓冲区里的半截数据，锁定的通道数留着。
    // 传文件前用：设备一直发的 "CCC" 没有换行，攒在缓冲区里，不扔掉会跟传完后的第一行粘在一起
    void discardPending();

    void feed(QByteArrayView bytes);

    // 终端模式：除了 JustFloat 波形帧以外的字节，原样(带颜色、光标这些控制序列)从 terminalBytes 交出去，
    // 而且不等换行，收到就交(打字的回显不能等)。波形帧要是也交给终端，里面碰巧有的控制字节会把屏幕搞乱。
    // 还没认出来的半截数据：全是终端里常见的字节(文字、ESC、回车换行……)就先交出去；
    // 有 0x00 这类就当成波形帧的一部分先留着，等认出来再说
    void setTerminalPassthrough(bool on);
    void setPreferFlatFrames(bool on) { m_preferFlat = on; }

    // 「协议帧」控件看的：每条消息的原始字节和解析结果记进去(log 没人看时不记)
    void setFrameLog(FrameLog *log) { m_log = log; }

    const Stats &stats() const { return m_stats; }
    int lockedChannels() const { return m_justFloat.lockedChannels(); }

signals:
    // 一次 feed 里解析出的所有数据帧一起发出，2 Mbps 下每秒上万帧，逐帧发信号太浪费
    void framesDecoded(const QList<QList<float>> &frames);
    void flatFramesDecoded(const float *data, int frameCount, int channels);
    void textReceived(const QString &line);
    // 命令行显示用：lineEnded 为 false 表示这一行还没完(停了 idleFlushMs 先显示出来的)，后面的字接着显示在同一行
    void textDisplayed(const QString &text, bool lineEnded);
    void channelInfoReceived(const QList<ChannelMeta> &channels);
    void frameIntervalReceived(double microseconds);  // 设备发了 "#DT 100us"
    void deviceIdReceived(const QString &id);  // 设备发了 "#ID 电机板v2"(见 ChannelProfiles)
    // 静态通道：设备发了 "#VAL 模式=2,故障码=1"，或者自定义协议的脚本返回了 static(见 ChannelStore::setStaticValues)
    void staticValuesReceived(const QList<ChannelMeta> &names, const QList<float> &values);
    // 一行数字(FireWater "1.5,2,3" 或 "Version: 4.1")：拆成一帧数据的同时，原文也交出来。
    // 自动化流程、规则照样能拿它判断；跟 textReceived 分开是为了侧边栏的「未读」不算它(看波形时会一直跳)
    void dataLineReceived(const QString &line);
    void terminalBytes(const QByteArray &bytes);  // 只在 setTerminalPassthrough(true) 时发
    void imageReceived(const ImageFrame &image);  // 一张图(VXIM 图像帧，自动识别时才认)

private:
    // 把缓冲区里能认出来的都切出来交出去。settled：数据已经停了一会儿，不会再有后续，
    // 这时只有文字行"还没换行"才接着等；JustFloat 说"帧还没收全"不算数(一帧是一口气发完的)
    void process(bool settled);
    void onIdle();         // 定时器到了(数据停了一会儿)：按收完了再过一遍，再交出没换行的文字
    void flushIdleText();  // 缓冲区里剩下的全是文字的话，当成一行交出去
    QList<ProtocolParser *> activeParsers();

    ImageFrameParser m_image;
    JustFloatParser m_justFloat;
    TextLineParser m_textLine;
    DescriptorLineParser m_descriptor;  // 「仅 JustFloat」、自定义协议时也认 #CH / #DT / #ID
    DescriptorSyntax m_syntax;
    std::unique_ptr<ProtocolParser> m_custom;  // 选了自定义协议才有
    Mode m_mode = Mode::Auto;
    QByteArray m_buffer;  // 还没解析完的字节
    quint64 m_bufferGeneration = 0;  // 信号槽可能同步清空缓冲区
    Stats m_stats;
    QTimer *m_idleTimer;
    QElapsedTimer m_lastFeed;  // 上次收到字节到现在多久(看定时器是不是迟到了，见 onIdle)
    int m_idleFlushMs = kIdleFlushMs;
    bool m_lineOpen = false;  // 命令行上有一行还没完(先显示了半截)
    bool m_passthrough = false;
    bool m_preferFlat = false;
    std::vector<float> m_flatValues;
    // m_buffer 开头有多少字节已经交给终端了(半截数据先交了，后来认出是文字时不再交第二遍)
    qsizetype m_passed = 0;
    FrameLog *m_log = nullptr;
    void passThrough(qsizetype from, qsizetype to, QByteArray &out);
};
