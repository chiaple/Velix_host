#include "comm/modbuscommand.h"

#include <QCoreApplication>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace Modbus {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Modbus", text);
}

// 整数：十进制或 0x 十六进制
bool parseInteger(const QString &text, qint64 *out)
{
    bool ok = false;
    if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        *out = text.mid(2).toLongLong(&ok, 16);
    else
        *out = text.toLongLong(&ok, 10);
    return ok;
}

bool parseNumber(const QString &text, double *out)
{
    qint64 integer = 0;
    if (parseInteger(text, &integer)) {
        *out = double(integer);
        return true;
    }
    bool ok = false;
    *out = text.toDouble(&ok);
    return ok && std::isfinite(*out);
}

Function tableOf(int function)
{
    switch (function) {
    case 1:
    case 5:
    case 15:
        return Function::Coils;
    case 2:
        return Function::DiscreteInputs;
    case 4:
        return Function::InputRegisters;
    default:
        return Function::HoldingRegisters;
    }
}

}  // namespace

QString formatValue(double value)
{
    if (std::isnan(value))
        return QStringLiteral("NaN");
    if (value == std::floor(value) && std::fabs(value) < 1e15)
        return QString::number(qint64(value));
    return QString::number(value, 'g', 10);
}

bool isWritable(const Point &point)
{
    return point.function == Function::Coils || point.function == Function::HoldingRegisters;
}

QString writeCommand(const Point &point, const QString &value)
{
    static const QRegularExpression space(QStringLiteral("\\s"));
    const QString name = point.name.trimmed();
    if (!name.isEmpty() && !name.contains(space))
        return QStringLiteral("W %1 %2").arg(name, value);
    QString line = QStringLiteral("W %1 %2").arg(modscanName(point.function, point.address), value);
    if (!point.isBit()) {
        line += QLatin1Char(' ') + typeName(point.type);
        if (point.registers() > 1)
            line += point.order == WordOrder::CDAB ? QStringLiteral(" cdab") : QStringLiteral(" abcd");
    }
    return line;
}

static bool isModscanAddress(const QString &target)
{
    return (target.size() == 5 || target.size() == 6) && QStringLiteral("0134").contains(target.at(0))
           && !target.startsWith(QLatin1String("0x"), Qt::CaseInsensitive);
}

QString rebaseCommand(const QString &line, const QList<Point> &points, int from, int to)
{
    static const QRegularExpression head(QStringLiteral(R"(^\s*[RW]\d{0,2}\s+(?:@\S+\s+)?(\+?[0-9]+)(?=\s|$))"),
                                         QRegularExpression::CaseInsensitiveOption);
    const auto match = head.match(line);
    const auto target = match.captured(1);
    auto named = [&points](const QString &name) {
        return std::any_of(points.cbegin(), points.cend(), [&](const Point &p) { return p.name.trimmed() == name; });
    };
    if (!match.hasMatch() || from == to || isModscanAddress(target) || named(target))
        return line;
    bool ok = false;
    const int value = target.toInt(&ok);
    if (!ok || value < from || value > 65535 + from)
        return line;
    QString replacement = QString::number(value - from + to);
    // + 强制十进制，避免 9999 加一后被当成 10000 这类带区号的地址。
    if (isModscanAddress(replacement) || named(replacement))
        replacement.prepend('+');
    return QString(line).replace(match.capturedStart(1), match.capturedLength(1), replacement);
}

bool parseCommand(const QString &lineArg, const QList<Point> &points, CommandRequest *out, QString *error, int addressBase)
{
    const QString line = lineArg.trimmed();
    QStringList tokens = line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    const auto usage = [&] {
        *error = tr("Modbus 命令格式：W [@站号] 目标 值(写)、R [@站号] 目标 [个数](读)、RAW [@站号] 十六进制 PDU。「%1」无法识别")
                     .arg(line);
        return false;
    };
    if (tokens.isEmpty())
        return usage();
    CommandRequest request;
    // 1. 命令字和功能码：W、W16、R03、RAW
    static const QRegularExpression head(QStringLiteral("^(W|R|RAW)(\\d{1,2})?$"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch h = head.match(tokens.takeFirst());
    if (!h.hasMatch())
        return usage();
    const QString verb = h.captured(1).toUpper();
    const int forced = h.captured(2).isEmpty() ? 0 : h.captured(2).toInt();
    request.kind = verb == QLatin1String("W") ? CommandRequest::Kind::Write
                   : verb == QLatin1String("R") ? CommandRequest::Kind::Read
                                                : CommandRequest::Kind::Raw;
    if (forced) {
        const QList<int> allowed = request.kind == CommandRequest::Kind::Write ? QList<int>{5, 6, 15, 16}
                                   : request.kind == CommandRequest::Kind::Read ? QList<int>{1, 2, 3, 4}
                                                                                : QList<int>{};
        if (!allowed.contains(forced)) {
            *error = request.kind == CommandRequest::Kind::Write ? tr("写命令的功能码只能是 05、06、15、16")
                     : request.kind == CommandRequest::Kind::Read ? tr("读命令的功能码只能是 01、02、03、04")
                                                                  : tr("RAW 不带功能码，功能码写在 PDU 的第一个字节");
            return false;
        }
    }
    // 2. 站号
    if (!tokens.isEmpty() && tokens.first().startsWith(QLatin1Char('@'))) {
        qint64 slave = 0;
        if (!parseInteger(tokens.takeFirst().mid(1), &slave) || slave < 0 || slave > 247) {
            *error = tr("站号要写 @0 ~ @247");
            return false;
        }
        request.slave = int(slave);
    }
    // 3. 原始 PDU
    if (request.kind == CommandRequest::Kind::Raw) {
        const QString hex = tokens.join(QString()).remove(QLatin1String("0x"), Qt::CaseInsensitive);
        static const QRegularExpression hexOnly(QStringLiteral("^([0-9A-Fa-f]{2})+$"));
        if (!hexOnly.match(hex).hasMatch()) {
            *error = tr("RAW 后面写十六进制的 PDU(功能码 + 数据)，例如 RAW 03 00 00 00 02");
            return false;
        }
        request.pdu = QByteArray::fromHex(hex.toLatin1());
        request.function = quint8(request.pdu.at(0));
        if (request.function == 0 || request.function >= 0x80) {
            *error = tr("PDU 的第一个字节是功能码，应为 01 ~ 7F");
            return false;
        }
        if (request.slave == 0) {
            *error = tr("广播(@0)只能用于写命令");
            return false;
        }
        request.target = QStringLiteral("RAW");
        request.what = tr("原始帧 %1").arg(QString::fromLatin1(request.pdu.toHex(' ').toUpper()));
        *out = request;
        return true;
    }
    if (tokens.isEmpty())
        return usage();
    // 4. 目标
    const QString target = tokens.takeFirst();
    request.target = target;
    // 末尾的类型、字节序关键字
    bool typeGiven = false;
    bool orderGiven = false;
    ValueType type = ValueType::UInt16;
    WordOrder order = WordOrder::ABCD;
    while (!tokens.isEmpty()) {
        const QString word = tokens.last().toLower();
        ValueType t;
        if (word == QLatin1String("hex")) {
            type = ValueType::UInt16;
            request.hex = true;
            typeGiven = true;
        } else if (typeFromName(word, &t)) {
            type = t;
            typeGiven = true;
        } else if (word == QLatin1String("abcd") || word == QLatin1String("cdab")) {
            order = word == QLatin1String("abcd") ? WordOrder::ABCD : WordOrder::CDAB;
            orderGiven = true;
        } else {
            break;
        }
        tokens.removeLast();
    }
    Point point;
    bool named = false;
    for (const Point &p : points) {
        if (p.name.trimmed() == target) {
            point = p;
            named = true;
            break;
        }
    }
    if (named) {
        if (forced && tableOf(forced) != point.function) {
            *error = tr("「%1」是%2，与功能码 %3 不符").arg(target, functionName(point.function)).arg(forced, 2, 10, QLatin1Char('0'));
            return false;
        }
        if (typeGiven && !point.isBit())
            point.type = type;
        if (orderGiven)
            point.order = order;
    } else {
        qint64 number = 0;
        if (!parseInteger(target, &number)) {
            *error = tr("没有名为「%1」的点，也不是地址(保持寄存器写 40001，线圈写 00001，或写从 %2 开始的编号)").arg(target).arg(addressBase);
            return false;
        }
        const bool modscan = isModscanAddress(target);
        if (modscan) {
            const int prefix = target.at(0).digitValue();
            point.function = prefix == 0   ? Function::Coils
                             : prefix == 1 ? Function::DiscreteInputs
                             : prefix == 3 ? Function::InputRegisters
                                           : Function::HoldingRegisters;
            point.address = int(target.mid(1).toLongLong() - 1);
            if (forced && tableOf(forced) != point.function) {
                *error = tr("地址 %1 是%2，与功能码 %3 不符").arg(target, functionName(point.function)).arg(forced, 2, 10, QLatin1Char('0'));
                return false;
            }
        } else {
            point.function = forced ? tableOf(forced) : Function::HoldingRegisters;
            const int base = target.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? 0 : addressBase;
            if (number < base || number > 65535 + base) {
                *error = tr("地址超出范围(%1 ~ %2)").arg(base).arg(65535 + base);
                return false;
            }
            point.address = int(number - base);
        }
        if (point.address < 0 || point.address > 65535) {
            *error = tr("地址超出范围(0 ~ 65535)：%1").arg(target);
            return false;
        }
        point.type = type;
        point.order = order;
        point.name = point.isBit() || modscan ? modscanName(point.function, point.address) : target;
    }
    const QString targetText = named ? target : modscanName(point.function, point.address);

    // 5. 读
    if (request.kind == CommandRequest::Kind::Read) {
        if (!tokens.isEmpty()) {
            qint64 count = 0;
            if (tokens.size() != 1 || !parseInteger(tokens.first(), &count) || count < 1) {
                *error = tr("读命令的个数应为正整数：%1").arg(tokens.join(QLatin1Char(' ')));
                return false;
            }
            request.count = int(count);
        }
        const int units = point.isBit() ? request.count : request.count * point.registers();
        const int limit = point.isBit() ? 2000 : 125;
        if (units > limit || point.address + units - 1 > 65535) {
            *error = point.isBit() ? tr("一次最多读 2000 个开关量") : tr("一次最多读 125 个寄存器");
            return false;
        }
        if (request.slave == 0) {
            *error = tr("广播(@0)只能用于写命令");
            return false;
        }
        request.pdu = readRequest(point.function, point.address, units);
        request.function = quint8(point.function);
        request.point = point;
        request.what = request.count > 1 ? tr("%1 起 %2 个").arg(targetText).arg(request.count) : targetText;
        *out = request;
        return true;
    }

    // 6. 写
    const QStringList valueTexts = tokens.join(QLatin1Char(' ')).split(QRegularExpression(QStringLiteral("[,，\\s]+")),
                                                                         Qt::SkipEmptyParts);
    if (valueTexts.isEmpty()) {
        *error = tr("写命令缺少要写的值：%1").arg(line);
        return false;
    }
    QList<double> values;
    for (const QString &text : valueTexts) {
        double v = 0;
        if (!parseNumber(text, &v)) {
            *error = tr("「%1」不是数字").arg(text);
            return false;
        }
        values.append(v);
    }
    request.value = valueTexts.join(QLatin1Char(','));
    request.point = point;
    if (point.function == Function::DiscreteInputs || point.function == Function::InputRegisters) {
        *error = tr("「%1」是%2，只能读不能写").arg(targetText, functionName(point.function));
        return false;
    }
    if (point.function == Function::Coils) {
        if (forced == 5 && values.size() > 1) {
            *error = tr("功能码 05 一次只能写一个线圈，多个请用 15");
            return false;
        }
        QList<bool> bits;
        for (double v : std::as_const(values))
            bits.append(v != 0);
        if (bits.size() > 1968 || point.address + bits.size() - 1 > 65535) {
            *error = tr("一次最多写 1968 个线圈");
            return false;
        }
        const bool multiple = bits.size() > 1 || forced == 15;
        request.pdu = multiple ? writeMultipleCoils(point.address, bits) : writeSingleCoil(point.address, bits.first());
        request.function = multiple ? 15 : 5;
        QStringList shown;
        for (bool b : std::as_const(bits))
            shown.append(b ? QStringLiteral("1") : QStringLiteral("0"));
        request.what = tr("线圈 %1 = %2").arg(targetText, shown.join(QLatin1Char(',')));
        *out = request;
        return true;
    }
    // 保持寄存器：按类型编码。按地址写、没写类型：负数按 int16，其余按 uint16(兼容以前的 W 地址 值)
    QList<quint16> registers;
    for (double v : std::as_const(values)) {
        Point p = point;
        if (!named && !typeGiven)
            p.type = v < 0 ? ValueType::Int16 : ValueType::UInt16;
        if (p.type != ValueType::Float32 && !named && v != std::floor(v)) {
            *error = tr("%1 只能写整数：%2(小数请写类型 float32，或先在读取列表中添加带倍率的点)")
                         .arg(typeName(p.type), formatValue(v));
            return false;
        }
        if (!named) {
            const double raw = v;
            const bool inRange = p.type == ValueType::UInt16  ? raw >= 0 && raw <= 65535
                                 : p.type == ValueType::Int16 ? raw >= -32768 && raw <= 32767
                                 : p.type == ValueType::UInt32 ? raw >= 0 && raw <= 4294967295.0
                                 : p.type == ValueType::Int32  ? raw >= -2147483648.0 && raw <= 2147483647.0
                                                                : true;
            if (!inRange) {
                *error = tr("值 %1 超出 %2 的范围").arg(formatValue(v), typeName(p.type));
                return false;
            }
        }
        registers.append(encode(p, v));
    }
    if (registers.size() > 123 || point.address + registers.size() - 1 > 65535) {
        *error = tr("一次最多写 123 个寄存器");
        return false;
    }
    if (forced == 6 && registers.size() > 1) {
        *error = tr("功能码 06 一次只能写一个寄存器(16 位)，32 位或多个值请用 16");
        return false;
    }
    const bool multiple = registers.size() > 1 || forced == 16;
    request.pdu = multiple ? writeMultipleRegisters(point.address, registers) : writeSingleRegister(point.address, registers.first());
    request.function = multiple ? 16 : 6;
    request.what = tr("%1 = %2").arg(named ? target : tr("保持寄存器 %1").arg(targetText), request.value);
    *out = request;
    return true;
}

QStringList decodeRead(const CommandRequest &request, const QByteArray &data)
{
    QStringList values;
    const Point &first = request.point;
    Block block;
    block.function = first.function;
    block.start = first.address;
    for (int i = 0; i < request.count; ++i) {
        Point p = first;
        p.address = first.address + (first.isBit() ? i : i * first.registers());
        const double v = decode(p, block, data);
        if (request.hex && !std::isnan(v))
            values.append(QStringLiteral("0x%1").arg(quint16(qint64(v)), 4, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")));
        else
            values.append(formatValue(v));
    }
    return values;
}

}  // namespace Modbus
