#include "data/hexvalue.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace HexValue {

namespace {

// ${名字} 或 ${名字:类型}。名字跟流程变量一样：字母、数字、下划线
const QRegularExpression &placeholderPattern()
{
    static const QRegularExpression re(QStringLiteral(R"(\$\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?::([^}]*))?\})"));
    return re;
}

struct Range
{
    double low;
    double high;
};

Range rangeOf(Spec::Type type)
{
    switch (type) {
    case Spec::Type::U8: return {0, 255};
    case Spec::Type::I8: return {-128, 127};
    case Spec::Type::U16: return {0, 65535};
    case Spec::Type::I16: return {-32768, 32767};
    case Spec::Type::U32: return {0, 4294967295.0};
    case Spec::Type::I32: return {-2147483648.0, 2147483647.0};
    case Spec::Type::F32: return {-double(std::numeric_limits<float>::max()), double(std::numeric_limits<float>::max())};
    case Spec::Type::F64: return {-std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    }
    return {0, 0};
}

QString hexText(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ').toUpper());
}

} // namespace

int size(Spec::Type type)
{
    switch (type) {
    case Spec::Type::U8:
    case Spec::Type::I8: return 1;
    case Spec::Type::U16:
    case Spec::Type::I16: return 2;
    case Spec::Type::U32:
    case Spec::Type::I32:
    case Spec::Type::F32: return 4;
    case Spec::Type::F64: return 8;
    }
    return 0;
}

bool parseSpec(const QString &text, Spec *spec, QString *error)
{
    QString compact = text.toLower();
    compact.remove(QRegularExpression(QStringLiteral("\\s+")));
    static const QRegularExpression re(QStringLiteral(R"(^([ui](?:8|16|32)|f32|f64)(le|be)?((?:[*/+\-]\d+(?:\.\d+)?)*)$)"));
    const QRegularExpressionMatch match = re.match(compact);
    if (!match.hasMatch()) {
        if (error)
            *error = QCoreApplication::translate("HexValue", "「%1」不是可识别的类型：可用类型为 u8 i8 u16 i16 u32 i32 f32 f64，多字节类型后加 le 或 be，"
                        "再接换算，例如 i16le*10").arg(text.trimmed());
        return false;
    }
    static const QHash<QString, Spec::Type> types = {
        {QStringLiteral("u8"), Spec::Type::U8},   {QStringLiteral("i8"), Spec::Type::I8},
        {QStringLiteral("u16"), Spec::Type::U16}, {QStringLiteral("i16"), Spec::Type::I16},
        {QStringLiteral("u32"), Spec::Type::U32}, {QStringLiteral("i32"), Spec::Type::I32},
        {QStringLiteral("f32"), Spec::Type::F32}, {QStringLiteral("f64"), Spec::Type::F64},
    };
    Spec result;
    result.type = types.value(match.captured(1));
    result.bigEndian = match.captured(2) == QLatin1String("be");
    static const QRegularExpression stepPattern(QStringLiteral(R"(([*/+\-])(\d+(?:\.\d+)?))"));
    auto it = stepPattern.globalMatch(match.captured(3));
    while (it.hasNext()) {
        const QRegularExpressionMatch step = it.next();
        const QChar op = step.captured(1).at(0);
        const double number = step.captured(2).toDouble();
        if (op == QLatin1Char('/') && number == 0) {
            if (error) *error = QCoreApplication::translate("HexValue", "「%1」里除以 0 了").arg(text.trimmed());
            return false;
        }
        result.steps.append({op, number});
    }
    if (spec) *spec = result;
    return true;
}

QByteArray encode(const Spec &spec, double value)
{
    for (const auto &[op, number] : spec.steps) {
        switch (op.unicode()) {
        case '*': value *= number; break;
        case '/': value /= number; break;
        case '+': value += number; break;
        case '-': value -= number; break;
        default: break;
        }
    }
    if (!std::isfinite(value))
        return {};
    const Range range = rangeOf(spec.type);
    value = std::clamp(value, range.low, range.high);

    quint64 bits = 0;
    if (spec.type == Spec::Type::F32) {
        const float f = float(value);
        quint32 raw = 0;
        std::memcpy(&raw, &f, sizeof raw);
        bits = raw;
    } else if (spec.type == Spec::Type::F64) {
        std::memcpy(&bits, &value, sizeof bits);
    } else {
        // 四舍五入(.5 远离 0)。范围已经限过，转 qint64 不会溢出；负数的补码取低几个字节就是对的
        bits = quint64(qint64(std::llround(value)));
    }

    const int n = size(spec.type);
    QByteArray bytes(n, '\0');
    for (int i = 0; i < n; ++i) {
        const char byte = char((bits >> (8 * i)) & 0xFF);
        bytes[spec.bigEndian ? n - 1 - i : i] = byte;
    }
    return bytes;
}

double decode(const Spec &spec, QByteArrayView bytes)
{
    const int n = size(spec.type);
    if (bytes.size() < n)
        return std::numeric_limits<double>::quiet_NaN();
    quint64 bits = 0;
    for (int i = 0; i < n; ++i) {
        const quint64 byte = quint8(bytes[spec.bigEndian ? n - 1 - i : i]);
        bits |= byte << (8 * i);
    }
    double value = 0;
    switch (spec.type) {
    case Spec::Type::U8:
    case Spec::Type::U16:
    case Spec::Type::U32: value = double(bits); break;
    case Spec::Type::I8: value = double(qint8(quint8(bits))); break;
    case Spec::Type::I16: value = double(qint16(quint16(bits))); break;
    case Spec::Type::I32: value = double(qint32(quint32(bits))); break;
    case Spec::Type::F32: {
        const quint32 raw = quint32(bits);
        float f = 0;
        std::memcpy(&f, &raw, sizeof f);
        value = double(f);
        break;
    }
    case Spec::Type::F64: std::memcpy(&value, &bits, sizeof value); break;
    }
    // 换算倒着算：编码时先乘 10 再加 40，解码就先减 40 再除以 10
    for (auto it = spec.steps.crbegin(); it != spec.steps.crend(); ++it) {
        switch (it->first.unicode()) {
        case '*': value /= it->second; break;
        case '/': value *= it->second; break;
        case '+': value -= it->second; break;
        case '-': value += it->second; break;
        default: break;
        }
    }
    return value;
}

QString valueText(const Spec &spec, double value)
{
    return QString::number(value, 'g', spec.type == Spec::Type::F32 ? 7 : 15);
}

bool fill(QString *content, const Lookup &lookup, QString *error)
{
    if (!content->contains(QLatin1String("${")))
        return true;
    QString result;
    qsizetype last = 0;
    auto it = placeholderPattern().globalMatch(*content);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        result += content->mid(last, match.capturedStart() - last);
        last = match.capturedEnd();
        const QString name = match.captured(1);
        double value = 0;
        if (!lookup || !lookup(name, &value)) {
            result += match.captured(0);  // 不认识的名字原样留着
            continue;
        }
        if (!match.hasCaptured(2)) {
            if (error)
                *error = QCoreApplication::translate("HexValue", "十六进制中须指定类型，以确定 ${%1} 占用的字节数：例如 ${%1:i16le}、${%1:u8}、${%1:f32le}").arg(name);
            return false;
        }
        Spec spec;
        if (!parseSpec(match.captured(2), &spec, error))
            return false;
        const QByteArray bytes = encode(spec, value);
        if (bytes.isEmpty()) {
            if (error) *error = QCoreApplication::translate("HexValue", "${%1} 的值不是数字").arg(name);
            return false;
        }
        result += QLatin1Char(' ') + hexText(bytes) + QLatin1Char(' ');  // 前后留空格，跟两边的字节分开
    }
    result += content->mid(last);
    *content = result;
    return true;
}

bool contains(const QString &content, const QString &name)
{
    if (!content.contains(QLatin1String("${")))
        return false;
    auto it = placeholderPattern().globalMatch(content);
    while (it.hasNext()) {
        if (name.isEmpty() || it.next().captured(1) == name)
            return true;
    }
    return false;
}

bool check(const QString &content, QString *error, bool allowUntyped)
{
    if (!allowUntyped) {
        QString copy = content;
        return fill(&copy, [](const QString &, double *value) { *value = 0; return true; }, error);
    }
    auto it = placeholderPattern().globalMatch(content);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        if (match.hasCaptured(2) && !parseSpec(match.captured(2), nullptr, error))
            return false;
    }
    return true;
}

} // namespace HexValue
