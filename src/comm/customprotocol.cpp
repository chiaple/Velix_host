#include "comm/customprotocol.h"
#include "comm/scriptprotocol.h"

#include "comm/justfloatparser.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <limits>
#include <QHash>
#include <QJsonValue>
#include <QStringList>
#include <QtGlobal>

#include <cmath>
#include <cstring>
#include <utility>

namespace {

void setError(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

// "AA 55" / "AA55" / "0xAA, 0x55" 都接受，返回真正的字节
bool parseHex(const QString &text, QByteArray *out, QString *error)
{
    QString cleaned = text.trimmed();
    cleaned.replace(QStringLiteral("0x"), QString(), Qt::CaseInsensitive);

    QString digits;
    digits.reserve(cleaned.size());
    for (const QChar c : cleaned) {
        if (c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char('_') || c == QLatin1Char('-'))
            continue;
        const bool hex = c.isDigit() || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
                         || (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
        if (!hex) {
            setError(error, QCoreApplication::translate("CustomProtocol", "十六进制里出现了不认识的字符「%1」").arg(c));
            return false;
        }
        digits.append(c);
    }

    if (digits.size() % 2 != 0) {
        setError(error, QCoreApplication::translate("CustomProtocol", "十六进制要写成完整字节，比如 AA 55"));
        return false;
    }
    *out = QByteArray::fromHex(digits.toLatin1());
    if (out->size() * 2 != digits.size()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "十六进制解析失败"));
        return false;
    }
    return true;
}

QString hexText(const QByteArray &bytes)
{
    QStringList parts;
    parts.reserve(bytes.size());
    for (const char ch : bytes)
        parts << QStringLiteral("%1").arg(int(uchar(ch)), 2, 16, QLatin1Char('0')).toUpper();
    return parts.join(QLatin1Char(' '));
}

QString fieldTypeName(CustomFieldType type)
{
    switch (type) {
    case CustomFieldType::UInt8:
        return QStringLiteral("u8");
    case CustomFieldType::Int8:
        return QStringLiteral("i8");
    case CustomFieldType::UInt16:
        return QStringLiteral("u16");
    case CustomFieldType::Int16:
        return QStringLiteral("i16");
    case CustomFieldType::UInt32:
        return QStringLiteral("u32");
    case CustomFieldType::Int32:
        return QStringLiteral("i32");
    case CustomFieldType::Float32:
        return QStringLiteral("f32");
    case CustomFieldType::Float64:
        return QStringLiteral("f64");
    }
    return {};
}

bool fieldTypeFromName(QString name, CustomFieldType *out)
{
    name = name.trimmed().toLower();
    if (name == QLatin1String("u8") || name == QLatin1String("uint8"))
        *out = CustomFieldType::UInt8;
    else if (name == QLatin1String("i8") || name == QLatin1String("int8"))
        *out = CustomFieldType::Int8;
    else if (name == QLatin1String("u16") || name == QLatin1String("uint16"))
        *out = CustomFieldType::UInt16;
    else if (name == QLatin1String("i16") || name == QLatin1String("int16"))
        *out = CustomFieldType::Int16;
    else if (name == QLatin1String("u32") || name == QLatin1String("uint32"))
        *out = CustomFieldType::UInt32;
    else if (name == QLatin1String("i32") || name == QLatin1String("int32"))
        *out = CustomFieldType::Int32;
    else if (name == QLatin1String("f32") || name == QLatin1String("float"))
        *out = CustomFieldType::Float32;
    else if (name == QLatin1String("f64") || name == QLatin1String("double"))
        *out = CustomFieldType::Float64;
    else
        return false;
    return true;
}

QString endianName(CustomEndianness endian)
{
    return endian == CustomEndianness::Little ? QStringLiteral("little") : QStringLiteral("big");
}

bool endianFromName(QString name, CustomEndianness *out)
{
    name = name.trimmed().toLower();
    if (name.isEmpty() || name == QLatin1String("little") || name == QLatin1String("le")) {
        *out = CustomEndianness::Little;
        return true;
    }
    if (name == QLatin1String("big") || name == QLatin1String("be")) {
        *out = CustomEndianness::Big;
        return true;
    }
    return false;
}

QString checksumTypeName(CustomChecksum::Type type)
{
    return Checksum::name(type);
}

bool checksumTypeFromName(const QString &name, CustomChecksum::Type *out)
{
    return Checksum::fromName(name, out);
}

// 按字节读无符号整数。逐字节移位，不依赖本机字节序
quint64 readUnsigned(const uchar *p, int size, CustomEndianness endian)
{
    quint64 value = 0;
    if (endian == CustomEndianness::Little) {
        for (int i = size - 1; i >= 0; --i)
            value = (value << 8) | p[i];
    } else {
        for (int i = 0; i < size; ++i)
            value = (value << 8) | p[i];
    }
    return value;
}

qsizetype resolveOffset(int offset, qsizetype frameSize)
{
    return offset >= 0 ? qsizetype(offset) : frameSize + offset;
}

bool checksumRange(const CustomChecksum &checksum, qsizetype frameSize, qsizetype *from, qsizetype *to)
{
    *from = resolveOffset(checksum.from, frameSize);
    *to = resolveOffset(checksum.to, frameSize);
    return *from >= 0 && *to <= frameSize && *from <= *to;
}

} // namespace

int CustomProtocolDefinition::typeSize(CustomFieldType type)
{
    switch (type) {
    case CustomFieldType::UInt8:
    case CustomFieldType::Int8:
        return 1;
    case CustomFieldType::UInt16:
    case CustomFieldType::Int16:
        return 2;
    case CustomFieldType::UInt32:
    case CustomFieldType::Int32:
    case CustomFieldType::Float32:
        return 4;
    case CustomFieldType::Float64:
        return 8;
    }
    return 0;
}

int CustomProtocolDefinition::checksumSize(CustomChecksum::Type type)
{
    return Checksum::size(type);
}

bool CustomProtocolDefinition::validate(QString *error) const
{
    auto fail = [error](const QString &message) {
        setError(error, message);
        return false;
    };

    if (name.trimmed().isEmpty())
        return fail(QCoreApplication::translate("CustomProtocol", "协议名不能为空"));
    QString syntaxError;
    if (!descriptors.validate(&syntaxError))
        return fail(syntaxError);

    if (format == CustomFormat::Script) {
        if (scriptChannels.isEmpty())
            return fail(QCoreApplication::translate("CustomProtocol", "至少要有一个通道"));
        if (scriptChannels.size() > JustFloatParser::kMaxChannels)
            return fail(QCoreApplication::translate("CustomProtocol", "通道太多了（最多 %1 个）").arg(JustFloatParser::kMaxChannels));
        QString scriptError;
        if (!ScriptProtocolParser::check(script, &scriptError))
            return fail(scriptError);
        return true;
    }
    if (format == CustomFormat::Text) {
        if (templates.isEmpty() && staticTemplates.isEmpty())
            return fail(QCoreApplication::translate("CustomProtocol", "至少要写一行模板"));
        if (templates.size() > 64 || staticTemplates.size() > 64)
            return fail(QCoreApplication::translate("CustomProtocol", "模板太多了（最多 64 行）"));
        QHash<QString, QString> units;  // 同一个名字在几行模板里单位要一样
        for (int i = 0; i < templates.size(); ++i) {
            QRegularExpression pattern;
            QList<ChannelMeta> names;
            QString templateError;
            if (!compileTemplate(templates.at(i), &pattern, &names, &templateError))
                return fail(templates.size() > 1 ? QCoreApplication::translate("CustomProtocol", "第 %1 行模板：%2").arg(i + 1).arg(templateError)
                                                 : templateError);
            for (const ChannelMeta &meta : names) {
                const auto found = units.constFind(meta.name);
                if (found != units.cend() && *found != meta.unit)
                    return fail(QCoreApplication::translate("CustomProtocol", "通道 %1 在不同的模板里单位不一样（%2 和 %3）")
                                    .arg(meta.name, found->isEmpty() ? QCoreApplication::translate("CustomProtocol", "没写") : *found,
                                         meta.unit.isEmpty() ? QCoreApplication::translate("CustomProtocol", "没写") : meta.unit));
                units.insert(meta.name, meta.unit);
            }
        }
        if (units.size() > JustFloatParser::kMaxChannels)
            return fail(QCoreApplication::translate("CustomProtocol", "通道太多了（最多 %1 个）").arg(JustFloatParser::kMaxChannels));
        // 静态通道模板：名字不能跟波形通道重名(一个名字只能是一种)
        for (int i = 0; i < staticTemplates.size(); ++i) {
            QRegularExpression pattern;
            QList<ChannelMeta> names;
            QString templateError;
            if (!compileTemplate(staticTemplates.at(i), &pattern, &names, &templateError))
                return fail(QCoreApplication::translate("CustomProtocol", "静态通道模板第 %1 行：%2").arg(i + 1).arg(templateError));
            for (const ChannelMeta &meta : names) {
                if (units.contains(meta.name))
                    return fail(QCoreApplication::translate("CustomProtocol", "「%1」既是波形通道又是静态通道，换个名字").arg(meta.name));
            }
        }
        return true;
    }
    if (header.size() > 256)
        return fail(QCoreApplication::translate("CustomProtocol", "帧头太长了（最多 256 字节）"));
    if (tail.size() > 256)
        return fail(QCoreApplication::translate("CustomProtocol", "帧尾太长了（最多 256 字节）"));

    if (length.mode == CustomLength::Mode::Fixed) {
        if (length.frameLength <= 0)
            return fail(QCoreApplication::translate("CustomProtocol", "固定长度要大于 0"));
        if (length.frameLength > kMaxFrameLength)
            return fail(QCoreApplication::translate("CustomProtocol", "固定长度太大（最多 %1 字节）").arg(kMaxFrameLength));
        if (length.frameLength < header.size())
            return fail(QCoreApplication::translate("CustomProtocol", "固定长度比帧头还短"));
        if (length.frameLength < tail.size())
            return fail(QCoreApplication::translate("CustomProtocol", "固定长度比帧尾还短"));
    } else {
        if (length.offset < 0)
            return fail(QCoreApplication::translate("CustomProtocol", "长度字段的偏移不能是负数"));
        if (length.size != 1 && length.size != 2 && length.size != 4)
            return fail(QCoreApplication::translate("CustomProtocol", "长度字段只能是 1、2 或 4 字节"));
        if (length.offset + length.size > kMaxFrameLength)
            return fail(QCoreApplication::translate("CustomProtocol", "长度字段的位置太靠后了"));
        if (!length.includesHeader) {
            if (length.payloadStart < header.size())
                return fail(QCoreApplication::translate("CustomProtocol", "payloadStart 不能小于帧头长度"));
            if (length.trailerLength < tail.size())
                return fail(QCoreApplication::translate("CustomProtocol", "trailerLength 比帧尾还短"));
            if (checksum.type != CustomChecksum::Type::None && checksum.offset < 0
                && -checksum.offset > length.trailerLength) {
                return fail(QCoreApplication::translate("CustomProtocol", "校验值在帧尾倒数 %1 字节，但 trailerLength 只有 %2")
                                .arg(-checksum.offset)
                                .arg(length.trailerLength));
            }
        }
        if (minimumFrameLength() <= 0)
            return fail(QCoreApplication::translate("CustomProtocol", "一帧至少要有一个字节"));
    }

    if (fields.isEmpty())
        return fail(QCoreApplication::translate("CustomProtocol", "至少要有一个字段"));

    for (int i = 0; i < fields.size(); ++i) {
        const CustomField &field = fields.at(i);
        const int size = typeSize(field.type);
        if (size <= 0)
            return fail(QCoreApplication::translate("CustomProtocol", "第 %1 个字段的类型不对").arg(i + 1));
        if (!std::isfinite(field.scale) || !std::isfinite(field.bias))
            return fail(QCoreApplication::translate("CustomProtocol", "字段「%1」的 scale / bias 不是有效数字")
                            .arg(field.name.isEmpty() ? QStringLiteral("CH%1").arg(i) : field.name));

        if (length.mode == CustomLength::Mode::Fixed) {
            const qsizetype pos = resolveOffset(field.offset, length.frameLength);
            if (pos < 0 || pos + size > length.frameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "字段「%1」超出这一帧的范围").arg(field.name));
        } else {
            if (field.offset >= 0 && field.offset + size > kMaxFrameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "字段「%1」的偏移太大").arg(field.name));
            if (field.offset < 0 && -field.offset > kMaxFrameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "字段「%1」的偏移太大").arg(field.name));
        }
    }

    if (checksum.type != CustomChecksum::Type::None) {
        const int size = checksumSize(checksum.type);
        if (size <= 0)
            return fail(QCoreApplication::translate("CustomProtocol", "校验类型不对"));
        if (checksum.size != 0 && checksum.size != size)
            return fail(QCoreApplication::translate("CustomProtocol", "校验值的 size 跟类型对不上（应该是 %1）").arg(size));

        if (length.mode == CustomLength::Mode::Fixed) {
            const qsizetype pos = resolveOffset(checksum.offset, length.frameLength);
            if (pos < 0 || pos + size > length.frameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "校验值超出这一帧的范围"));
            qsizetype from = 0;
            qsizetype to = 0;
            if (!checksumRange(checksum, length.frameLength, &from, &to))
                return fail(QCoreApplication::translate("CustomProtocol", "校验范围不对（from/to 超出帧范围）"));
            if (from == to)
                return fail(QCoreApplication::translate("CustomProtocol", "校验范围是空的"));
        } else {
            if (checksum.offset >= 0 && checksum.offset + size > kMaxFrameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "校验值的位置太靠后了"));
            if (checksum.offset < 0 && -checksum.offset > kMaxFrameLength)
                return fail(QCoreApplication::translate("CustomProtocol", "校验值的位置太靠后了"));
            if (checksum.from >= 0 && checksum.to >= 0 && checksum.from >= checksum.to)
                return fail(QCoreApplication::translate("CustomProtocol", "校验范围是空的"));
        }
    }

    if (error)
        error->clear();
    return true;
}

CustomProtocolDefinition CustomProtocolDefinition::fromJson(const QJsonObject &json, QString *error)
{
    CustomProtocolDefinition definition;
    if (error)
        error->clear();

    if (json.isEmpty()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "协议定义是空的"));
        return definition;
    }

    const int version = json.value(QStringLiteral("version")).toInt(kVersion);
    if (version != kVersion) {
        setError(error, QCoreApplication::translate("CustomProtocol", "不支持的协议定义版本 %1").arg(version));
        return definition;
    }

    definition.name = json.value(QStringLiteral("name")).toString().trimmed();
    definition.notes = json.value(QStringLiteral("notes")).toString();
    definition.descriptors = DescriptorSyntax::fromJson(json.value(QStringLiteral("descriptors")).toObject());

    // 老定义没有 format：都是二进制
    const QString format = json.value(QStringLiteral("format")).toString(QStringLiteral("binary")).trimmed().toLower();
    if (format == QLatin1String("text")) {
        definition.format = CustomFormat::Text;
        const QJsonArray templatesJson = json.value(QStringLiteral("templates")).toArray();
        for (const QJsonValue &value : templatesJson) {
            const QString line = value.toString();
            if (!line.trimmed().isEmpty())
                definition.templates.append(line.trimmed());
        }
        for (const QJsonValue &value : json.value(QStringLiteral("staticTemplates")).toArray()) {
            const QString line = value.toString();
            if (!line.trimmed().isEmpty())
                definition.staticTemplates.append(line.trimmed());
        }
        QString validation;
        if (!definition.validate(&validation))
            setError(error, validation);
        return definition;
    }
    if (format == QLatin1String("script")) {
        definition.format = CustomFormat::Script;
        definition.script = json.value(QStringLiteral("script")).toString();
        for (const QJsonValue &value : json.value(QStringLiteral("channels")).toArray()) {
            const QJsonObject channel = value.toObject();
            const QString name = channel.value(QStringLiteral("name")).toString().trimmed();
            if (!name.isEmpty())
                definition.scriptChannels.append({name, channel.value(QStringLiteral("unit")).toString().trimmed()});
        }
        QString validation;
        if (!definition.validate(&validation))
            setError(error, validation);
        return definition;
    }
    if (format != QLatin1String("binary")) {
        setError(error, QCoreApplication::translate("CustomProtocol", "format 只能是 binary、text 或 script"));
        return definition;
    }

    if (!parseHex(json.value(QStringLiteral("header")).toString(), &definition.header, error))
        return definition;
    if (!parseHex(json.value(QStringLiteral("tail")).toString(), &definition.tail, error))
        return definition;

    const QJsonObject lengthJson = json.value(QStringLiteral("length")).toObject();
    if (lengthJson.isEmpty()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "缺少 length（帧长怎么算）"));
        return definition;
    }
    const QString lengthMode = lengthJson.value(QStringLiteral("mode")).toString(QStringLiteral("fixed"))
                                   .trimmed().toLower();
    if (lengthMode == QLatin1String("fixed")) {
        definition.length.mode = CustomLength::Mode::Fixed;
        definition.length.frameLength = lengthJson.value(QStringLiteral("frame")).toInt(0);
    } else if (lengthMode == QLatin1String("field")) {
        definition.length.mode = CustomLength::Mode::Field;
        definition.length.offset = lengthJson.value(QStringLiteral("offset")).toInt(0);
        definition.length.size = lengthJson.value(QStringLiteral("size")).toInt(1);
        if (!endianFromName(lengthJson.value(QStringLiteral("endian")).toString(), &definition.length.endian)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "长度字段的 endian 只能是 little 或 big"));
            return definition;
        }
        definition.length.includesHeader = lengthJson.value(QStringLiteral("includesHeader")).toBool(true);
        definition.length.payloadStart = lengthJson.value(QStringLiteral("payloadStart"))
                                             .toInt(int(definition.header.size()));
        definition.length.trailerLength = lengthJson.value(QStringLiteral("trailerLength")).toInt(0);
    } else {
        setError(error, QCoreApplication::translate("CustomProtocol", "length.mode 只能是 fixed 或 field"));
        return definition;
    }

    const QJsonArray fieldsJson = json.value(QStringLiteral("fields")).toArray();
    if (fieldsJson.isEmpty()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "至少要写一个 fields"));
        return definition;
    }
    for (int i = 0; i < fieldsJson.size(); ++i) {
        const QJsonObject fieldJson = fieldsJson.at(i).toObject();
        CustomField field;
        field.name = fieldJson.value(QStringLiteral("name")).toString().trimmed();
        if (field.name.isEmpty())
            field.name = QStringLiteral("CH%1").arg(i);
        field.unit = fieldJson.value(QStringLiteral("unit")).toString().trimmed();

        if (!fieldJson.contains(QStringLiteral("type"))) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字段缺少 type").arg(i + 1));
            return definition;
        }
        if (!fieldTypeFromName(fieldJson.value(QStringLiteral("type")).toString(), &field.type)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字段的类型不认识：%2")
                                .arg(i + 1)
                                .arg(fieldJson.value(QStringLiteral("type")).toString()));
            return definition;
        }
        if (!fieldJson.contains(QStringLiteral("offset"))) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字段缺少 offset").arg(i + 1));
            return definition;
        }
        field.offset = fieldJson.value(QStringLiteral("offset")).toInt(0);
        if (!endianFromName(fieldJson.value(QStringLiteral("endian")).toString(), &field.endian)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字段的 endian 只能是 little 或 big").arg(i + 1));
            return definition;
        }
        field.scale = fieldJson.value(QStringLiteral("scale")).toDouble(1.0);
        field.bias = fieldJson.value(QStringLiteral("bias")).toDouble(0.0);
        definition.fields.append(field);
    }

    const QJsonObject checksumJson = json.value(QStringLiteral("checksum")).toObject();
    if (!checksumJson.isEmpty()) {
        if (!checksumTypeFromName(checksumJson.value(QStringLiteral("type")).toString(),
                                  &definition.checksum.type)) {
            setError(error, QCoreApplication::translate("CustomProtocol", "checksum.type 不认识：%1")
                                .arg(checksumJson.value(QStringLiteral("type")).toString()));
            return definition;
        }
        if (definition.checksum.type != CustomChecksum::Type::None) {
            if (!checksumJson.contains(QStringLiteral("offset")) || !checksumJson.contains(QStringLiteral("from"))
                || !checksumJson.contains(QStringLiteral("to"))) {
                setError(error, QCoreApplication::translate("CustomProtocol", "checksum 需要 offset、from、to"));
                return definition;
            }
            definition.checksum.offset = checksumJson.value(QStringLiteral("offset")).toInt(0);
            definition.checksum.size = checksumJson.value(QStringLiteral("size")).toInt(0);
            if (!endianFromName(checksumJson.value(QStringLiteral("endian")).toString(),
                                &definition.checksum.endian)) {
                setError(error, QCoreApplication::translate("CustomProtocol", "校验值的 endian 只能是 little 或 big"));
                return definition;
            }
            definition.checksum.from = checksumJson.value(QStringLiteral("from")).toInt(0);
            definition.checksum.to = checksumJson.value(QStringLiteral("to")).toInt(0);
            definition.checksum.complement =
                checksumJson.value(QStringLiteral("complement")).toBool(false);
        }
    }

    QString validation;
    if (!definition.validate(&validation)) {
        setError(error, validation);
        return definition;
    }
    return definition;
}

QJsonObject CustomProtocolDefinition::toJson() const
{
    QJsonObject json;
    json[QStringLiteral("version")] = kVersion;
    json[QStringLiteral("name")] = name;
    if (!descriptors.isDefault())
        json[QStringLiteral("descriptors")] = descriptors.toJson();
    if (format == CustomFormat::Script) {
        json[QStringLiteral("format")] = QStringLiteral("script");
        json[QStringLiteral("script")] = script;
        QJsonArray channels;
        for (const ChannelMeta &channel : scriptChannels)
            channels.append(QJsonObject{{QStringLiteral("name"), channel.name}, {QStringLiteral("unit"), channel.unit}});
        json[QStringLiteral("channels")] = channels;
        if (!notes.isEmpty())
            json[QStringLiteral("notes")] = notes;
        return json;
    }
    if (format == CustomFormat::Text) {
        json[QStringLiteral("format")] = QStringLiteral("text");
        json[QStringLiteral("templates")] = QJsonArray::fromStringList(templates);
        if (!staticTemplates.isEmpty())
            json[QStringLiteral("staticTemplates")] = QJsonArray::fromStringList(staticTemplates);
        if (!notes.isEmpty())
            json[QStringLiteral("notes")] = notes;
        return json;
    }
    json[QStringLiteral("header")] = hexText(header);
    json[QStringLiteral("tail")] = hexText(tail);
    if (!notes.isEmpty())
        json[QStringLiteral("notes")] = notes;

    QJsonObject lengthJson;
    if (length.mode == CustomLength::Mode::Fixed) {
        lengthJson[QStringLiteral("mode")] = QStringLiteral("fixed");
        lengthJson[QStringLiteral("frame")] = length.frameLength;
    } else {
        lengthJson[QStringLiteral("mode")] = QStringLiteral("field");
        lengthJson[QStringLiteral("offset")] = length.offset;
        lengthJson[QStringLiteral("size")] = length.size;
        lengthJson[QStringLiteral("endian")] = endianName(length.endian);
        lengthJson[QStringLiteral("includesHeader")] = length.includesHeader;
        if (!length.includesHeader) {
            lengthJson[QStringLiteral("payloadStart")] = length.payloadStart;
            lengthJson[QStringLiteral("trailerLength")] = length.trailerLength;
        }
    }
    json[QStringLiteral("length")] = lengthJson;

    QJsonArray fieldsJson;
    for (const CustomField &field : fields) {
        QJsonObject fieldJson;
        fieldJson[QStringLiteral("name")] = field.name;
        fieldJson[QStringLiteral("unit")] = field.unit;
        fieldJson[QStringLiteral("type")] = fieldTypeName(field.type);
        fieldJson[QStringLiteral("endian")] = endianName(field.endian);
        fieldJson[QStringLiteral("offset")] = field.offset;
        fieldJson[QStringLiteral("scale")] = field.scale;
        fieldJson[QStringLiteral("bias")] = field.bias;
        fieldsJson.append(fieldJson);
    }
    json[QStringLiteral("fields")] = fieldsJson;

    QJsonObject checksumJson;
    checksumJson[QStringLiteral("type")] = checksumTypeName(checksum.type);
    if (checksum.type != CustomChecksum::Type::None) {
        checksumJson[QStringLiteral("offset")] = checksum.offset;
        checksumJson[QStringLiteral("size")] = checksum.size;
        checksumJson[QStringLiteral("endian")] = endianName(checksum.endian);
        checksumJson[QStringLiteral("from")] = checksum.from;
        checksumJson[QStringLiteral("to")] = checksum.to;
        checksumJson[QStringLiteral("complement")] = checksum.complement;
    }
    json[QStringLiteral("checksum")] = checksumJson;
    return json;
}

QList<ChannelMeta> CustomProtocolDefinition::channels() const
{
    if (format == CustomFormat::Script)
        return scriptChannels;
    if (format == CustomFormat::Text) {
        QList<ChannelMeta> result;
        QStringList seen;
        for (const QString &line : templates) {
            QRegularExpression pattern;
            QList<ChannelMeta> names;
            if (!compileTemplate(line, &pattern, &names))
                continue;
            for (const ChannelMeta &meta : names) {
                if (!seen.contains(meta.name)) {
                    seen.append(meta.name);
                    result.append(meta);
                }
            }
        }
        return result;
    }
    QList<ChannelMeta> result;
    result.reserve(fields.size());
    for (int i = 0; i < fields.size(); ++i) {
        const CustomField &field = fields.at(i);
        ChannelMeta meta;
        meta.name = field.name.isEmpty() ? QStringLiteral("CH%1").arg(i) : field.name;
        meta.unit = field.unit;
        result.append(meta);
    }
    return result;
}

qsizetype CustomProtocolDefinition::minimumFrameLength() const
{
    if (length.mode == CustomLength::Mode::Fixed)
        return length.frameLength;

    qsizetype minimum = qMax<qsizetype>(header.size(), length.offset + length.size);
    if (!length.includesHeader)
        minimum = qMax<qsizetype>(minimum, length.payloadStart + length.trailerLength);
    return qMax<qsizetype>(minimum, 1);
}

qsizetype CustomProtocolDefinition::frameLength(QByteArrayView data) const
{
    if (length.mode == CustomLength::Mode::Fixed)
        return length.frameLength > 0 ? length.frameLength : -1;

    const qsizetype need = length.offset + length.size;
    if (need <= 0 || data.size() < need)
        return -1;

    const quint64 raw = readUnsigned(reinterpret_cast<const uchar *>(data.constData()) + length.offset,
                                     length.size, length.endian);
    const qsizetype total = length.includesHeader
                                ? qsizetype(raw)
                                : length.payloadStart + qsizetype(raw) + length.trailerLength;
    if (total < minimumFrameLength() || total > kMaxFrameLength)
        return -1;
    return total;
}

CustomProtocolParser::CustomProtocolParser(CustomProtocolDefinition definition)
    : m_definition(std::move(definition))
{
}

Match CustomProtocolParser::probe(QByteArrayView data) const
{
    // 1. 帧头：开头不匹配就肯定不是；数据比帧头短，可能是还没收全
    const qsizetype headerSize = m_definition.header.size();
    if (headerSize > 0) {
        const qsizetype compared = qMin(data.size(), headerSize);
        if (compared > 0
            && std::memcmp(data.constData(), m_definition.header.constData(), size_t(compared)) != 0)
            return {};
        if (data.size() < headerSize)
            return {Match::NeedMore, 0};
    }

    // 2. 长度字段还没收全
    if (m_definition.length.mode == CustomLength::Mode::Field) {
        const qsizetype need = m_definition.length.offset + m_definition.length.size;
        if (data.size() < need)
            return {Match::NeedMore, 0};
    }

    // 3. 算出整帧长度，等收齐
    const qsizetype total = m_definition.frameLength(data);
    if (total <= 0)
        return {};
    if (data.size() < total)
        return {Match::NeedMore, 0};

    // 4. 帧尾不对：这一帧看起来是假的，让解码器跳过开头一个字节重新找
    const QByteArrayView frame(data.constData(), total);
    if (!tailMatches(frame))
        return {};

    // 有帧尾或校验的更容易确认；都没有时只能说"可能是"
    const bool confirmed = !m_definition.tail.isEmpty()
                           || m_definition.checksum.type != CustomChecksum::Type::None;
    return {confirmed ? Match::Strong : Match::Weak, total};
}

Message CustomProtocolParser::take(QByteArrayView data, qsizetype length)
{
    Message message;
    if (length <= 0 || length > data.size()) {
        message.kind = Message::Kind::Discarded;
        return message;
    }

    const QByteArrayView frame(data.constData(), length);
    if (!tailMatches(frame)) {
        message.kind = Message::Kind::Discarded;
        message.text = QCoreApplication::translate("CustomProtocol", "帧尾不对");
        return message;
    }
    if (!checksumMatches(frame, &message.text)) {
        message.kind = Message::Kind::Discarded;
        return message;
    }

    message.kind = Message::Kind::Frame;
    message.values.reserve(m_definition.fields.size());
    for (const CustomField &field : m_definition.fields) {
        const int size = CustomProtocolDefinition::typeSize(field.type);
        const qsizetype pos = resolveOffset(field.offset, length);
        if (pos < 0 || pos + size > length) {
            message.kind = Message::Kind::Discarded;
            message.values.clear();
            message.text = QCoreApplication::translate("CustomProtocol", "字段 %1 超出了这一帧").arg(field.name);
            return message;
        }

        const uchar *p = reinterpret_cast<const uchar *>(frame.constData()) + pos;
        double raw = 0.0;
        switch (field.type) {
        case CustomFieldType::UInt8:
            raw = p[0];
            break;
        case CustomFieldType::Int8:
            raw = qint8(p[0]);
            break;
        case CustomFieldType::UInt16:
            raw = double(readUnsigned(p, 2, field.endian));
            break;
        case CustomFieldType::Int16:
            raw = double(qint16(readUnsigned(p, 2, field.endian)));
            break;
        case CustomFieldType::UInt32:
            raw = double(readUnsigned(p, 4, field.endian));
            break;
        case CustomFieldType::Int32:
            raw = double(qint32(readUnsigned(p, 4, field.endian)));
            break;
        case CustomFieldType::Float32: {
            const quint32 bits = quint32(readUnsigned(p, 4, field.endian));
            float value = 0.0f;
            std::memcpy(&value, &bits, sizeof(value));
            raw = value;
            break;
        }
        case CustomFieldType::Float64: {
            const quint64 bits = readUnsigned(p, 8, field.endian);
            double value = 0.0;
            std::memcpy(&value, &bits, sizeof(value));
            raw = value;
            break;
        }
        }
        message.values.append(float(raw * field.scale + field.bias));
    }
    return message;
}

bool CustomProtocolParser::tailMatches(QByteArrayView frame) const
{
    if (m_definition.tail.isEmpty())
        return true;
    if (frame.size() < m_definition.tail.size())
        return false;
    return std::memcmp(frame.constData() + frame.size() - m_definition.tail.size(),
                       m_definition.tail.constData(), size_t(m_definition.tail.size())) == 0;
}

bool CustomProtocolParser::checksumMatches(QByteArrayView frame, QString *why) const
{
    const CustomChecksum &checksum = m_definition.checksum;
    if (checksum.type == CustomChecksum::Type::None)
        return true;

    const int size = CustomProtocolDefinition::checksumSize(checksum.type);
    if (size <= 0)
        return false;

    const qsizetype pos = resolveOffset(checksum.offset, frame.size());
    if (pos < 0 || pos + size > frame.size())
        return false;

    qsizetype from = 0;
    qsizetype to = 0;
    if (!checksumRange(checksum, frame.size(), &from, &to))
        return false;

    quint32 expected = Checksum::compute(checksum.type, frame.sliced(from, to - from));

    const quint32 mask = size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
    if (checksum.complement)
        expected = ~expected & mask;

    const quint32 stored = quint32(readUnsigned(reinterpret_cast<const uchar *>(frame.constData()) + pos,
                                               size, checksum.endian));
    if ((stored & mask) == (expected & mask))
        return true;
    if (why)
        *why = QCoreApplication::translate("CustomProtocol", "校验不对：帧里是 0x%1，算出来是 0x%2")
                   .arg(stored & mask, size * 2, 16, QLatin1Char('0'))
                   .arg(expected & mask, size * 2, 16, QLatin1Char('0'))
                   .toUpper().replace(QStringLiteral("0X"), QStringLiteral("0x"));
    return false;
}

std::unique_ptr<ProtocolParser> CustomProtocolDefinition::makeParser() const
{
    if (format == CustomFormat::Text)
        return std::make_unique<TextTemplateParser>(*this);
    if (format == CustomFormat::Script)
        return std::make_unique<ScriptProtocolParser>(*this);
    return std::make_unique<CustomProtocolParser>(*this);
}

bool CustomProtocolDefinition::compileTemplate(const QString &text, QRegularExpression *pattern,
                                               QList<ChannelMeta> *names, QString *error)
{
    // 一个数：正负号可选；0x 开头的十六进制；或者 1、1.5、.5、1e-3 这种十进制
    static const QString kNumber =
        QStringLiteral(R"(([-+]?(?:0[xX][0-9a-fA-F]+|(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)))");
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "模板是空的"));
        return false;
    }

    QString regex = QStringLiteral("^\\s*");
    QList<ChannelMeta> found;
    QString literal;  // 攒着的原样字符，一起转义
    auto flushLiteral = [&] {
        regex += QRegularExpression::escape(literal);
        literal.clear();
    };
    for (qsizetype i = 0; i < trimmed.size(); ++i) {
        const QChar c = trimmed.at(i);
        if (c == QLatin1Char('{') && i + 1 < trimmed.size() && trimmed.at(i + 1) == QLatin1Char('{')) {
            literal += c;
            ++i;
            continue;
        }
        if (c == QLatin1Char('}') && i + 1 < trimmed.size() && trimmed.at(i + 1) == QLatin1Char('}')) {
            literal += c;
            ++i;
            continue;
        }
        if (c == QLatin1Char('}')) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字符的 } 前面没有 {（要写字面上的 } 就写 }}）").arg(i + 1));
            return false;
        }
        if (c.isSpace()) {
            flushLiteral();
            while (i + 1 < trimmed.size() && trimmed.at(i + 1).isSpace())
                ++i;
            regex += QStringLiteral("\\s*");
            continue;
        }
        if (c != QLatin1Char('{')) {
            literal += c;
            continue;
        }
        const qsizetype close = trimmed.indexOf(QLatin1Char('}'), i + 1);
        if (close < 0) {
            setError(error, QCoreApplication::translate("CustomProtocol", "第 %1 个字符的 { 没有配对的 }（要写字面上的 { 就写 {{）").arg(i + 1));
            return false;
        }
        const QString inside = trimmed.mid(i + 1, close - i - 1).trimmed();
        i = close;
        flushLiteral();
        if (inside == QLatin1String("*")) {
            regex += QStringLiteral(".*?");
            continue;
        }
        ChannelMeta meta;
        const qsizetype colon = inside.indexOf(QLatin1Char(':'));
        meta.name = (colon >= 0 ? inside.left(colon) : inside).trimmed();
        meta.unit = colon >= 0 ? inside.mid(colon + 1).trimmed() : QString();
        if (meta.name.isEmpty()) {
            setError(error, QCoreApplication::translate("CustomProtocol", "{ } 里要写通道名，比如 {Speed} 或 {Speed:rpm}"));
            return false;
        }
        for (const ChannelMeta &other : found) {
            if (other.name == meta.name) {
                setError(error, QCoreApplication::translate("CustomProtocol", "同一行模板里 {%1} 写了两次").arg(meta.name));
                return false;
            }
        }
        found.append(meta);
        regex += kNumber;
    }
    flushLiteral();
    regex += QStringLiteral("\\s*$");

    if (found.isEmpty()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "模板里没有 {通道名}，拆不出数"));
        return false;
    }
    QRegularExpression compiled(regex);
    if (!compiled.isValid()) {
        setError(error, QCoreApplication::translate("CustomProtocol", "模板写得不对：%1").arg(compiled.errorString()));
        return false;
    }
    if (pattern)
        *pattern = compiled;
    if (names)
        *names = found;
    return true;
}

TextTemplateParser::TextTemplateParser(const CustomProtocolDefinition &definition)
    : m_name(definition.name)
{
    m_lines.setSyntax(definition.descriptors);
    const QList<ChannelMeta> channels = definition.channels();
    m_channelCount = int(channels.size());
    for (const QString &line : definition.templates) {
        Compiled compiled;
        QList<ChannelMeta> names;
        if (!CustomProtocolDefinition::compileTemplate(line, &compiled.pattern, &names))
            continue;
        for (const ChannelMeta &meta : names) {
            for (int c = 0; c < channels.size(); ++c) {
                if (channels.at(c).name == meta.name) {
                    compiled.channels.append(c);
                    break;
                }
            }
        }
        compiled.pattern.optimize();
        m_templates.append(compiled);
    }
    for (const QString &line : definition.staticTemplates) {
        CompiledStatic compiled;
        if (!CustomProtocolDefinition::compileTemplate(line, &compiled.pattern, &compiled.names))
            continue;
        compiled.pattern.optimize();
        m_staticTemplates.append(compiled);
    }
}

namespace {

// 模板里 {名字} 那个位置取出来的数：整数、小数、科学计数法、0x 十六进制，可以带正负号
double templateNumber(QString number)
{
    bool negative = false;
    if (number.startsWith(QLatin1Char('-')) || number.startsWith(QLatin1Char('+'))) {
        negative = number.startsWith(QLatin1Char('-'));
        number.remove(0, 1);
    }
    const double value = number.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? double(number.mid(2).toULongLong(nullptr, 16))
                                                                                       : number.toDouble();
    return negative ? -value : value;
}

} // namespace

bool TextTemplateParser::parseStaticLine(const QString &line, QList<ChannelMeta> *names, QList<float> *values) const
{
    for (const CompiledStatic &compiled : m_staticTemplates) {
        const QRegularExpressionMatch match = compiled.pattern.match(line);
        if (!match.hasMatch())
            continue;
        QList<float> result;
        for (int i = 0; i < compiled.names.size(); ++i)
            result.append(float(templateNumber(match.captured(i + 1))));
        if (names)
            *names = compiled.names;
        if (values)
            *values = result;
        return true;
    }
    return false;
}

Match TextTemplateParser::probe(QByteArrayView data) const
{
    return m_lines.probe(data);
}

bool TextTemplateParser::parseLine(const QString &line, QList<float> *values) const
{
    for (const Compiled &compiled : m_templates) {
        const QRegularExpressionMatch match = compiled.pattern.match(line);
        if (!match.hasMatch())
            continue;
        QList<float> result(m_channelCount, std::numeric_limits<float>::quiet_NaN());
        for (int i = 0; i < compiled.channels.size(); ++i)
            result[compiled.channels.at(i)] = float(templateNumber(match.captured(i + 1)));
        if (values)
            *values = result;
        return true;
    }
    return false;
}

Message TextTemplateParser::take(QByteArrayView data, qsizetype length)
{
    Message message = m_lines.take(data, length);
    QList<float> values;
    QList<ChannelMeta> names;
    if (!message.text.isEmpty() && parseLine(message.text, &values)) {
        message.kind = Message::Kind::Frame;
        message.values = values;
    } else if (!message.text.isEmpty() && message.kind != Message::Kind::StaticValues && parseStaticLine(message.text, &names, &values)) {
        message.kind = Message::Kind::StaticValues;
        message.channels = names;
        message.values = values;
    } else if (message.kind == Message::Kind::Frame) {
        // 对不上模板的数字行(FireWater "1,2,3")不当数据：通道是按模板定的，顺序对不上会把数画到别的通道上
        message.kind = Message::Kind::Text;
        message.values.clear();
    }
    return message;
}
