#pragma once
#include <QImage>
#include <QPointF>
#include <QVector>

namespace ImageContour {
// 二值化后取面积最大的外轮廓，按弧长等距采样；坐标以图像中心为原点，Y 向上。
// 工作图最长边限制为 512，输出坐标还原到原图像素单位。空图或无目标返回空。
QVector<QPointF> extract(const QImage &image, int threshold = 128, bool dark = true, int samples = 1024);
}
