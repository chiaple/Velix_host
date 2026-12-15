#include "comm/modbus.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "comm/checksum.h"

namespace Modbus {

namespace {

constexpr int kMaxRegistersPerRead = 125;
constexpr int kMaxBitsPerRead = 2000;

void appendU16(QByteArray &bytes, quint16 value)
{
    bytes.append(char(value >> 8));
    bytes.append(char(value & 0xFF));
}

quint16 readU16(const char *p)
{
    return quint16((quint8(p[0]) << 8) | quint8(p[1]));
}

bool isWrite(quint8 function)
{
    return function == 5 || function == 6 || function == 15 || function == 16;
}

// PDU 部分(功能码开始)的应答：返回这条应答 PDU 的长度；还不知道返回 -1
qsizetype pduLength(QByteArrayView pdu, quint8 expectFunction)
{
    if (pdu.isEmpty())
        return -1;
    const quint8 function = quint8(pdu[0]);
    if (function & 0x80)
        return 2;  // 异常：功能码 | 0x80 + 异常码
    if (isWrite(expectFunction))
        return 5;  // 功能码 + 地址 + 值 / 个数
    if (pdu.size() < 2)
        return -1;
    return 2 + quint8(pdu[1]);  // 功能码 + 字节数 + 数据
}

Response fromPdu(QByteArrayView pdu, quint8 expectFunction, qsizetype consumed)
{
    Response response;
    response.consumed = consumed;
    const quint8 function = quint8(pdu[0]);
    if ((function & 0x7F) != expectFunction) {
        response.result = Parse::Bad;
        return response;
    }
    if (function & 0x80) {
        response.result = Parse::Exception;
        response.exceptionCode = quint8(pdu[1]);
        return response;
    }
    response.result = Parse::Ok;
    response.pdu = pdu.toByteArray();
    response.data = isWrite(expectFunction) ? pdu.sliced(1).toByteArray() : pdu.sliced(2).toByteArray();
    return response;
}

QString functionKey(Function function)
{
    switch (function) {
    case Function::Coils:
        return QStringLiteral("coil");
    case Function::DiscreteInputs:
        return QStringLiteral("discrete");
    case Function::HoldingRegisters:
        return QStringLiteral("holding");
    case Function::InputRegisters:
        return QStringLiteral("input");
    }
    return {};
}

}  // namespace

int Point::registers() const
{
    if (isBit())
        return 1;
    return type == ValueType::UInt16 || type == ValueType::Int16 ? 1 : 2;
}

QString Point::displayName(int base) const
{
    const QString prefix = functionName(function) + QLatin1Char(' ');
    return generatedName || name.isEmpty() ? prefix + QString::number(address + base) : name;
}

QJsonObject Point::toJson() const
{
    QJsonObject json{{"name", name}, {"generatedName", generatedName},
                     {"function", functionKey(function)},
                     {"address", address},
                     {"type", typeName(type)}};
    if (!unit.isEmpty())
        json.insert("unit", unit);
    if (order == WordOrder::CDAB)
        json.insert("wordOrder", "CDAB");
    if (scale != 1.0)
        json.insert("scale", scale);
    if (offset != 0.0)
        json.insert("offset", offset);
    return json;
}

Point Point::fromJson(const QJsonObject &json)
{
    Point point;
    point.name = json.value("name").toString();
    point.unit = json.value("unit").toString();
    const QString function = json.value("function").toString();
    for (Function f : {Function::Coils, Function::DiscreteInputs, Function::HoldingRegisters, Function::InputRegisters}) {
        if (function == functionKey(f))
            point.function = f;
    }
    point.address = qBound(0, json.value("address").toInt(), 65535);
    // 旧配置没有来源标记，只识别当时自动填入的完整格式。
    const QString prefix = functionName(point.function) + QLatin1Char(' ');
    const bool legacy = point.name == prefix + QString::number(point.address)
                        || point.name == prefix + QString::number(point.address + 1)
                        || (point.address == 0 && point.function == Function::HoldingRegisters
                            && point.name == QStringLiteral("寄存器 0"));
    point.generatedName = json.value("generatedName").toBool(legacy);
    typeFromName(json.value("type").toString(), &point.type);
    point.order = json.value("wordOrder").toString() == QLatin1String("CDAB") ? WordOrder::CDAB : WordOrder::ABCD;
    point.scale = json.value("scale").toDouble(1.0);
    point.offset = json.value("offset").toDouble(0.0);
    return point;
}

QJsonArray pointsToJson(const QList<Point> &points)
{
    QJsonArray array;
    for (const Point &point : points)
        array.append(point.toJson());
    return array;
}

QList<Point> pointsFromJson(const QJsonArray &array)
{
    QList<Point> points;
    for (const QJsonValue &value : array)
        points.append(Point::fromJson(value.toObject()));
    return points;
}

QList<Block> planBlocks(const QList<Point> &points, int maxGap)
{
    QList<int> order(points.size());
    for (int i = 0; i < points.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const Point &pa = points.at(a);
        const Point &pb = points.at(b);
        return pa.function != pb.function ? int(pa.function) < int(pb.function) : pa.address < pb.address;
    });
    QList<Block> blocks;
    for (int index : order) {
        const Point &point = points.at(index);
        const int end = point.address + point.registers();  // 不含
        const int limit = point.isBit() ? kMaxBitsPerRead : kMaxRegistersPerRead;
        if (!blocks.isEmpty()) {
            Block &last = blocks.last();
            const int lastEnd = last.start + last.count;
            if (last.function == point.function && point.address <= lastEnd + maxGap
                && qMax(lastEnd, end) - last.start <= limit) {
                last.count = qMax(lastEnd, end) - last.start;
                last.points.append(index);
                continue;
            }
        }
        Block block;
        block.function = point.function;
        block.start = point.address;
        block.count = point.registers();
        block.points.append(index);
        blocks.append(block);
    }
    return blocks;
}

QByteArray readRequest(Function function, int start, int count)
{
    QByteArray pdu;
    pdu.append(char(function));
    appendU16(pdu, quint16(start));
    appendU16(pdu, quint16(count));
    return pdu;
}

QByteArray writeSingleRegister(int address, quint16 value)
{
    QByteArray pdu;
    pdu.append(char(6));
    appendU16(pdu, quint16(address));
    appendU16(pdu, value);
    return pdu;
}

QByteArray writeMultipleCoils(int address, const QList<bool> &values)
{
    QByteArray pdu;
    pdu.append(char(15));
    appendU16(pdu, quint16(address));
    appendU16(pdu, quint16(values.size()));
    QByteArray bits((values.size() + 7) / 8, '\0');
    for (int i = 0; i < values.size(); ++i)
        if (values.at(i))
            bits[i / 8] = char(quint8(bits[i / 8]) | (1 << (i % 8)));
    pdu.append(char(bits.size()));
    pdu.append(bits);
    return pdu;
}

QByteArray writeMultipleRegisters(int address, const QList<quint16> &values)
{
    QByteArray pdu;
    pdu.append(char(16));
    appendU16(pdu, quint16(address));
    appendU16(pdu, quint16(values.size()));
    pdu.append(char(values.size() * 2));
    for (quint16 value : values)
        appendU16(pdu, value);
    return pdu;
}

QByteArray writeSingleCoil(int address, bool on)
{
    QByteArray pdu;
    pdu.append(char(5));
    appendU16(pdu, quint16(address));
    appendU16(pdu, on ? 0xFF00 : 0x0000);
    return pdu;
}

QByteArray rtuFrame(quint8 slave, const QByteArray &pdu)
{
    QByteArray frame;
    frame.append(char(slave));
    frame.append(pdu);
    frame.append(Checksum::encode(Checksum::compute(Checksum::Type::Crc16Modbus, frame), 2, false));
    return frame;
}

QByteArray tcpFrame(quint16 transaction, quint8 unit, const QByteArray &pdu)
{
    QByteArray frame;
    appendU16(frame, transaction);
    appendU16(frame, 0);  // 协议号 0 = Modbus
    appendU16(frame, quint16(pdu.size() + 1));
    frame.append(char(unit));
    frame.append(pdu);
    return frame;
}

Response parseRtu(QByteArrayView buffer, quint8 slave, quint8 expectFunction)
{
    Response response;
    if (buffer.size() < 2)
        return response;
    if (quint8(buffer[0]) != slave) {
        response.result = Parse::Bad;  // 不是这个站的(或者是上一条的残渣)：丢一个字节再找
        response.consumed = 1;
        return response;
    }
    const qsizetype length = pduLength(buffer.sliced(1), expectFunction);
    if (length < 0)
        return response;
    const qsizetype total = 1 + length + 2;
    if (buffer.size() < total)
        return response;
    const quint32 crc = Checksum::compute(Checksum::Type::Crc16Modbus, buffer.first(1 + length));
    const quint16 stored = quint16(quint8(buffer[1 + length]) | (quint8(buffer[2 + length]) << 8));
    if (crc != stored) {
        response.result = Parse::Bad;
        response.consumed = 1;
        return response;
    }
    return fromPdu(buffer.sliced(1, length), expectFunction, total);
}

Response parseTcp(QByteArrayView buffer, quint16 transaction, quint8 expectFunction)
{
    Response response;
    if (buffer.size() < 7)
        return response;
    const quint16 length = readU16(buffer.data() + 4);
    const qsizetype total = 6 + length;
    if (length < 2) {
        response.result = Parse::Bad;
        response.consumed = qMin<qsizetype>(buffer.size(), 6);
        return response;
    }
    if (buffer.size() < total)
        return response;
    if (readU16(buffer.data()) != transaction) {
        response.result = Parse::Bad;  // 上一条超时后才到的旧应答：整条丢掉
        response.consumed = total;
        return response;
    }
    return fromPdu(buffer.sliced(7, length - 1), expectFunction, total);
}

QString exceptionText(int code)
{
    switch (code) {
    case 1:
        return QCoreApplication::translate("Modbus", "不支持这个功能码");
    case 2:
        return QCoreApplication::translate("Modbus", "地址不存在");
    case 3:
        return QCoreApplication::translate("Modbus", "数值不合法");
    case 4:
        return QCoreApplication::translate("Modbus", "设备内部故障");
    case 5:
        return QCoreApplication::translate("Modbus", "设备正在处理(确认)");
    case 6:
        return QCoreApplication::translate("Modbus", "设备忙");
    case 8:
        return QCoreApplication::translate("Modbus", "存储奇偶校验错误");
    case 10:
        return QCoreApplication::translate("Modbus", "网关路径不通");
    case 11:
        return QCoreApplication::translate("Modbus", "网关后面的设备没响应");
    default:
        return QCoreApplication::translate("Modbus", "异常码 %1").arg(code);
    }
}

double decode(const Point &point, const Block &block, const QByteArray &data)
{
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    const int index = point.address - block.start;
    if (index < 0)
        return nan;
    double raw = 0;
    if (point.isBit()) {
        const int byte = index / 8;
        if (byte >= data.size())
            return nan;
        raw = (quint8(data[byte]) >> (index % 8)) & 1;
    } else {
        const int at = index * 2;
        if (at + point.registers() * 2 > data.size())
            return nan;
        const quint16 first = readU16(data.constData() + at);
        if (point.type == ValueType::UInt16) {
            raw = first;
        } else if (point.type == ValueType::Int16) {
            raw = qint16(first);
        } else {
            const quint16 second = readU16(data.constData() + at + 2);
            const quint32 value = point.order == WordOrder::ABCD ? (quint32(first) << 16) | second
                                                                 : (quint32(second) << 16) | first;
            if (point.type == ValueType::UInt32) {
                raw = value;
            } else if (point.type == ValueType::Int32) {
                raw = qint32(value);
            } else {
                float f = 0;
                std::memcpy(&f, &value, sizeof f);
                raw = f;
            }
        }
    }
    return raw * point.scale + point.offset;
}

QList<quint16> encode(const Point &point, double value)
{
    const double raw = point.scale != 0 ? (value - point.offset) / point.scale : value;
    auto split = [&point](quint32 v) {
        const quint16 high = quint16(v >> 16);
        const quint16 low = quint16(v & 0xFFFF);
        return point.order == WordOrder::ABCD ? QList<quint16>{high, low} : QList<quint16>{low, high};
    };
    switch (point.type) {
    case ValueType::UInt16:
        return {quint16(qBound(0.0, std::round(raw), 65535.0))};
    case ValueType::Int16:
        return {quint16(qint16(qBound(-32768.0, std::round(raw), 32767.0)))};
    case ValueType::UInt32:
        return split(quint32(qBound(0.0, std::round(raw), 4294967295.0)));
    case ValueType::Int32:
        return split(quint32(qint32(qBound(-2147483648.0, std::round(raw), 2147483647.0))));
    case ValueType::Float32: {
        const float f = float(raw);
        quint32 bits = 0;
        std::memcpy(&bits, &f, sizeof bits);
        return split(bits);
    }
    }
    return {};
}

QString functionName(Function function)
{
    switch (function) {
    case Function::Coils:
        return QCoreApplication::translate("Modbus", "线圈");
    case Function::DiscreteInputs:
        return QCoreApplication::translate("Modbus", "离散输入");
    case Function::HoldingRegisters:
        return QCoreApplication::translate("Modbus", "保持寄存器");
    case Function::InputRegisters:
        return QCoreApplication::translate("Modbus", "输入寄存器");
    }
    return {};
}

QString typeName(ValueType type)
{
    switch (type) {
    case ValueType::UInt16:
        return QStringLiteral("uint16");
    case ValueType::Int16:
        return QStringLiteral("int16");
    case ValueType::UInt32:
        return QStringLiteral("uint32");
    case ValueType::Int32:
        return QStringLiteral("int32");
    case ValueType::Float32:
        return QStringLiteral("float");
    }
    return {};
}

bool typeFromName(const QString &name, ValueType *out)
{
    for (ValueType type : {ValueType::UInt16, ValueType::Int16, ValueType::UInt32, ValueType::Int32, ValueType::Float32}) {
        if (name.compare(typeName(type), Qt::CaseInsensitive) == 0) {
            *out = type;
            return true;
        }
    }
    if (name.compare(QLatin1String("float32"), Qt::CaseInsensitive) == 0) {
        *out = ValueType::Float32;
        return true;
    }
    return false;
}


QString modscanName(Function function, int address)
{
    int prefix = 4;
    switch (function) {
    case Function::Coils:
        prefix = 0;
        break;
    case Function::DiscreteInputs:
        prefix = 1;
        break;
    case Function::InputRegisters:
        prefix = 3;
        break;
    case Function::HoldingRegisters:
        prefix = 4;
        break;
    }
    const int number = address + 1;
    // 地址 9999 以内：一位区号 + 四位(40001)；更大的用六位(400001 ~ 465536)
    return number <= 9999 ? QStringLiteral("%1%2").arg(prefix).arg(number, 4, 10, QLatin1Char('0'))
                          : QStringLiteral("%1%2").arg(prefix).arg(number, 5, 10, QLatin1Char('0'));
}

QList<Point> rangePoints(Function function, int start, int count, ValueType type)
{
    QList<Point> points;
    Point point;
    point.function = function;
    point.type = (function == Function::Coils || function == Function::DiscreteInputs) ? ValueType::UInt16 : type;
    const int step = point.registers();
    for (int i = 0; i < count; ++i) {
        point.address = start + i * step;
        if (point.address < 0 || point.address + step - 1 > 65535)
            break;
        point.name = modscanName(function, point.address);
        points.append(point);
    }
    return points;
}

}  // namespace Modbus
