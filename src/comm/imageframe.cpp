#include "comm/imageframe.h"

#include <QCoreApplication>
#include <QtEndian>

#include <cstring>

qsizetype ImageFrame::expectedBytes(Format format, int width, int height)
{
    const qsizetype pixels = qsizetype(width) * height;
    switch (format) {
    case Format::Gray8:
        return pixels;
    case Format::Rgb565:
        return pixels * 2;
    case Format::Rgb888:
        return pixels * 3;
    case Format::Binary:
        return qsizetype((width + 7) / 8) * height;
    case Format::Jpeg:
        return -1;
    }
    return -1;
}

QString ImageFrame::formatName(Format format)
{
    switch (format) {
    case Format::Gray8:
        return QCoreApplication::translate("ImageFrame", "灰度");
    case Format::Rgb565:
        return QStringLiteral("RGB565");
    case Format::Rgb888:
        return QStringLiteral("RGB888");
    case Format::Jpeg:
        return QStringLiteral("JPEG");
    case Format::Binary:
        return QCoreApplication::translate("ImageFrame", "二值");
    }
    return {};
}

quint8 ImageFrame::checksum(QByteArrayView data)
{
    quint8 sum = 0;
    for (char c : data)
        sum = quint8(sum + quint8(c));
    return sum;
}

QByteArray ImageFrame::encode() const
{
    QByteArray bytes("VXIM", 4);
    bytes.append(char(format));
    bytes.append(char(quint8(id)));
    char header[8];
    qToLittleEndian<quint16>(quint16(width), header);
    qToLittleEndian<quint16>(quint16(height), header + 2);
    qToLittleEndian<quint32>(quint32(data.size()), header + 4);
    bytes.append(header, 8);
    bytes.append(data);
    bytes.append(char(checksum(data)));
    return bytes;
}

QImage ImageFrame::toImage() const
{
    if (width <= 0 || height <= 0)
        return {};
    if (format == Format::Jpeg)
        return QImage::fromData(data, "JPG");
    const qsizetype need = expectedBytes(format, width, height);
    if (need < 0 || data.size() < need)
        return {};

    // QImage 每行按 4 字节对齐，设备发来的是紧挨着的，所以一行一行拷
    QImage image;
    int rowBytes = 0;
    switch (format) {
    case Format::Gray8:
        image = QImage(width, height, QImage::Format_Grayscale8);
        rowBytes = width;
        break;
    case Format::Rgb565:
        image = QImage(width, height, QImage::Format_RGB16);  // 本机字节序；数据是小端，下面按需转
        rowBytes = width * 2;
        break;
    case Format::Rgb888:
        image = QImage(width, height, QImage::Format_RGB888);
        rowBytes = width * 3;
        break;
    case Format::Binary:
        image = QImage(width, height, QImage::Format_Mono);  // Mono：高位在前，跟协议一样
        image.setColorTable({qRgb(0, 0, 0), qRgb(255, 255, 255)});
        rowBytes = (width + 7) / 8;
        break;
    case Format::Jpeg:
        break;
    }
    if (image.isNull())
        return {};
    for (int y = 0; y < height; ++y) {
        uchar *line = image.scanLine(y);
        const char *source = data.constData() + qsizetype(y) * rowBytes;
        if (format == Format::Rgb565 && QSysInfo::ByteOrder == QSysInfo::BigEndian) {
            for (int x = 0; x < width; ++x)
                reinterpret_cast<quint16 *>(line)[x] = qFromLittleEndian<quint16>(source + x * 2);
        } else {
            std::memcpy(line, source, size_t(rowBytes));
        }
    }
    return image;
}
