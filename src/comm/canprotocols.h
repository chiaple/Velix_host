#pragma once

#include <QString>

#include "comm/canbus.h"

// CAN 上层协议的解读：命令行里每帧「123#DEADBEEF」后面跟一句人话，看总线上在发什么。
//   - CANopen(11 位标准帧)：功能码 + 节点号 → NMT、SYNC、EMCY、TPDO / RPDO、SDO(读写哪个对象、值、中止原因)、心跳
//   - J1939(29 位扩展帧)：优先级、PGN、源地址、目标地址；常见 PGN 写名字，转速、车速、水温这几个直接算出物理值
// 只解读，不改数据；信号要画波形照样用 .dbc
namespace CanProtocols {

enum class Layer { None, CanOpen, J1939 };

QString layerKey(Layer layer);              // "none" / "canopen" / "j1939"(存设置用)
Layer layerFromKey(const QString &key);      // 认不出就是 None

// 这一帧的解读；None 或者这一帧不归这个协议管时返回空
QString describe(Layer layer, const Can::Frame &frame);

QString describeCanOpen(const Can::Frame &frame);
QString describeJ1939(const Can::Frame &frame);

// J1939：从 29 位 ID 拆出来的几样
struct J1939Id
{
    int priority = 0;
    quint32 pgn = 0;
    int source = 0;
    int destination = 0xFF;  // PDU2(广播)的报文没有目标地址，写 0xFF(全体)
};
J1939Id splitJ1939(quint32 id);

} // namespace CanProtocols
