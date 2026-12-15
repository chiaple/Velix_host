#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

// Modbus 主站用到的报文拼装、应答解析、数值换算。不碰串口 / 网络，单元测试直接测(tests/tst_modbus.cpp)。
// 收发和轮询在 ModbusSource 里
namespace Modbus {

enum class Function : quint8 {
    Coils = 1,             // 线圈(可读写的开关量)
    DiscreteInputs = 2,    // 离散输入(只读开关量)
    HoldingRegisters = 3,  // 保持寄存器(可读写)
    InputRegisters = 4,    // 输入寄存器(只读)
};

enum class ValueType { UInt16, Int16, UInt32, Int32, Float32 };

// 32 位的值占两个寄存器，两个寄存器谁在前：
//   ABCD：高位寄存器在前(标准、大多数设备)  CDAB：低位寄存器在前(不少 PLC、仪表)
enum class WordOrder { ABCD, CDAB };

// 要读的一个点 = 一个通道
struct Point
{
    QString name;
    QString unit;
    Function function = Function::HoldingRegisters;
    int address = 0;  // 从 0 开始(手册写 40001 的，保持寄存器填 0)
    ValueType type = ValueType::UInt16;
    WordOrder order = WordOrder::ABCD;
    double scale = 1.0;  // 通道值 = 原始值 × scale + offset
    double offset = 0.0;

    // 保留原名作为命令目标，自动生成的名称仅换算显示编号。
    bool generatedName = false;
    QString displayName(int base) const;
    bool isBit() const { return function == Function::Coils || function == Function::DiscreteInputs; }
    int registers() const;  // 占几个寄存器(开关量算 1 位)

    QJsonObject toJson() const;
    static Point fromJson(const QJsonObject &json);
};
QJsonArray pointsToJson(const QList<Point> &points);

// 一次连接最多读多少个点：读到的值打包成一帧 JustFloat，通道最多 64 个
constexpr int kMaxPoints = 64;

// Modscan 那种写法的地址名：线圈 00001、离散输入 10001、输入寄存器 30001、保持寄存器 40001(地址 0 是第 1 个)。
// 地址超过 9998 时多一位：400001 这种
QString modscanName(Function function, int address);
// 一段连续地址，每个地址(32 位类型每两个地址)一个点，名字用 modscanName。超出 65535 的不要
QList<Point> rangePoints(Function function, int start, int count, ValueType type);
QList<Point> pointsFromJson(const QJsonArray &array);

// 一次请求读一段：同一种功能码、地址挨得近的点合并成一次读，少来回几趟
struct Block
{
    Function function = Function::HoldingRegisters;
    int start = 0;
    int count = 0;           // 寄存器个数(开关量是位数)
    QList<int> points;       // 这一段里有哪些点(在点列表里的下标)
};
// maxGap：两个点之间空着的寄存器不超过这么多就合并；寄存器一次最多 125 个、开关量 2000 个(协议规定)
QList<Block> planBlocks(const QList<Point> &points, int maxGap = 8);

// ---- 拼请求 ----
QByteArray readRequest(Function function, int start, int count);  // PDU：功能码 + 起始地址 + 个数
QByteArray writeSingleRegister(int address, quint16 value);         // 06
QByteArray writeMultipleRegisters(int address, const QList<quint16> &values);  // 16
QByteArray writeSingleCoil(int address, bool on);                    // 05
QByteArray writeMultipleCoils(int address, const QList<bool> &values);  // 15
QByteArray rtuFrame(quint8 slave, const QByteArray &pdu);             // 站号 + PDU + CRC16(低字节在前)
QByteArray tcpFrame(quint16 transaction, quint8 unit, const QByteArray &pdu);  // MBAP 头 + PDU

// ---- 解析应答 ----
enum class Parse {
    Incomplete,  // 还没收全，等更多字节
    Ok,          // 收到正确应答，data 是数据部分(读：字节数后面那些字节；写：回显)
    Exception,   // 设备回了异常码(exceptionCode)
    Bad,         // 不对(CRC 错、站号 / 功能码 / 事务号对不上)：丢掉 consumed 个字节
};
struct Response
{
    Parse result = Parse::Incomplete;
    qsizetype consumed = 0;  // 处理掉了多少字节
    QByteArray data;
    QByteArray pdu;  // 整条应答 PDU(功能码开始)，原始帧收发时原样给出
    int exceptionCode = 0;
};
// expectFunction：请求的功能码。读请求的应答带字节数；写请求的应答是固定 4 字节回显
Response parseRtu(QByteArrayView buffer, quint8 slave, quint8 expectFunction);
Response parseTcp(QByteArrayView buffer, quint16 transaction, quint8 expectFunction);
QString exceptionText(int code);

// 从一段读回来的数据里取出某个点的值(已经乘过 scale、加过 offset)。数据不够返回 NaN
double decode(const Point &point, const Block &block, const QByteArray &data);
// 反过来：要写的值(工程值) -> 寄存器
QList<quint16> encode(const Point &point, double value);

QString functionName(Function function);  // "保持寄存器"……
QString typeName(ValueType type);         // "uint16"……
bool typeFromName(const QString &name, ValueType *out);

}  // namespace Modbus
