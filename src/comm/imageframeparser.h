#pragma once

#include "comm/imageframe.h"
#include <QCoreApplication>
#include "comm/protocolparser.h"

// VXIM 图像帧(格式见 ImageFrame)。帧头、格式、尺寸、长度都对得上才认：
//   收全了、校验对：Strong(肯定是)，交出一张图
//   收全了、校验不对：Strong，交出 Discarded(这些字节算「未识别」)
//   帧头对了还没收全：NeedMore，解码器会等这张图收完，不让别的格式插进来
//   (图像数据里碰巧有 JustFloat 的帧尾 00 00 80 7F，不能被当成一帧波形截走)
class ImageFrameParser : public ProtocolParser
{
public:
    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    qsizetype maxPendingBytes() const override { return ImageFrame::kMaxJpegBytes + ImageFrame::kHeaderSize + 1; }
    QString displayName() const override { return QCoreApplication::translate("ImageFrame", "图像"); }

    // 帧头核对过、正在等数据的这一帧一共要多少字节；不是图像帧头返回 0
    static qsizetype frameLength(QByteArrayView data);
};
