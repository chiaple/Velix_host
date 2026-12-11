#pragma once

#include <QImage>

// 渐进毛玻璃：贴着控件边的那一条，几层模糊程度不同的图叠起来，越靠边越糊、往中间渐渐清楚
// (跟原来网页版一样)。视频控件上下两条、参数表顶上都用它，保证两处看起来是同一个东西
namespace Glass {

// 高斯模糊(radius 约等于标准差)：三遍滑动平均近似高斯，看不出一格一格的。
// 先缩小到模糊半径约 1.5 像素再做，做完平滑放大：结果本来就很平滑，放大看不出来，又快
QImage blurred(const QImage &image, double radius);

// strip 是贴着边的那几行；extent 是毛玻璃从画面区边算起的总高度，skip 是画面区边到画面边之间空出来的
// (上下留黑边时)，都是设备像素。返回的图设备像素比是 dpr，画的时候按逻辑大小摆
QImage progressive(const QImage &strip, int extent, int skip, bool fromTop, qreal dpr);

} // namespace Glass
