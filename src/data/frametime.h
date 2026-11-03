#pragma once

#include <QList>
#include <QString>

// 横轴按时间显示用的小工具：把秒数写成 "12.5 ms"、"300 µs"、"2 s" 这样，单位按大小自动选。
// 跟 C 里一组 static 函数一样，没有状态，放在一个 namespace 里
namespace FrameTime {

// 写成带单位的文字。resolution：要分辨到多细(秒)，决定单位和小数位，
// 比如横轴刻度间隔 0.5 ms 时传 0.0005，写出来是 "12.5 ms"；传 0 就按数值本身的大小选单位、留 4 位有效数字
QString format(double seconds, double resolution = 0.0);

// 帧间隔(微秒)写成文字："100 µs"、"1 ms"、"2.5 ms"
QString formatInterval(double microseconds);

// 「显示」下拉框按时间选时的预设(秒)：1 ms、5 ms、10 ms …… 60 s
QList<double> windowPresets();

// 设的帧间隔跟实测的差多少算"对不上"(比例)。设的是 100 µs、实测 120 µs，差 20%，就提示一下
constexpr double kMismatchRatio = 0.05;
bool mismatched(double setMicroseconds, double measuredMicroseconds);

} // namespace FrameTime
