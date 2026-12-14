#pragma once

#include <QByteArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include "comm/modbus.h"

// Modbus 连接收到的文字命令(终端、指令、按钮、流程发的都是它)。不碰收发，单元测试直接测(tests/tst_modbus.cpp)。
//
//   W[功能码] [@站号] 目标 值[,值…] [类型] [字节序]   写
//   R[功能码] [@站号] 目标 [个数] [类型] [字节序]      单次读(不用先加进读取列表)
//   RAW [@站号] 十六进制 PDU                           原始帧：功能码 + 数据，按标准应答格式收
//
// 目标：读取列表里的点名(功能码、地址、类型、字节序、倍率 / 偏移都跟着点)；
//       Modscan 写法 00001 线圈、10001 离散输入、30001 输入寄存器、40001 保持寄存器；
//       十进制编号按 addressBase 换算，0x0100 始终是协议地址，默认是保持寄存器，写了功能码按功能码(01 / 05 / 15 线圈 …)
// 功能码：W05 W06 W15 W16、R01 R02 R03 R04，不写就自动选(一个寄存器 06、多个 16；一个线圈 05、多个 15)
// 值：十进制、0x 十六进制；逗号分隔多个值批量写
// 类型：uint16 int16 uint32 int32 float32 hex(hex = uint16，读出来按十六进制显示)；字节序：abcd cdab
// 站号：@3 这种，不写用连接的站号；@0 是广播(只能写，设备不应答)
namespace Modbus {

struct CommandRequest
{
    enum class Kind { Write, Read, Raw };
    Kind kind = Kind::Write;
    QByteArray pdu;
    quint8 function = 0;
    int slave = -1;  // -1 = 用连接的站号
    // 读：怎么把应答的数据换成值(point 的地址是读的起始地址)、读几个
    Point point;
    int count = 1;
    bool hex = false;  // 读出来按十六进制显示
    QString target;    // 命令里写的目标
    QString value;     // 写：命令里写的值
    QString what;      // 提示里用的说明，例如「保持寄存器 40101 = 5」
};

bool parseCommand(const QString &line, const QList<Point> &points, CommandRequest *out, QString *error,
                  int addressBase = 0);
// 切换地址基准时只转换指令目标，保留站号、值、占位符和显式地址。
QString rebaseCommand(const QString &line, const QSet<QString> &pointNames, int from, int to);
// 读的应答数据 -> 值(已乘倍率、加偏移；hex 的按 0x1234 写)
QStringList decodeRead(const CommandRequest &request, const QByteArray &data);
// 值的写法：整数原样，小数最多 10 位有效数字
QString formatValue(double value);
// 测点能不能写：线圈、保持寄存器能写，离散输入、输入寄存器只读
bool isWritable(const Point &point);
// 写这个测点的命令：点名能直接当目标(不含空白)就写点名(类型、字节序、倍率随测点)；
// 否则写 Modscan 地址并带上类型、字节序(这时不换算倍率，写的是原始值)
QString writeCommand(const Point &point, const QString &value);

}  // namespace Modbus
