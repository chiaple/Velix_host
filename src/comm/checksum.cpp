#include "comm/checksum.h"
#include <QCoreApplication>

namespace Checksum {

int size(Type type)
{
    switch (type) {
    case Type::None:
        return 0;
    case Type::Sum8:
    case Type::Xor8:
    case Type::Crc8:
        return 1;
    case Type::Crc16Modbus:
    case Type::Crc16Ccitt:
        return 2;
    case Type::Crc32:
        return 4;
    }
    return 0;
}

quint32 compute(Type type, QByteArrayView data)
{
    const auto *p = reinterpret_cast<const uchar *>(data.constData());
    const qsizetype count = data.size();
    switch (type) {
    case Type::None:
        return 0;
    case Type::Sum8: {
        quint32 sum = 0;
        for (qsizetype i = 0; i < count; ++i)
            sum += p[i];
        return sum & 0xFF;
    }
    case Type::Xor8: {
        quint8 value = 0;
        for (qsizetype i = 0; i < count; ++i)
            value ^= p[i];
        return value;
    }
    case Type::Crc8: {
        quint8 crc = 0;
        for (qsizetype i = 0; i < count; ++i) {
            crc ^= p[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 0x80) ? quint8((crc << 1) ^ 0x07) : quint8(crc << 1);
        }
        return crc;
    }
    case Type::Crc16Modbus: {
        quint16 crc = 0xFFFF;
        for (qsizetype i = 0; i < count; ++i) {
            crc ^= p[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 1) ? quint16((crc >> 1) ^ 0xA001) : quint16(crc >> 1);
        }
        return crc;
    }
    case Type::Crc16Ccitt: {
        quint16 crc = 0xFFFF;
        for (qsizetype i = 0; i < count; ++i) {
            crc ^= quint16(p[i]) << 8;
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 0x8000) ? quint16((crc << 1) ^ 0x1021) : quint16(crc << 1);
        }
        return crc;
    }
    case Type::Crc32: {
        quint32 crc = 0xFFFFFFFF;
        for (qsizetype i = 0; i < count; ++i) {
            crc ^= p[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
        }
        return ~crc;
    }
    }
    return 0;
}

QByteArray encode(quint32 value, int size, bool bigEndian)
{
    QByteArray bytes(size, '\0');
    for (int i = 0; i < size; ++i) {
        const char byte = char((value >> (8 * i)) & 0xFF);
        bytes[bigEndian ? size - 1 - i : i] = byte;
    }
    return bytes;
}

QString name(Type type)
{
    switch (type) {
    case Type::None:
        return QStringLiteral("none");
    case Type::Sum8:
        return QStringLiteral("sum8");
    case Type::Xor8:
        return QStringLiteral("xor8");
    case Type::Crc8:
        return QStringLiteral("crc8");
    case Type::Crc16Modbus:
        return QStringLiteral("crc16-modbus");
    case Type::Crc16Ccitt:
        return QStringLiteral("crc16-ccitt");
    case Type::Crc32:
        return QStringLiteral("crc32");
    }
    return {};
}

bool fromName(QString text, Type *out)
{
    text = text.trimmed().toLower();
    if (text.isEmpty() || text == QLatin1String("none"))
        *out = Type::None;
    else if (text == QLatin1String("sum8") || text == QLatin1String("sum"))
        *out = Type::Sum8;
    else if (text == QLatin1String("xor8") || text == QLatin1String("xor"))
        *out = Type::Xor8;
    else if (text == QLatin1String("crc8"))
        *out = Type::Crc8;
    else if (text == QLatin1String("crc16-modbus") || text == QLatin1String("crc16_modbus")
             || text == QLatin1String("modbus"))
        *out = Type::Crc16Modbus;
    else if (text == QLatin1String("crc16-ccitt") || text == QLatin1String("crc16_ccitt")
             || text == QLatin1String("ccitt"))
        *out = Type::Crc16Ccitt;
    else if (text == QLatin1String("crc32"))
        *out = Type::Crc32;
    else
        return false;
    return true;
}

QString label(Type type)
{
    switch (type) {
    case Type::None:
        return QCoreApplication::translate("Checksum", "不加");
    case Type::Sum8:
        return QCoreApplication::translate("Checksum", "累加和 (Sum8)");
    case Type::Xor8:
        return QCoreApplication::translate("Checksum", "异或 (XOR8)");
    case Type::Crc8:
        return QStringLiteral("CRC8");
    case Type::Crc16Modbus:
        return QStringLiteral("CRC16 (Modbus)");
    case Type::Crc16Ccitt:
        return QStringLiteral("CRC16 (CCITT)");
    case Type::Crc32:
        return QStringLiteral("CRC32");
    }
    return {};
}

}  // namespace Checksum
