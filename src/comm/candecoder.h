#pragma once

#include <QByteArray>
#include <QList>

#include <memory>

#include "comm/canprotocols.h"
#include "comm/dbc.h"

// SLCAN 适配器发来的字节 → 交给解码器的字节(跟 Modbus 一样，借用现成的格式)：
//   - 有 .dbc：每来一帧认识的报文，所有信号打包成一帧 JustFloat(没在这一帧里的信号沿用上次的值)，
//     开头先发一行 #CH 写好信号名和单位
//   - 没有 .dbc，或者开了「显示原始报文」：每帧一行文字「123#DEADBEEF」，命令行里看
class CanDecoder
{
public:
    void setDatabase(std::shared_ptr<const Dbc> dbc);
    void setShowFrames(bool show) { m_showFrames = show; }
    // 列出的每帧后面跟一句上层协议的解读(CANopen / J1939)，见 CanProtocols
    void setLayer(CanProtocols::Layer layer) { m_layer = layer; }
    bool hasDatabase() const { return m_dbc != nullptr; }

    QByteArray start();                       // 连上时发：有 .dbc 时是 #CH 那一行
    QByteArray feed(const QByteArray &bytes);  // 收到的字节，返回要交出去的
    // 已经拆好的一帧(Qt SerialBus 的 CAN 卡直接给报文，不走 SLCAN 文字)，返回要交出去的
    QByteArray feedFrame(const Can::Frame &frame);

    qint64 frameCount() const { return m_frames; }

private:
    QByteArray handleLine(const QByteArray &line);

    std::shared_ptr<const Dbc> m_dbc;
    bool m_showFrames = false;
    CanProtocols::Layer m_layer = CanProtocols::Layer::None;
    QByteArray m_pending;      // 还没收到 \r 的半行
    QList<float> m_values;     // 每个信号最近的值
    qint64 m_frames = 0;
};
