#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

// CAN 报文和两种文字写法：
//   - SLCAN(也叫 LAWICEL)：很多 USB-CAN 适配器(CANable、USBtin、不少国产的)在电脑上是一个虚拟串口，
//     收发都是一行行 ASCII：t1238DEADBEEF01020304\r(标准帧：t + 3 位 ID + 长度 + 数据)，
//     T18FF50E58…\r(扩展帧：T + 8 位 ID)，r / R 是远程帧
//   - candump 那种「123#DEADBEEF」：命令行、指令、按钮里写要发的 CAN 报文用它
namespace Can {

struct Frame
{
    quint32 id = 0;
    bool extended = false;  // 29 位扩展帧
    bool remote = false;    // 远程帧(只有长度、没有数据)
    QByteArray data;        // 0 ~ 8 字节
    int remoteLength = 0;   // 远程帧要的长度
};

// SLCAN 的一行(不带结尾的 \r)。不是报文(比如 OK 应答、版本号)返回空
std::optional<Frame> parseSlcan(const QByteArray &line);
// 报文 → SLCAN 的一行，带 \r
QByteArray toSlcan(const Frame &frame);
// SLCAN 设波特率的命令：S0 = 10k … S8 = 1M。不是标准值返回空
QByteArray bitrateCommand(int kbps);

// 「123#DEADBEEF」「18FF50E5#01 02 03」「7DF#R」(远程帧)。ID 超过 3 位十六进制或者大于 0x7FF 是扩展帧。
// 写错了返回空，原因写进 error
std::optional<Frame> parseText(const QString &text, QString *error = nullptr);
// 报文 → 「123#DEADBEEF」
QString toText(const Frame &frame);

} // namespace Can
