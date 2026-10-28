#pragma once

#include <QPixmap>

// 图片处理的小工具(给背景图用)
namespace ImageEffects {

// 把图片模糊成毛玻璃的样子。strength 0 ~ 30：0 原样返回，越大越糊。
// 为了快，先把图缩小到宽 640 左右再模糊，返回的也是缩小后的图：
// 反正要模糊，细节本来就不要了，画的时候再平滑放大到窗口大小，看不出区别
QPixmap blurred(const QPixmap &image, int strength);

} // namespace ImageEffects
