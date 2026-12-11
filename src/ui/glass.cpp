#include "ui/glass.h"

#include <QLinearGradient>
#include <QPainter>

#include <cmath>

namespace {

// 滑动平均(半径 r，边上按边缘像素延伸)，横着一遍、竖着一遍。都按行顺序读写内存，竖的那遍用一排累加器。
// image 是 ARGB32 预乘，temp 同样大小
void boxBlur(QImage &image, QImage &temp, int r)
{
    const int w = image.width(), h = image.height();
    // 除以 2r+1 换成乘一个数再右移(每个像素四次除法太慢)
    const int mul = qRound(65536.0 / (2 * r + 1));
    auto avg = [mul](int sum) { return (sum * mul + 32768) >> 16; };
    // 横：image → temp
    for (int y = 0; y < h; ++y) {
        const QRgb *in = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        QRgb *out = reinterpret_cast<QRgb *>(temp.scanLine(y));
        int sa = 0, sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; ++i) {
            const QRgb c = in[qBound(0, i, w - 1)];
            sa += qAlpha(c); sr += qRed(c); sg += qGreen(c); sb += qBlue(c);
        }
        for (int x = 0; x < w; ++x) {
            out[x] = qRgba(avg(sr), avg(sg), avg(sb), avg(sa));
            const QRgb add = in[qMin(x + r + 1, w - 1)], drop = in[qMax(x - r, 0)];
            sa += qAlpha(add) - qAlpha(drop);
            sr += qRed(add) - qRed(drop);
            sg += qGreen(add) - qGreen(drop);
            sb += qBlue(add) - qBlue(drop);
        }
    }
    // 竖：temp → image
    QList<int> sum(4 * w, 0);
    auto row = [&](int y) { return reinterpret_cast<const QRgb *>(temp.constScanLine(qBound(0, y, h - 1))); };
    for (int i = -r; i <= r; ++i) {
        const QRgb *in = row(i);
        for (int x = 0; x < w; ++x) {
            sum[4 * x] += qAlpha(in[x]); sum[4 * x + 1] += qRed(in[x]);
            sum[4 * x + 2] += qGreen(in[x]); sum[4 * x + 3] += qBlue(in[x]);
        }
    }
    int *acc = sum.data();
    for (int y = 0; y < h; ++y) {
        QRgb *out = reinterpret_cast<QRgb *>(image.scanLine(y));
        const QRgb *add = row(y + r + 1), *drop = row(y - r);
        for (int x = 0; x < w; ++x) {
            int *s = acc + 4 * x;
            out[x] = qRgba(avg(s[1]), avg(s[2]), avg(s[3]), avg(s[0]));
            s[0] += qAlpha(add[x]) - qAlpha(drop[x]);
            s[1] += qRed(add[x]) - qRed(drop[x]);
            s[2] += qGreen(add[x]) - qGreen(drop[x]);
            s[3] += qBlue(add[x]) - qBlue(drop[x]);
        }
    }
}

} // namespace

QImage Glass::blurred(const QImage &image, double radius)
{
    if (radius < 1 || image.isNull())
        return image;
    const double factor = qMax(1.0, radius / 1.5);
    const QSize reduced(qMax(1, int(image.width() / factor)), qMax(1, int(image.height() / factor)));
    QImage work = (factor > 1.0 ? image.scaled(reduced, Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : image)
                      .convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const double sigma = radius / factor;
    // 三遍滑动平均的半径：让总方差等于 sigma²(每遍方差 ((2r+1)² - 1) / 12)
    const int r = qMax(1, qRound((std::sqrt(4.0 * sigma * sigma + 1.0) - 1.0) / 2.0));
    QImage temp(work.size(), work.format());
    for (int pass = 0; pass < 3; ++pass)
        boxBlur(work, temp, r);
    if (factor <= 1.0)
        return work;
    // 放大用画家的双线性插值，比 QImage::scaled 的平滑缩放快得多，模糊过的图看不出区别
    QImage result(image.size(), QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.drawImage(QRect(QPoint(), image.size()), work);
    return result;
}

QImage Glass::progressive(const QImage &strip, int extent, int skip, bool fromTop, qreal dpr)
{
    if (strip.isNull() || extent <= 0)
        return {};
    // 按逻辑分辨率算(Retina 上像素少四分之三)：毛玻璃本来就是模糊的，放大画看不出区别，每帧省下大半时间。
    // 返回的图设备像素比是 1，画的时候按逻辑大小摆
    if (dpr > 1.0) {
        const QSize logical(qMax(1, qRound(strip.width() / dpr)), qMax(1, qRound(strip.height() / dpr)));
        return progressive(strip.scaled(logical, Qt::IgnoreAspectRatio, Qt::FastTransformation),
                           qRound(extent / dpr), qRound(skip / dpr), fromTop, 1.0);
    }
    // 每层：模糊半径(逻辑像素)、在多远之内完全显示、多远处消失(占总高度的比例)
    static const double layers[][3] = {{2, 0.70, 1.00}, {4, 0.52, 0.86}, {8, 0.36, 0.72}, {14, 0.22, 0.58}};
    QImage result(strip.size(), QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    for (const auto &layer : layers) {
        QImage blur = blurred(strip, layer[0] * dpr).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        {
            QPainter mask(&blur);
            mask.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            // 离画面区边的距离 d = 行号 + skip(从上往下)，或 倒数行号 + skip(从下往上)
            const double y0 = fromTop ? -skip : strip.height() + skip;
            const double y1 = fromTop ? extent - skip : strip.height() + skip - extent;
            QLinearGradient gradient(0, y0, 0, y1);
            gradient.setColorAt(0, Qt::black);
            gradient.setColorAt(layer[1], Qt::black);
            gradient.setColorAt(layer[2], Qt::transparent);
            gradient.setColorAt(1, Qt::transparent);
            mask.fillRect(blur.rect(), gradient);
        }
        painter.drawImage(0, 0, blur);
    }
    painter.end();
    result.setDevicePixelRatio(dpr);
    return result;
}
