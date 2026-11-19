#pragma once

// WaveformView 内部用的常量和数字格式，waveformview.cpp(曲线、鼠标)和 waveformview_overlays.cpp
// (测量、游标、触发、悬停读数)两个文件共用。只给这两个文件 include
#include <QString>

#include <limits>

#include "ui/plotvalue.h"

namespace WaveformViewDetail {

// 每秒重画几次跟着屏幕刷新率走(60 Hz 屏 60 次，144 Hz 屏 144 次)，再快屏幕也显示不出来。
// 读不到刷新率时按 60；限制在 30 ~ 240，免得读到怪数
inline constexpr double kDefaultRefreshRate = 60.0;
inline constexpr double kMinRefreshRate = 30.0;
inline constexpr double kMaxRefreshRate = 240.0;

inline constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

inline constexpr double kTriggerInset = 9.0;    // 电平线与 T 标记一起停在边界内，保留完整标记的高度
inline constexpr double kCursorGrab = 5.0;      // 鼠标离测量游标几个像素以内算"抓住"了它
inline constexpr int kMaxListedChannels = 8;    // 读数框里最多列几个通道，再多框就太高了

inline QString formatValue(double value)
{
    return PlotValue::formatValue(value);
}

inline QString formatDelta(double a, double b)
{
    return PlotValue::formatDelta(a, b);
}

} // namespace WaveformViewDetail
