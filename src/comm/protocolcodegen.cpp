#include "comm/protocolcodegen.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <functional>

#include "comm/customprotocol.h"

namespace ProtocolCodegen {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("ProtocolCodegen", text);
}

QString hexByte(quint8 value)
{
    return QStringLiteral("0x%1").arg(value, 2, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x"));
}

QString number(double value)
{
    QString text = QString::number(value, 'g', 9);
    if (!text.contains(QLatin1Char('.')) && !text.contains(QLatin1Char('e')))
        text += QStringLiteral(".0");
    return text + QLatin1Char('f');
}

// 注释里不能出现 */
QString comment(QString text)
{
    return text.replace(QLatin1String("*/"), QLatin1String("* /"));
}

const char *cType(CustomFieldType type)
{
    switch (type) {
    case CustomFieldType::UInt8: return "uint8_t";
    case CustomFieldType::Int8: return "int8_t";
    case CustomFieldType::UInt16: return "uint16_t";
    case CustomFieldType::Int16: return "int16_t";
    case CustomFieldType::UInt32: return "uint32_t";
    case CustomFieldType::Int32: return "int32_t";
    case CustomFieldType::Float32: return "float";
    case CustomFieldType::Float64: return "double";
    }
    return "uint8_t";
}

bool isFloat(CustomFieldType type)
{
    return type == CustomFieldType::Float32 || type == CustomFieldType::Float64;
}

QString checksumFunction(Checksum::Type type, const QString &prefix)
{
    const QString head = QStringLiteral("static %1 %2_%3(const uint8_t *p, uint32_t n)\n{\n");
    switch (type) {
    case Checksum::Type::Sum8:
        return head.arg(QStringLiteral("uint8_t"), prefix, QStringLiteral("sum8"))
               + QStringLiteral("    uint8_t s = 0;\n    while (n--) s = (uint8_t)(s + *p++);\n    return s;\n}\n");
    case Checksum::Type::Xor8:
        return head.arg(QStringLiteral("uint8_t"), prefix, QStringLiteral("xor8"))
               + QStringLiteral("    uint8_t s = 0;\n    while (n--) s ^= *p++;\n    return s;\n}\n");
    case Checksum::Type::Crc8:
        return head.arg(QStringLiteral("uint8_t"), prefix, QStringLiteral("crc8"))
               + QStringLiteral("    uint8_t crc = 0;\n    while (n--) {\n        crc ^= *p++;\n"
                                "        for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);\n"
                                "    }\n    return crc;\n}\n");
    case Checksum::Type::Crc16Modbus:
        return head.arg(QStringLiteral("uint16_t"), prefix, QStringLiteral("crc16_modbus"))
               + QStringLiteral("    uint16_t crc = 0xFFFF;\n    while (n--) {\n        crc ^= *p++;\n"
                                "        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);\n"
                                "    }\n    return crc;\n}\n");
    case Checksum::Type::Crc16Ccitt:
        return head.arg(QStringLiteral("uint16_t"), prefix, QStringLiteral("crc16_ccitt"))
               + QStringLiteral("    uint16_t crc = 0xFFFF;\n    while (n--) {\n        crc ^= (uint16_t)(*p++) << 8;\n"
                                "        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);\n"
                                "    }\n    return crc;\n}\n");
    case Checksum::Type::Crc32:
        return head.arg(QStringLiteral("uint32_t"), prefix, QStringLiteral("crc32"))
               + QStringLiteral("    uint32_t crc = 0xFFFFFFFFu;\n    while (n--) {\n        crc ^= *p++;\n"
                                "        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;\n"
                                "    }\n    return ~crc;\n}\n");
    case Checksum::Type::None:
        break;
    }
    return {};
}

QString checksumCall(Checksum::Type type)
{
    switch (type) {
    case Checksum::Type::Sum8: return QStringLiteral("sum8");
    case Checksum::Type::Xor8: return QStringLiteral("xor8");
    case Checksum::Type::Crc8: return QStringLiteral("crc8");
    case Checksum::Type::Crc16Modbus: return QStringLiteral("crc16_modbus");
    case Checksum::Type::Crc16Ccitt: return QStringLiteral("crc16_ccitt");
    case Checksum::Type::Crc32: return QStringLiteral("crc32");
    case Checksum::Type::None: break;
    }
    return {};
}

} // namespace

QString identifier(const QString &name, int index)
{
    QString out;
    for (const QChar c : name) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || c == QLatin1Char('_'))
            out += c;
        else if (!out.endsWith(QLatin1Char('_')) && !out.isEmpty())
            out += QLatin1Char('_');
    }
    while (out.endsWith(QLatin1Char('_')))
        out.chop(1);
    if (out.isEmpty())
        return QStringLiteral("ch%1").arg(index);
    if (out.at(0).isDigit())
        out.prepend(QStringLiteral("ch_"));
    return out;
}

bool generateC(const CustomProtocolDefinition &definition, QString *code, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (definition.format == CustomFormat::Script)
        return fail(tr("JavaScript 函数格式的协议无法反向生成发送代码：parse 仅定义如何解析，未定义如何组帧"));
    QString validateError;
    if (!definition.validate(&validateError))
        return fail(validateError);

    QString prefix = identifier(definition.name, 0).toLower();
    if (prefix.startsWith(QLatin1String("ch")) && !definition.name.startsWith(QLatin1String("ch"), Qt::CaseInsensitive))
        prefix = QStringLiteral("proto");  // 名字全是中文 / 数字：用个通用的前缀
    const QString upper = prefix.toUpper();
    const QList<ChannelMeta> channels = definition.channels();
    QStringList names;
    QSet<QString> used;
    for (int i = 0; i < channels.size(); ++i) {
        QString name = identifier(channels.at(i).name, i);
        while (used.contains(name))
            name += QLatin1Char('_');
        used.insert(name);
        names << name;
    }

    QString c;
    c += QStringLiteral("/* %1\n").arg(comment(tr("由 Velix 上位机按自定义协议「%1」生成，复制进单片机工程就能用。").arg(definition.name)));
    c += QStringLiteral(" * %1\n */\n").arg(comment(tr("协议改了要重新生成；只用到 stdint.h、string.h%1。")
                                                     .arg(definition.format == CustomFormat::Text ? tr("、stdio.h") : QString())));
    c += QStringLiteral("#ifndef %1_PROTOCOL_H\n#define %1_PROTOCOL_H\n\n#include <stdint.h>\n#include <string.h>\n").arg(upper);
    if (definition.format == CustomFormat::Text)
        c += QStringLiteral("#include <stdio.h>\n");
    if (!channels.isEmpty()) {  // 只有静态通道模板的文本协议没有波形通道
        c += QStringLiteral("\n/* %1 */\ntypedef struct {\n").arg(comment(tr("每个通道的实际值(跟上位机通道列表里看到的一样)")));
        for (int i = 0; i < channels.size(); ++i) {
            const QString note = channels.at(i).unit.isEmpty() ? channels.at(i).name
                                                                : QStringLiteral("%1 (%2)").arg(channels.at(i).name, channels.at(i).unit);
            c += QStringLiteral("    float %1; /* %2 */\n").arg(names.at(i), comment(note));
        }
        c += QStringLiteral("} %1_values_t;\n\n").arg(prefix);
    }

    if (definition.format == CustomFormat::Text) {
        // 文本：模板换成 printf 格式。{名字:单位} 换成 %g，{*} 不写，{{ }} 是花括号，% 写两遍。
        // argument：这个名字对应的参数表达式
        auto toFormat = [](const QString &pattern, const std::function<QString(const QString &)> &argument, QStringList *args) {
            QString format;
            for (int i = 0; i < pattern.size(); ++i) {
                const QChar ch = pattern.at(i);
                if (ch == QLatin1Char('{') && i + 1 < pattern.size() && pattern.at(i + 1) == QLatin1Char('{')) {
                    format += QLatin1Char('{');
                    ++i;
                } else if (ch == QLatin1Char('}') && i + 1 < pattern.size() && pattern.at(i + 1) == QLatin1Char('}')) {
                    format += QLatin1Char('}');
                    ++i;
                } else if (ch == QLatin1Char('{')) {
                    const int end = int(pattern.indexOf(QLatin1Char('}'), i));
                    const QString inner = pattern.mid(i + 1, end - i - 1).trimmed();
                    i = end;
                    if (inner == QLatin1String("*"))
                        continue;
                    format += QStringLiteral("%g");
                    *args << argument(inner.section(QLatin1Char(':'), 0, 0).trimmed());
                } else if (ch == QLatin1Char('%')) {
                    format += QStringLiteral("%%");
                } else if (ch == QLatin1Char('"') || ch == QLatin1Char('\\')) {
                    format += QLatin1Char('\\') + ch;
                } else {
                    format += ch;
                }
            }
            return format;
        };
        if (!definition.templates.isEmpty()) {
            QStringList args;
            const QString format = toFormat(definition.templates.value(0), [&](const QString &name) {
                const int index = int(std::find_if(channels.begin(), channels.end(), [&](const ChannelMeta &m) { return m.name == name; })
                                      - channels.begin());
                return QStringLiteral("(double)v->%1").arg(names.value(index, QStringLiteral("ch0")));
            }, &args);
            c += QStringLiteral("/* %1 */\n").arg(comment(tr("拼一行文字(带换行)到 buf，返回写了多少字节；单片机的 printf 要打开浮点支持")));
            c += QStringLiteral("static inline int %1_format(const %1_values_t *v, char *buf, size_t size)\n{\n").arg(prefix);
            c += QStringLiteral("    return snprintf(buf, size, \"%1\\n\"%2);\n}\n")
                     .arg(format, args.isEmpty() ? QString() : QStringLiteral(", ") + args.join(QStringLiteral(", ")));
        }
        // 静态通道模板：每行一个函数，参数是这一行里的几个值。变了才调、才发
        for (int t = 0; t < definition.staticTemplates.size(); ++t) {
            QRegularExpression pattern;
            QList<ChannelMeta> metas;
            if (!CustomProtocolDefinition::compileTemplate(definition.staticTemplates.at(t), &pattern, &metas))
                continue;
            QStringList params;
            QSet<QString> usedParams;
            QHash<QString, QString> paramOf;
            for (int i = 0; i < metas.size(); ++i) {
                QString param = identifier(metas.at(i).name, i);
                while (usedParams.contains(param) || param == QLatin1String("buf") || param == QLatin1String("size"))
                    param += QLatin1Char('_');
                usedParams.insert(param);
                paramOf.insert(metas.at(i).name, param);
                params << QStringLiteral("float %1").arg(param);
            }
            QStringList args;
            const QString format = toFormat(definition.staticTemplates.at(t), [&](const QString &name) {
                return QStringLiteral("(double)%1").arg(paramOf.value(name, QStringLiteral("0")));
            }, &args);
            const QString function = definition.staticTemplates.size() > 1 ? QStringLiteral("%1_static%2_format").arg(prefix).arg(t + 1)
                                                                           : QStringLiteral("%1_static_format").arg(prefix);
            c += QStringLiteral("\n/* %1 */\n").arg(comment(tr("静态通道：值变了才拼这一行发出去(%1)").arg(definition.staticTemplates.at(t))));
            c += QStringLiteral("static inline int %1(%2char *buf, size_t size)\n{\n")
                     .arg(function, params.isEmpty() ? QString() : params.join(QStringLiteral(", ")) + QStringLiteral(", "));
            c += QStringLiteral("    return snprintf(buf, size, \"%1\\n\"%2);\n}\n")
                     .arg(format, args.isEmpty() ? QString() : QStringLiteral(", ") + args.join(QStringLiteral(", ")));
        }
        c += QStringLiteral("\n#endif\n");
        *code = c;
        return true;
    }

    // 二进制帧：算出帧长。固定长度就是它；长度字段的按「所有正偏移的字段都在」算，负偏移的(校验、帧尾)接在后面
    const CustomLength &length = definition.length;
    struct Layout
    {
        int total = 0;
        int payload = 0;
    };
    auto layoutOf = [&](const QList<CustomField> &fields, int kind, int matchEnd) {
        Layout layout;
        layout.total = definition.fixedLength(kind);
        if (length.mode != CustomLength::Mode::Field)
            return layout;
        int end = qMax(qMax(int(definition.header.size()), length.offset + length.size), matchEnd);
        int tailRoom = int(definition.tail.size());
        for (const CustomField &field : fields) {
            const int size = CustomProtocolDefinition::typeSize(field.type);
            if (field.offset >= 0)
                end = qMax(end, field.offset + size);
            else
                tailRoom = qMax(tailRoom, -field.offset);
        }
        const int checkSize = CustomProtocolDefinition::checksumSize(definition.checksum.type);
        if (definition.checksum.type != Checksum::Type::None) {
            if (definition.checksum.offset >= 0)
                end = qMax(end, definition.checksum.offset + checkSize);
            else
                tailRoom = qMax(tailRoom, -definition.checksum.offset);
        }
        if (length.includesHeader) {
            layout.total = end + tailRoom;
        } else {
            layout.payload = qMax(0, end - length.payloadStart);
            layout.total = length.payloadStart + layout.payload + length.trailerLength;
        }
        return layout;
    };

    if (definition.checksum.type != Checksum::Type::None)
        c += checksumFunction(definition.checksum.type, prefix) + QLatin1Char('\n');
    c += QStringLiteral("/* %1 */\n").arg(comment(tr("按字节序写 n 个字节")));
    c += QStringLiteral("static inline void %1_put(uint8_t *p, uint64_t v, int n, int big)\n{\n"
                        "    for (int i = 0; i < n; i++) p[big ? n - 1 - i : i] = (uint8_t)(v >> (8 * i));\n}\n\n")
             .arg(prefix);

    // 打包函数：波形帧和每种静态帧共用一套写法。members：结构体里每个字段的成员名；match：认帧的字节写进去
    auto packFunction = [&](const QList<CustomField> &fields, const QStringList &members, const QString &type, const QString &function,
                            const QString &macro, const Layout &layout, int matchOffset, const QByteArray &match) {
        const int total = layout.total;
        auto at = [total](int offset) { return offset >= 0 ? offset : total + offset; };
        QString f;
        f += QStringLiteral("#define %1 %2u\n\n").arg(macro).arg(total);
        f += QStringLiteral("/* %1 */\n").arg(comment(tr("打包一帧到 buf(至少 %1 字节)，返回帧长；值按「原始值 = (实际值 − 偏移) / 系数」换算").arg(macro)));
        f += QStringLiteral("static inline uint32_t %1(const %2 *v, uint8_t *buf)\n{\n").arg(function, type);
        f += QStringLiteral("    memset(buf, 0, %1);\n").arg(macro);
        for (int i = 0; i < definition.header.size(); ++i)
            f += QStringLiteral("    buf[%1] = %2;\n").arg(i).arg(hexByte(quint8(definition.header.at(i))));
        for (int i = 0; i < match.size(); ++i)
            f += QStringLiteral("    buf[%1] = %2; /* %3 */\n").arg(matchOffset + i).arg(hexByte(quint8(match.at(i)))).arg(comment(tr("帧类型")));
        if (length.mode == CustomLength::Mode::Field)
            f += QStringLiteral("    %1_put(buf + %2, %3u, %4, %5); /* %6 */\n")
                     .arg(prefix).arg(length.offset).arg(length.includesHeader ? total : layout.payload).arg(length.size)
                     .arg(length.endian == CustomEndianness::Big ? 1 : 0)
                     .arg(comment(length.includesHeader ? tr("长度：整帧") : tr("长度：数据部分")));
        for (int i = 0; i < fields.size(); ++i) {
            const CustomField &field = fields.at(i);
            const int size = CustomProtocolDefinition::typeSize(field.type);
            const int pos = at(field.offset);
            const QString value = field.bias != 0.0
                                      ? QStringLiteral("(v->%1 - %2) / %3").arg(members.at(i), number(field.bias), number(field.scale))
                                      : (field.scale != 1.0 ? QStringLiteral("v->%1 / %2").arg(members.at(i), number(field.scale))
                                                            : QStringLiteral("v->%1").arg(members.at(i)));
            const int big = field.endian == CustomEndianness::Big ? 1 : 0;
            f += QStringLiteral("    { /* %1 */\n").arg(comment(field.name));
            if (isFloat(field.type)) {
                const QString bits = size == 4 ? QStringLiteral("uint32_t") : QStringLiteral("uint64_t");
                f += QStringLiteral("        %1 f = (%1)(%2);\n        %3 raw;\n        memcpy(&raw, &f, sizeof raw);\n")
                         .arg(QLatin1String(cType(field.type)), value, bits);
            } else {
                f += QStringLiteral("        float x = %1;\n        %2 raw = (%2)(x >= 0 ? x + 0.5f : x - 0.5f);\n")
                         .arg(value, QLatin1String(cType(field.type)));
            }
            f += QStringLiteral("        %1_put(buf + %2, (uint64_t)raw, %3, %4);\n    }\n").arg(prefix).arg(pos).arg(size).arg(big);
        }
        for (int i = 0; i < definition.tail.size(); ++i)
            f += QStringLiteral("    buf[%1] = %2;\n").arg(total - definition.tail.size() + i).arg(hexByte(quint8(definition.tail.at(i))));
        if (definition.checksum.type != Checksum::Type::None) {
            const CustomChecksum &check = definition.checksum;
            const int size = check.size > 0 ? check.size : CustomProtocolDefinition::checksumSize(check.type);
            const int from = at(check.from), to = at(check.to);
            f += QStringLiteral("    %1_put(buf + %2, %3%1_%4(buf + %5, %6u), %7, %8); /* %9 */\n")
                     .arg(prefix).arg(at(check.offset)).arg(check.complement ? QStringLiteral("~") : QString(), checksumCall(check.type))
                     .arg(from).arg(to - from).arg(size).arg(check.endian == CustomEndianness::Big ? 1 : 0)
                     .arg(comment(tr("校验：第 %1 ~ %2 字节").arg(from).arg(to - 1)));
        }
        f += QStringLiteral("    return %1;\n}\n").arg(macro);
        return f;
    };

    c += packFunction(definition.fields, names, prefix + QStringLiteral("_values_t"), prefix + QStringLiteral("_pack"),
                      upper + QStringLiteral("_FRAME_SIZE"),
                      layoutOf(definition.fields, -1, definition.matchBytes.isEmpty() ? 0 : definition.matchOffset + int(definition.matchBytes.size())),
                      definition.matchOffset, definition.matchBytes);

    // 静态帧：每种一个结构体 + 打包函数。值变了才打包发一帧
    for (int k = 0; k < definition.staticFrames.size(); ++k) {
        const CustomStaticFrame &frame = definition.staticFrames.at(k);
        const QString tag = definition.staticFrames.size() > 1 ? QStringLiteral("static%1").arg(k + 1) : QStringLiteral("static");
        QStringList members;
        QSet<QString> usedMembers;
        c += QStringLiteral("\n/* %1 */\ntypedef struct {\n").arg(comment(tr("静态帧(帧类型 %1)：模式、故障码这类变了才发的值")
                                                                       .arg(QString::fromLatin1(frame.matchBytes.toHex(' ')).toUpper())));
        for (int i = 0; i < frame.fields.size(); ++i) {
            QString member = identifier(frame.fields.at(i).name, i);
            while (usedMembers.contains(member))
                member += QLatin1Char('_');
            usedMembers.insert(member);
            members << member;
            const QString note = frame.fields.at(i).unit.isEmpty() ? frame.fields.at(i).name
                                                                    : QStringLiteral("%1 (%2)").arg(frame.fields.at(i).name, frame.fields.at(i).unit);
            c += QStringLiteral("    float %1; /* %2 */\n").arg(member, comment(note));
        }
        c += QStringLiteral("} %1_%2_t;\n\n").arg(prefix, tag);
        c += packFunction(frame.fields, members, QStringLiteral("%1_%2_t").arg(prefix, tag), QStringLiteral("%1_%2_pack").arg(prefix, tag),
                          QStringLiteral("%1_%2_SIZE").arg(upper, tag.toUpper()),
                          layoutOf(frame.fields, k, frame.matchOffset + int(frame.matchBytes.size())), frame.matchOffset, frame.matchBytes);
    }
    c += QStringLiteral("\n#endif\n");
    *code = c;
    return true;
}

} // namespace ProtocolCodegen
