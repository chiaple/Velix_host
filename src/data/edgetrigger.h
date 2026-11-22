#pragma once

#include <QtGlobal>

class ChannelStore;

// 边沿触发：在一个通道的数据里找「穿过触发电平」的那一帧，跟示波器的触发一样。
// 波形图把这一帧固定画在屏幕上同一个位置，周期信号就定住不滚动了。
//
// 只管找，不管怎么显示(显示归 TimeWindow)。从老到新一帧帧扫，记着扫到哪了，
// 下次只扫新来的数据；条件变了(换通道、改电平)或者要找的范围往回退了，才从缓冲区最老的那一帧重扫
class EdgeTrigger
{
public:
    enum Edge { Rising = 0, Falling = 1, Either = 2 };
    // 按脉宽触发：脉冲宽于 / 窄于 widthFrames 帧才算。脉冲是两次穿过电平之间的那一段，
    // 上升沿 = 正脉冲(电平以上那一段，在它结束的下降沿触发)，下降沿 = 负脉冲(在结束的上升沿触发)，都算 = 两种都要。
    // AnyWidth = 不看脉宽，就是普通的边沿触发
    enum WidthCondition { AnyWidth = 0, Longer = 1, Shorter = 2 };
    // 按斜率触发(示波器的「斜率 / 上升时间触发」)：信号从一个电平走到另一个电平用了多久。
    // 两个电平是触发电平和 otherLevel(谁高谁低都行)；上升沿看从低电平往上穿到高电平，在穿过高电平时触发，
    // 下降沿反过来；中途退回去重新算。开了斜率就不看脉宽和回差(两个电平本身就隔开了噪声)
    enum SlopeCondition { AnySlope = 0, Faster = 1, Slower = 2 };
    // 不写成员初值：嵌套结构体带初值时不能在外层类里当默认参数(Slope{} 照样全是 0，也就是 AnySlope)
    struct Slope
    {
        SlopeCondition condition;
        double otherLevel;
        double frames;  // 快于 / 慢于多少帧(带小数)
        bool active() const;
    };

    struct Hit
    {
        qint64 frame = -1;      // 穿过电平后的第一帧(帧编号，跟 ChannelStore::totalFrames 一样数)；-1 = 没找到
        // 真正穿过电平的时刻在这一帧之前多少帧(0 ~ 1，按前后两帧直线插值)。
        // 采样点不会正好落在电平上，按整帧对齐的话波形会左右抖一帧，画的时候用它补上
        double fraction = 0.0;
        bool isValid() const { return frame >= 0; }
    };

    // 找 limitFrame 这一帧以及它之前最新的一次触发。
    // 回差：信号要先退到电平另一边至少这么远，下一次穿过才算数。噪声在电平附近来回跳时不会连着触发
    Hit latest(const ChannelStore &store, int channel, Edge edge, double level, double hysteresis, qint64 limitFrame,
               WidthCondition condition = AnyWidth, double widthFrames = 0.0, const Slope &slope = {});

    void reset() { m_scannedTo = -1; }

private:
    void feed(float value, qint64 frame);
    void feedSlope(float value, qint64 frame);

    // 扫描条件，变了就重扫
    int m_channel = -1;
    Edge m_edge = Rising;
    double m_level = 0.0;
    double m_hysteresis = 0.0;
    WidthCondition m_condition = AnyWidth;
    double m_width = 0.0;
    Slope m_slope{};

    qint64 m_scannedTo = -1;  // 下一个要扫的帧编号；-1 = 还没扫过
    bool m_riseArmed = false;  // 信号到过 电平 − 回差 以下，下次到电平就是上升沿
    bool m_fallArmed = false;  // 信号到过 电平 + 回差 以上，下次到电平就是下降沿
    float m_previous = 0.0f;  // 上一帧的值(插值用)
    bool m_hasPrevious = false;
    double m_riseTime = -1.0;  // 上一次穿过电平往上 / 往下的时刻(帧编号，带小数)；-1 = 还没有。量脉宽用
    double m_fallTime = -1.0;
    double m_lowUpTime = -1.0;     // 斜率：上一次往上穿过低电平的时刻；退回低电平以下作废
    double m_highDownTime = -1.0;  // 斜率：上一次往下穿过高电平的时刻；回到高电平以上作废
    Hit m_last;
};
