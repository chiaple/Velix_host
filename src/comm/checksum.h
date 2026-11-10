#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

// 常用校验算法：自定义协议核对收到的帧、指令发送时自动补校验、Modbus 都用这一份
namespace Checksum {

enum class Type {
    None,
    Sum8,         // 累加和，取低 8 位
    Xor8,         // 异或
    Crc8,         // 多项式 0x07，初值 0
    Crc16Modbus,  // 多项式 0xA001(反射)，初值 0xFFFF；Modbus RTU 低字节在前
    Crc16Ccitt,   // 多项式 0x1021，初值 0xFFFF(CCITT-FALSE)
    Crc32,        // 跟 zip 一样
};

int size(Type type);                                  // 0 / 1 / 2 / 4 字节
quint32 compute(Type type, QByteArrayView data);       // 算出来的值
// 值按 size 个字节写出来：bigEndian 高字节在前，否则低字节在前
QByteArray encode(quint32 value, int size, bool bigEndian);

QString name(Type type);                    // 存 JSON 用："sum8"、"crc16-modbus"……
bool fromName(QString name, Type *out);     // 认不出返回 false；空字符串是 None
QString label(Type type);                   // 界面上显示的："CRC16 (Modbus)"……

}  // namespace Checksum
