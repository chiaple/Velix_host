#include "ui/imageeffects.h"

#include <QImage>

#include <algorithm>
#include <vector>

namespace ImageEffects {

namespace {

// 一行(或一列)像素做一次「方框模糊」：每个点换成它左右各 radius 个点的平均值。
// 用滑动窗口求和：窗口往前挪一格，加上新进来的那个、减掉出去的那个，不用每个点都重新加一遍。
// 超出边缘的按边缘那个点算(不然边上会变暗)。
// pixels 指向这一行(列)的第一个像素，step 是相邻两个像素在内存里隔几个(一行是 1，一列是图片宽度)
void blurLine(QRgb *pixels, int count, qsizetype step, int radius, std::vector<QRgb> &buffer)
{
    buffer.resize(count);
    for (int i = 0; i < count; ++i)
        buffer[i] = pixels[i * step];

    auto at = [&](int i) { return buffer[std::clamp(i, 0, count - 1)]; };
    const int window = radius * 2 + 1;
    int a = 0, r = 0, g = 0, b = 0;
    for (int i = -radius; i <= radius; ++i) {
        const QRgb p = at(i);
        a += qAlpha(p); r += qRed(p); g += qGreen(p); b += qBlue(p);
    }
    for (int i = 0; i < count; ++i) {
        pixels[i * step] = qRgba(r / window, g / window, b / window, a / window);
        const QRgb in = at(i + radius + 1);
        const QRgb out = at(i - radius);
        a += qAlpha(in) - qAlpha(out);
        r += qRed(in) - qRed(out);
        g += qGreen(in) - qGreen(out);
        b += qBlue(in) - qBlue(out);
    }
}

} // namespace

QPixmap blurred(const QPixmap &image, int strength)
{
    strength = std::clamp(strength, 0, 30);
    if (strength == 0 || image.isNull())
        return image;

    QImage small = image.toImage();
    if (small.width() > 640)
        small = small.scaledToWidth(640, Qt::SmoothTransformation);
    // ARGB32_Premultiplied：每个像素 4 个字节(透明度、红、绿、蓝)，颜色已经乘过透明度，直接求平均不会出错
    small = small.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    // 横着、竖着各做一遍方框模糊算一轮；做三轮，效果接近高斯模糊(边缘柔和，没有方块感)
    std::vector<QRgb> buffer;
    const int w = small.width();
    const int h = small.height();
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y)
            blurLine(reinterpret_cast<QRgb *>(small.scanLine(y)), w, 1, strength, buffer);
        auto *first = reinterpret_cast<QRgb *>(small.bits());
        const qsizetype stride = small.bytesPerLine() / sizeof(QRgb);
        for (int x = 0; x < w; ++x)
            blurLine(first + x, h, stride, strength, buffer);
    }
    return QPixmap::fromImage(small);
}

} // namespace ImageEffects
