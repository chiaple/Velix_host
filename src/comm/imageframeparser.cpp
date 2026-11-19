#include "comm/imageframeparser.h"

#include <QCoreApplication>
#include <QtEndian>

qsizetype ImageFrameParser::frameLength(QByteArrayView data)
{
    static constexpr char kMagic[] = {'V', 'X', 'I', 'M'};
    // 还没收到 14 个字节：收到的部分先跟帧头比，对得上就算「可能是」(返回 -1 表示还要更多字节才知道)
    const qsizetype head = qMin<qsizetype>(data.size(), 4);
    for (qsizetype i = 0; i < head; ++i) {
        if (data[i] != kMagic[i])
            return 0;
    }
    if (data.size() < 5)
        return -1;
    const int format = quint8(data[4]);
    if (!ImageFrame::isKnownFormat(format))
        return 0;
    if (data.size() < ImageFrame::kHeaderSize)
        return -1;
    const int width = qFromLittleEndian<quint16>(data.data() + 6);
    const int height = qFromLittleEndian<quint16>(data.data() + 8);
    const qsizetype length = qFromLittleEndian<quint32>(data.data() + 10);
    if (width < 1 || height < 1 || width > ImageFrame::kMaxSide || height > ImageFrame::kMaxSide)
        return 0;
    const qsizetype expected = ImageFrame::expectedBytes(ImageFrame::Format(format), width, height);
    if (expected >= 0 ? length != expected : (length < 4 || length > ImageFrame::kMaxJpegBytes))
        return 0;
    return ImageFrame::kHeaderSize + length + 1;
}

Match ImageFrameParser::probe(QByteArrayView data) const
{
    const qsizetype length = frameLength(data);
    if (length == 0)
        return {};
    if (length < 0 || data.size() < length)
        return {Match::NeedMore, 0};
    return {Match::Strong, length};
}

Message ImageFrameParser::take(QByteArrayView data, qsizetype length)
{
    Message message;
    const QByteArrayView payload = data.mid(ImageFrame::kHeaderSize, length - ImageFrame::kHeaderSize - 1);
    const auto format = ImageFrame::Format(quint8(data[4]));
    const int width = qFromLittleEndian<quint16>(data.data() + 6);
    const int height = qFromLittleEndian<quint16>(data.data() + 8);
    if (ImageFrame::checksum(payload) != quint8(data[length - 1])) {
        message.kind = Message::Kind::Discarded;
        message.text = QCoreApplication::translate("ImageFrame", "图像 %1×%2 %3：校验不对").arg(width).arg(height).arg(ImageFrame::formatName(format));
        return message;
    }
    message.kind = Message::Kind::Image;
    message.image.format = format;
    message.image.id = quint8(data[5]);
    message.image.width = width;
    message.image.height = height;
    message.image.data = payload.toByteArray();
    message.text = QStringLiteral("#%1 %2×%3 %4").arg(message.image.id).arg(width).arg(height).arg(ImageFrame::formatName(format));
    return message;
}
