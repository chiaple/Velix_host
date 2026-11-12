#pragma once

#include <QByteArray>
#include <QImage>
#include <QMetaType>
#include <QString>

// 设备发来的一张图(VXIM 图像帧)。格式(小端)：
//   偏移  长度  内容
//   0     4     'V' 'X' 'I' 'M'
//   4     1     格式：1 灰度 8 位、2 RGB565、3 RGB888、4 JPEG、5 二值(1 位一个像素，每行补齐到整字节，高位在前，1 = 白)
//   5     1     图像编号 0 ~ 255(同时发几路图像时区分)
//   6     2     宽(1 ~ 4096)
//   8     2     高(1 ~ 4096)
//   10    4     数据长度 N(原始格式必须正好等于 宽 × 高 × 每像素字节数；JPEG 最多 8 MB)
//   14    N     数据，一行一行从左上角开始
//   14+N  1     校验：数据 N 个字节的累加和，取低 8 位
// 能跟 JustFloat 波形、文字混在同一条数据流里，解码器自动分出来(ImageFrameParser)
struct ImageFrame
{
    enum class Format : quint8 {
        Gray8 = 1,
        Rgb565 = 2,
        Rgb888 = 3,
        Jpeg = 4,
        Binary = 5,
    };

    static constexpr int kHeaderSize = 14;
    static constexpr int kMaxSide = 4096;
    static constexpr qsizetype kMaxJpegBytes = 8 * 1024 * 1024;

    Format format = Format::Gray8;
    int id = 0;
    int width = 0;
    int height = 0;
    QByteArray data;

    // 这种格式、这么大的图，数据应该有几个字节。JPEG 没有固定长度，返回 -1
    static qsizetype expectedBytes(Format format, int width, int height);
    static bool isKnownFormat(int format) { return format >= 1 && format <= 5; }
    static QString formatName(Format format);  // 「RGB565」「JPEG」……界面上显示
    static quint8 checksum(QByteArrayView data);

    // 打包成一整帧(帧头 + 数据 + 校验)：测试数据和单元测试用
    QByteArray encode() const;
    // 解成图片。灰度是 Grayscale8，二值是两色(黑 / 白)，别的是 RGB。JPEG 解不开时是空图
    QImage toImage() const;
};

Q_DECLARE_METATYPE(ImageFrame)
