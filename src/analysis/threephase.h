#pragma once

#include <array>
#include <vector>

// 三相电流(或电压)的分析：每相有效值、不平衡度、合成的空间矢量、频率和相序。
// 纯计算，不碰界面，单元测试直接测。原来给光环控件用(已删)，留着给以后三相分析类的控件用
namespace ThreePhase {

// Clarke 变换(等幅值)：三相 → 静止坐标系的 α、β 两路，跟 FOC 里算 Iα、Iβ 一样。
// 三相平衡时矢量长度就是相电流的峰值，以电频率转圈
struct Vector
{
    double alpha = 0.0;
    double beta = 0.0;
};
Vector clarke(double a, double b, double c);
// 反过来：从矢量还原三相瞬时值(当作没有零序分量，a + b + c = 0)
std::array<double, 3> inverseClarke(const Vector &v);

struct Result
{
    int count = 0;            // 用了多少帧(三相都有数的)，0 = 没数据
    double rms[3] = {0, 0, 0};
    // 不平衡度：(最大有效值 - 最小有效值) / 平均有效值，0.05 就是 5%
    double imbalance = 0.0;
    Vector latest;            // 最新一帧的矢量
    double magnitude = 0.0;   // 最新一帧矢量的长度
    // 电频率(Hz)：按矢量一共转了多少圈算。正 = 正序(A→B→C)，负 = 反序(A→C→B)；
    // 不知道采样率、或者矢量太小转不起来时是 0
    double frequency = 0.0;
    std::vector<Vector> trail;  // 每一帧的矢量(从老到新)，画余辉用
};

// a、b、c 是同一段时间里三相的采样(一样长，NaN 的帧跳过)，sampleRate 是每秒多少帧(不知道填 0)
Result analyze(const std::vector<float> &a, const std::vector<float> &b, const std::vector<float> &c,
               double sampleRate);

// 频闪慢放：在轨迹最近 lookback 个点里找角度 atan2(β, α) 最接近 target(弧度)的点，返回它在 trail 里的下标。
// 50 Hz 的矢量画面上看不清怎么转，按一个慢慢转的 target 去挑点，看到的就是同样形状、放慢了的旋转。
// 角度一样近时取新的；轨迹是空的返回 -1
int closestAngle(const std::vector<Vector> &trail, double target, size_t lookback);
// 同上，但在相邻两个点之间插值：一圈只有十几二十个采样点时，矢量也能连续地转，不是一格一格跳。
// 最近 lookback 个点里没有跨过 target 的一段(比如矢量没在转)就用 closestAngle 的点；轨迹空返回零矢量
Vector atAngle(const std::vector<Vector> &trail, double target, size_t lookback);

} // namespace ThreePhase
