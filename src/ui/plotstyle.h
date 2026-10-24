#pragma once

#include <QColor>

#include <cmath>

// 波形图和频谱图共用的绘图参数：配色、四周留白、鼠标手感、刻度间隔。
// 两个图上下摆在一起，左边留白一样宽，绘图区才对得齐。
//
// inline 变量(C++17)：写在头文件里、被好几个 .cpp 包含，整个程序里也只有一份，
// 不会报"重复定义"。跟 C 里头文件写 extern 声明、某个 .c 里再定义一次是一个目的，但省了一步
namespace PlotStyle {

// 颜色跟 dark.qss 的配色一致
inline const QColor kBackground(0x14, 0x15, 0x18);
inline const QColor kGrid(0x24, 0x27, 0x2c);
inline const QColor kAxisText(0x8a, 0x90, 0x99);
inline const QColor kPausedText(0xf5, 0xa5, 0x24);
inline const QColor kManualText(0x3b, 0x82, 0xf6);
inline const QColor kOverlayBackground(0x14, 0x15, 0x18, 210);  // 浮在曲线上的文字底色，半透明，曲线从下面透出来

// 绘图区四周留给坐标轴文字的空间
inline constexpr int kMarginLeft = 64;
inline constexpr int kMarginRight = 12;
// 上面只留出最上面那个纵轴刻度数字的一半高度：帧率、"纵轴手动"这些提示都浮在绘图区里，不单独占一行
inline constexpr int kMarginTop = 10;
inline constexpr int kMarginBottom = 24;

inline constexpr double kZoomPerNotch = 1.25;  // 滚轮滚一格缩放多少倍
inline constexpr double kNotch = 120.0;        // 鼠标滚轮"一格"的读数(Qt 规定)
inline constexpr int kDragThreshold = 4;       // 拖动超过几个像素才算开始拖，防止点一下也被当成拖

// 一个"好看"的刻度间隔：1、2、5 乘以 10 的整数次方，比如 0.2、50、1000
inline double niceStep(double range, int targetTicks)
{
    const double raw = range / targetTicks;
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    const double normalized = raw / magnitude;
    double nice = 10.0;
    if (normalized < 1.5)
        nice = 1.0;
    else if (normalized < 3.0)
        nice = 2.0;
    else if (normalized < 7.0)
        nice = 5.0;
    return nice * magnitude;
}

} // namespace PlotStyle
