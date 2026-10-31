#include "comm/customprotocol.h"

#include <QJsonArray>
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
            setError(error, QStringLiteral("十六进制里出现了不认识的字符「%1」").arg(c));
            return false;
        }
        digits.append(c);
    }

    if (digits.size() % 2 != 0) {
        setError(error, QStringLiteral("十六进制要写成完整字节，比如 AA 55"));
        return false;
    }
    *out = QByteArray::fromHex(digits.toLatin1());
    if (out->size() * 2 != digits.size()) {
        setError(error, QStringLiteral("十六进制解析失败"));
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
    switch (type) {
    case CustomChecksum::Type::None:
        return QStringLiteral("none");
    case CustomChecksum::Type::Sum8:
        return QStringLiteral("sum8");
    case CustomChecksum::Type::Xor8:
        return QStringLiteral("xor8");
    case CustomChecksum::Type::Crc8:
        return QStringLiteral("crc8");
    case CustomChecksum::Type::Crc16Modbus:
        return QStringLiteral("crc16-modbus");
    case CustomChecksum::Type::Crc16Ccitt:
        return QStringLiteral("crc16-ccitt");
    case CustomChecksum::Type::Crc32:
        return QStringLiteral("crc32");
    }
    return {};
}

bool checksumTypeFromName(QString name, CustomChecksum::Type *out)
{
    name = name.trimmed().toLower();
    if (name.isEmpty() || name == QLatin1String("none"))
        *out = CustomChecksum::Type::None;
    else if (name == QLatin1String("sum8") || name == QLatin1String("sum"))
        *out = CustomChecksum::Type::Sum8;
    else if (name == QLatin1String("xor8") || name == QLatin1String("xor"))
        *out = CustomChecksum::Type::Xor8;
    else if (name == QLatin1String("crc8"))
        *out = CustomChecksum::Type::Crc8;
    else if (name == QLatin1String("crc16-modbus") || name == QLatin1String("crc16_modbus")
             || name == QLatin1String("modbus"))
        *out = CustomChecksum::Type::Crc16Modbus;
    else if (name == QLatin1String("crc16-ccitt") || name == QLatin1String("crc16_ccitt")
             || name == QLatin1String("ccitt"))
        *out = CustomChecksum::Type::Crc16Ccitt;
    else if (name == QLatin1String("crc32"))
        *out = CustomChecksum::Type::Crc32;
    else
        return false;
    return true;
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

quint8 crc8(const uchar *p, qsizetype size)
{
    quint8 crc = 0;
    for (qsizetype i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x80) ? quint8((crc << 1) ^ 0x07) : quint8(crc << 1);
    }
    return crc;
}

quint16 crc16Modbus(const uchar *p, qsizetype size)
{
    quint16 crc = 0xFFFF;
    for (qsizetype i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? quint16((crc >> 1) ^ 0xA001) : quint16(crc >> 1);
    }
    return crc;
}

quint16 crc16Ccitt(const uchar *p, qsizetype size)
{
    quint16 crc = 0xFFFF;
    for (qsizetype i = 0; i < size; ++i) {
        crc ^= quint16(p[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? quint16((crc << 1) ^ 0x1021) : quint16(crc << 1);
    }
    return crc;
}

quint32 crc32(const uchar *p, qsizetype size)
{
    quint32 crc = 0xFFFFFFFF;
    for (qsizetype i = 0; i < size; ++i) {
        crc ^= p[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
    }
    return ~crc;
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
    switch (type) {
    case CustomChecksum::Type::None:
        return 0;
    case CustomChecksum::Type::Sum8:
    case CustomChecksum::Type::Xor8:
    case CustomChecksum::Type::Crc8:
        return 1;
    case CustomChecksum::Type::Crc16Modbus:
    case CustomChecksum::Type::Crc16Ccitt:
        return 2;
    case CustomChecksum::Type::Crc32:
        return 4;
    }
    return 0;
}

bool CustomProtocolDefinition::validate(QString *error) const
{
    auto fail = [error](const QString &message) {
        setError(error, message);
        return false;
    };

    if (name.trimmed().isEmpty())
        return fail(QStringLiteral("协议名不能为空"));
    if (header.size() > 256)
        return fail(QStringLiteral("帧头太长了（最多 256 字节）"));
    if (tail.size() > 256)
        return fail(QStringLiteral("帧尾太长了（最多 256 字节）"));

    if (length.mode == CustomLength::Mode::Fixed) {
        if (length.frameLength <= 0)
            return fail(QStringLiteral("固定长度要大于 0"));
        if (length.frameLength > kMaxFrameLength)
            return fail(QStringLiteral("固定长度太大（最多 %1 字节）").arg(kMaxFrameLength));
        if (length.frameLength < header.size())
            return fail(QStringLiteral("固定长度比帧头还短"));
        if (length.frameLength < tail.size())
            return fail(QStringLiteral("固定长度比帧尾还短"));
    } else {
        if (length.offset < 0)
            return fail(QStringLiteral("长度字段的偏移不能是负数"));
        if (length.size != 1 && length.size != 2 && length.size != 4)
            return fail(QStringLiteral("长度字段只能是 1、2 或 4 字节"));
        if (length.offset + length.size > kMaxFrameLength)
            return fail(QStringLiteral("长度字段的位置太靠后了"));
        if (!length.includesHeader) {
            if (length.payloadStart < header.size())
                return fail(QStringLiteral("payloadStart 不能小于帧头长度"));
            if (length.trailerLength < tail.size())
                return fail(QStringLiteral("trailerLength 比帧尾还短"));
            if (checksum.type != CustomChecksum::Type::None && checksum.offset < 0
                && -checksum.offset > length.trailerLength) {
                return fail(QStringLiteral("校验值在帧尾倒数 %1 字节，但 trailerLength 只有 %2")
                                .arg(-checksum.offset)
                                .arg(length.trailerLength));
            }
        }
        if (minimumFrameLength() <= 0)
            return fail(QStringLiteral("一帧至少要有一个字节"));
    }

    if (fields.isEmpty())
        return fail(QStringLiteral("至少要有一个字段"));

    for (int i = 0; i < fields.size(); ++i) {
        const CustomField &field = fields.at(i);
        const int size = typeSize(field.type);
        if (size <= 0)
            return fail(QStringLiteral("第 %1 个字段的类型不对").arg(i + 1));
        if (!std::isfinite(field.scale) || !std::isfinite(field.bias))
            return fail(QStringLiteral("字段「%1」的 scale / bias 不是有效数字")
                            .arg(field.name.isEmpty() ? QStringLiteral("CH%1").arg(i) : field.name));

        if (length.mode == CustomLength::Mode::Fixed) {
            const qsizetype pos = resolveOffset(field.offset, length.frameLength);
            if (pos < 0 || pos + size > length.frameLength)
                return fail(QStringLiteral("字段「%1」超出这一帧的范围").arg(field.name));
        } else {
            if (field.offset >= 0 && field.offset + size > kMaxFrameLength)
                return fail(QStringLiteral("字段「%1」的偏移太大").arg(field.name));
            if (field.offset < 0 && -field.offset > kMaxFrameLength)
                return fail(QStringLiteral("字段「%1」的偏移太大").arg(field.name));
        }
    }

    if (checksum.type != CustomChecksum::Type::None) {
        const int size = checksumSize(checksum.type);
        if (size <= 0)
            return fail(QStringLiteral("校验类型不对"));
        if (checksum.size != 0 && checksum.size != size)
            return fail(QStringLiteral("校验值的 size 跟类型对不上（应该是 %1）").arg(size));

        if (length.mode == CustomLength::Mode::Fixed) {
            const qsizetype pos = resolveOffset(checksum.offset, length.frameLength);
            if (pos < 0 || pos + size > length.frameLength)
                return fail(QStringLiteral("校验值超出这一帧的范围"));
            qsizetype from = 0;
            qsizetype to = 0;
            if (!checksumRange(checksum, length.frameLength, &from, &to))
                return fail(QStringLiteral("校验范围不对（from/to 超出帧范围）"));
            if (from == to)
                return fail(QStringLiteral("校验范围是空的"));
        } else {
            if (checksum.offset >= 0 && checksum.offset + size > kMaxFrameLength)
                return fail(QStringLiteral("校验值的位置太靠后了"));
            if (checksum.offset < 0 && -checksum.offset > kMaxFrameLength)
                return fail(QStringLiteral("校验值的位置太靠后了"));
            if (checksum.from >= 0 && checksum.to >= 0 && checksum.from >= checksum.to)
                return fail(QStringLiteral("校验范围是空的"));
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
        setError(error, QStringLiteral("协议定义是空的"));
        return definition;
    }

    const int version = json.value(QStringLiteral("version")).toInt(kVersion);
    if (version != kVersion) {
        setError(error, QStringLiteral("不支持的协议定义版本 %1").arg(version));
        return definition;
    }

    definition.name = json.value(QStringLiteral("name")).toString().trimmed();

    if (!parseHex(json.value(QStringLiteral("header")).toString(), &definition.header, error))
        return definition;
    if (!parseHex(json.value(QStringLiteral("tail")).toString(), &definition.tail, error))
        return definition;
    definition.notes = json.value(QStringLiteral("notes")).toString();

    const QJsonObject lengthJson = json.value(QStringLiteral("length")).toObject();
    if (lengthJson.isEmpty()) {
        setError(error, QStringLiteral("缺少 length（帧长怎么算）"));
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
            setError(error, QStringLiteral("长度字段的 endian 只能是 little 或 big"));
            return definition;
        }
        definition.length.includesHeader = lengthJson.value(QStringLiteral("includesHeader")).toBool(true);
        definition.length.payloadStart = lengthJson.value(QStringLiteral("payloadStart"))
                                             .toInt(int(definition.header.size()));
        definition.length.trailerLength = lengthJson.value(QStringLiteral("trailerLength")).toInt(0);
    } else {
        setError(error, QStringLiteral("length.mode 只能是 fixed 或 field"));
        return definition;
    }

    const QJsonArray fieldsJson = json.value(QStringLiteral("fields")).toArray();
    if (fieldsJson.isEmpty()) {
        setError(error, QStringLiteral("至少要写一个 fields"));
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
            setError(error, QStringLiteral("第 %1 个字段缺少 type").arg(i + 1));
            return definition;
        }
        if (!fieldTypeFromName(fieldJson.value(QStringLiteral("type")).toString(), &field.type)) {
            setError(error, QStringLiteral("第 %1 个字段的类型不认识：%2")
                                .arg(i + 1)
                                .arg(fieldJson.value(QStringLiteral("type")).toString()));
            return definition;
        }
        if (!fieldJson.contains(QStringLiteral("offset"))) {
            setError(error, QStringLiteral("第 %1 个字段缺少 offset").arg(i + 1));
            return definition;
        }
        field.offset = fieldJson.value(QStringLiteral("offset")).toInt(0);
        if (!endianFromName(fieldJson.value(QStringLiteral("endian")).toString(), &field.endian)) {
            setError(error, QStringLiteral("第 %1 个字段的 endian 只能是 little 或 big").arg(i + 1));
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
            setError(error, QStringLiteral("checksum.type 不认识：%1")
                                .arg(checksumJson.value(QStringLiteral("type")).toString()));
            return definition;
        }
        if (definition.checksum.type != CustomChecksum::Type::None) {
            if (!checksumJson.contains(QStringLiteral("offset")) || !checksumJson.contains(QStringLiteral("from"))
                || !checksumJson.contains(QStringLiteral("to"))) {
                setError(error, QStringLiteral("checksum 需要 offset、from、to"));
                return definition;
            }
            definition.checksum.offset = checksumJson.value(QStringLiteral("offset")).toInt(0);
            definition.checksum.size = checksumJson.value(QStringLiteral("size")).toInt(0);
            if (!endianFromName(checksumJson.value(QStringLiteral("endian")).toString(),
                                &definition.checksum.endian)) {
                setError(error, QStringLiteral("校验值的 endian 只能是 little 或 big"));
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
    if (!tailMatches(frame) || !checksumMatches(frame)) {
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

bool CustomProtocolParser::checksumMatches(QByteArrayView frame) const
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

    const uchar *p = reinterpret_cast<const uchar *>(frame.constData()) + from;
    const qsizetype count = to - from;
    quint32 expected = 0;
    switch (checksum.type) {
    case CustomChecksum::Type::None:
        return true;
    case CustomChecksum::Type::Sum8: {
        quint32 sum = 0;
        for (qsizetype i = 0; i < count; ++i)
            sum += p[i];
        expected = sum & 0xFF;
        break;
    }
    case CustomChecksum::Type::Xor8: {
        quint8 value = 0;
        for (qsizetype i = 0; i < count; ++i)
            value ^= p[i];
        expected = value;
        break;
    }
    case CustomChecksum::Type::Crc8:
        expected = crc8(p, count);
        break;
    case CustomChecksum::Type::Crc16Modbus:
        expected = crc16Modbus(p, count);
        break;
    case CustomChecksum::Type::Crc16Ccitt:
        expected = crc16Ccitt(p, count);
        break;
    case CustomChecksum::Type::Crc32:
        expected = crc32(p, count);
        break;
    }

    const quint32 mask = size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
    if (checksum.complement)
        expected = ~expected & mask;

    const quint32 stored = quint32(readUnsigned(reinterpret_cast<const uchar *>(frame.constData()) + pos,
                                               size, checksum.endian));
    return (stored & mask) == (expected & mask);
}
