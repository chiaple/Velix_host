#pragma once

#include <QList>
#include <QString>

// 横轴按时间显示用的小工具：把秒数写成 "12.5 ms"、"300 µs"、"2 s" 这样，单位按大小自动选。
// 跟 C 里一组 static 函数一样，没有状态，放在一个 namespace 里
namespace FrameTime {

// 写成带单位的文字。resolution：要分辨到多细(秒)，决定单位和小数位，
// 比如横轴刻度间隔 0.5 ms 时传 0.0005，写出来是 "12.5 ms"；传 0 就按数值本身的大小选单位、留 4 位有效数字
QString format(double seconds, double resolution = 0.0);

// 一段时间 "30.0 s ~ 33.4 s"：两头用同一个单位(按 last 的大小选)、同样的小数位(按这段有多长定，
// 大约分辨到长度的百分之一，最多 3 位)。数据在跑时小数位不会一会儿有一会儿没有，文字长短不跳
QString formatRange(double first, double last);

// 「显示」框里手打的内容换成帧数：
//   带单位按时间换算："300 ms"、"2s"、"500us"(要先设了 Δt，intervalUs > 0)
//   不带单位按点数："5000"、"5000 点"、"5,000 点"
// 认不出来(或者带了时间单位却没设 Δt)返回 false
bool parseWindow(const QString &text, double intervalUs, qint64 *frames);

// 帧间隔(微秒)写成文字："100 µs"、"1 ms"、"2.5 ms"
QString formatInterval(double microseconds);

// 「显示」下拉框按时间选时的预设(秒)：1 ms、5 ms、10 ms …… 60 s
QList<double> windowPresets();

// 设的帧间隔跟实测的差多少算"对不上"(比例)。设的是 100 µs、实测 120 µs，差 20%，就提示一下
constexpr double kMismatchRatio = 0.05;
bool mismatched(double setMicroseconds, double measuredMicroseconds);

// 差得有多严重：对得上是 0；差 5% 刚好开始算(接近 0，橙色)，差到 kSevereRatio(50%)及以上是 1(红色)，中间按比例。
// 「Δt」按钮的光效颜色按它在警告色和危险色之间渐变
constexpr double kSevereRatio = 0.5;
double mismatchSeverity(double setMicroseconds, double measuredMicroseconds);

} // namespace FrameTime
