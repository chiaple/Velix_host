#pragma once

#include <complex>
#include <limits>
#include <vector>

// 频谱计算：把一段时域数据变成"每个频率上的分量有多大"，跟 STM32 上用 CMSIS-DSP 的
// arm_rfft_fast_f32 做 FFT 是一回事，只是这里在电脑上算，点数可以大得多。
// 纯计算，不碰界面，方便写单元测试
namespace Spectrum {

// 一段数据的单边幅值谱(只要 0 ~ 采样率/2，负频率那一半跟正频率对称，不用看)
struct Result
{
    std::vector<float> amplitude;  // 第 k 个是频率 k × binHz 处的幅值，跟原数据同单位，正弦波就是它的峰值
    double binHz = 0.0;            // 相邻两个频点隔多少 Hz
    double resolutionHz = 0.0;     // 能分开的两个频率最近隔多少 Hz，≈ 采样率 / 点数，数据越长越细
    int sampleCount = 0;           // 用了多少个点，0 表示没算出来(数据太少)
};

struct Peak
{
    double frequency = 0.0;
    double amplitude = 0.0;  // 0 表示没找到
};

// 原地 FFT(快速傅里叶变换)：data 的长度必须是 2 的整数次方。
// std::complex<double> 是 C++ 标准库的复数类型，实部虚部各一个 double，加减乘除都写好了
void fft(std::vector<std::complex<double>> &data);

// 算幅值谱。sampleRate 是每秒多少个点(Hz)。
// 先减掉平均值(直流)，不然 0 Hz 处一根大柱子把别的都压扁了；再加汉宁窗，减少频谱"泄漏"。
// 这一帧没带到的通道存的是 NaN，按平均值处理(减完就是 0)
Result compute(const std::vector<float> &samples, double sampleRate);

// fromHz ~ toHz 之间最高的峰(不算 0 Hz)。用峰顶和左右两个点插值，频率比频点间隔准得多
Peak findPeak(const Result &spectrum, double fromHz = 0.0,
              double toHz = std::numeric_limits<double>::infinity());

} // namespace Spectrum
