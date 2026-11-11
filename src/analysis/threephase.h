#pragma once

#include <vector>

// 三相电流(或电压)的分析：每相有效值、不平衡度、合成的空间矢量、频率和相序。
// 纯计算，不碰界面，光环控件用它，单元测试直接测
namespace ThreePhase {

// Clarke 变换(等幅值)：三相 → 静止坐标系的 α、β 两路，跟 FOC 里算 Iα、Iβ 一样。
// 三相平衡时矢量长度就是相电流的峰值，以电频率转圈
struct Vector
{
    double alpha = 0.0;
    double beta = 0.0;
};
Vector clarke(double a, double b, double c);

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

} // namespace ThreePhase
