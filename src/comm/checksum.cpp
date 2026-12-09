#include "comm/checksum.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonValue>
#include <QRegularExpression>

#include <cctype>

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

// ---------------------------------------------------------------- 参数化 CRC

namespace Checksum {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Checksum", text);
}

quint64 reflect(quint64 value, int width)
{
    quint64 out = 0;
    for (int i = 0; i < width; ++i) {
        if (value & (quint64(1) << i))
            out |= quint64(1) << (width - 1 - i);
    }
    return out;
}

// 预设名比较时忽略大小写和分隔符："crc16 modbus" == "CRC-16/MODBUS"
QString normalizedName(const QString &name)
{
    QString out;
    for (const QChar c : name) {
        if (c.isLetterOrNumber())
            out += c.toUpper();
    }
    return out;
}

QString hexText(quint64 value, int digits, bool uppercase)
{
    QString text = QString::number(value, 16).rightJustified(digits, QLatin1Char('0'));
    return uppercase ? text.toUpper() : text;
}

}  // namespace

const QList<CrcPreset> &presets()
{
    // 参数和校验值同常见 CRC 计算器、CRC RevEng 目录(校验值是对 ASCII "123456789" 算的)
    static const QList<CrcPreset> list{
        {QStringLiteral("CRC-4/ITU"), {4, 0x3, 0x0, 0x0, true, true}, 0x7},
        {QStringLiteral("CRC-5/EPC"), {5, 0x09, 0x09, 0x00, false, false}, 0x00},
        {QStringLiteral("CRC-5/ITU"), {5, 0x15, 0x00, 0x00, true, true}, 0x07},
        {QStringLiteral("CRC-5/USB"), {5, 0x05, 0x1F, 0x1F, true, true}, 0x19},
        {QStringLiteral("CRC-6/ITU"), {6, 0x03, 0x00, 0x00, true, true}, 0x06},
        {QStringLiteral("CRC-7/MMC"), {7, 0x09, 0x00, 0x00, false, false}, 0x75},
        {QStringLiteral("CRC-8"), {8, 0x07, 0x00, 0x00, false, false}, 0xF4},
        {QStringLiteral("CRC-8/ITU"), {8, 0x07, 0x00, 0x55, false, false}, 0xA1},
        {QStringLiteral("CRC-8/ROHC"), {8, 0x07, 0xFF, 0x00, true, true}, 0xD0},
        {QStringLiteral("CRC-8/MAXIM"), {8, 0x31, 0x00, 0x00, true, true}, 0xA1},
        {QStringLiteral("CRC-16/IBM"), {16, 0x8005, 0x0000, 0x0000, true, true}, 0xBB3D},
        {QStringLiteral("CRC-16/MAXIM"), {16, 0x8005, 0x0000, 0xFFFF, true, true}, 0x44C2},
        {QStringLiteral("CRC-16/USB"), {16, 0x8005, 0xFFFF, 0xFFFF, true, true}, 0xB4C8},
        {QStringLiteral("CRC-16/MODBUS"), {16, 0x8005, 0xFFFF, 0x0000, true, true}, 0x4B37},
        {QStringLiteral("CRC-16/CCITT"), {16, 0x1021, 0x0000, 0x0000, true, true}, 0x2189},
        {QStringLiteral("CRC-16/CCITT-FALSE"), {16, 0x1021, 0xFFFF, 0x0000, false, false}, 0x29B1},
        {QStringLiteral("CRC-16/X25"), {16, 0x1021, 0xFFFF, 0xFFFF, true, true}, 0x906E},
        {QStringLiteral("CRC-16/XMODEM"), {16, 0x1021, 0x0000, 0x0000, false, false}, 0x31C3},
        {QStringLiteral("CRC-16/DNP"), {16, 0x3D65, 0x0000, 0xFFFF, true, true}, 0xEA82},
        {QStringLiteral("CRC-32"), {32, 0x04C11DB7, 0xFFFFFFFF, 0xFFFFFFFF, true, true}, 0xCBF43926},
        {QStringLiteral("CRC-32/MPEG-2"), {32, 0x04C11DB7, 0xFFFFFFFF, 0x00000000, false, false}, 0x0376E6E7},
    };
    return list;
}

bool findPreset(const QString &name, CrcSpec *out)
{
    const QString key = normalizedName(name);
    if (key.isEmpty())
        return false;
    for (const CrcPreset &preset : presets()) {
        if (normalizedName(preset.name) == key) {
            if (out)
                *out = preset.spec;
            return true;
        }
    }
    return false;
}

QString presetName(const CrcSpec &spec)
{
    for (const CrcPreset &preset : presets()) {
        if (preset.spec == spec)
            return preset.name;
    }
    return {};
}

Crc::Crc(const CrcSpec &spec) : m_spec(spec)
{
    if (!m_spec.isValid())
        m_spec.width = 16;
    const quint64 mask = m_spec.mask();
    m_spec.poly &= mask;
    m_spec.init &= mask;
    m_spec.xorOut &= mask;
    m_shift = 64 - m_spec.width;
    if (m_spec.refIn) {
        // 反转输入：寄存器也按反转存，右移
        const quint64 poly = reflect(m_spec.poly, m_spec.width);
        for (quint64 i = 0; i < 256; ++i) {
            quint64 c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = (c & 1) ? (c >> 1) ^ poly : c >> 1;
            m_table[i] = c;
        }
    } else {
        // 不反转：寄存器左对齐到 64 位最高位，任何位宽(包括不到 8 位的)都同一套
        const quint64 poly = m_spec.poly << m_shift;
        const quint64 top = quint64(1) << 63;
        for (quint64 i = 0; i < 256; ++i) {
            quint64 c = i << 56;
            for (int bit = 0; bit < 8; ++bit)
                c = (c & top) ? (c << 1) ^ poly : c << 1;
            m_table[i] = c;
        }
    }
    reset();
}

void Crc::reset()
{
    m_register = m_spec.refIn ? reflect(m_spec.init, m_spec.width) : m_spec.init << m_shift;
}

void Crc::update(QByteArrayView data)
{
    const auto *p = reinterpret_cast<const uchar *>(data.constData());
    const qsizetype count = data.size();
    quint64 reg = m_register;
    if (m_spec.refIn) {
        for (qsizetype i = 0; i < count; ++i)
            reg = m_table[(reg ^ p[i]) & 0xFF] ^ (reg >> 8);
    } else {
        for (qsizetype i = 0; i < count; ++i)
            reg = m_table[((reg >> 56) ^ p[i]) & 0xFF] ^ (reg << 8);
    }
    m_register = reg;
}

quint64 Crc::value() const
{
    quint64 reg = m_spec.refIn ? m_register : m_register >> m_shift;
    // 寄存器的位序跟输入一致；输出要不要反转看 refOut
    if (m_spec.refIn != m_spec.refOut)
        reg = reflect(reg, m_spec.width);
    return (reg ^ m_spec.xorOut) & m_spec.mask();
}

quint64 Crc::compute(const CrcSpec &spec, QByteArrayView data)
{
    Crc crc(spec);
    crc.update(data);
    return crc.value();
}

bool ByteRange::resolve(qint64 size, qint64 *begin, qint64 *stop, QString *error) const
{
    const auto fail = [error](const QString &text) {
        if (error)
            *error = text;
        return false;
    };
    if (start < 0 || excludeTail < 0)
        return fail(tr("字节区间无效：起始偏移和排除字节数不能为负数"));
    qint64 last = end < 0 ? size : end;
    if (last > size)
        return fail(tr("字节区间超出数据长度：结束偏移 %1，数据共 %2 字节").arg(last).arg(size));
    last -= excludeTail;
    if (start > last)
        return fail(tr("字节区间为空：起始偏移 %1 超过可用的结束位置 %2").arg(start).arg(qMax<qint64>(last, 0)));
    *begin = start;
    *stop = last;
    return true;
}

QJsonObject ByteRange::toJson() const
{
    QJsonObject json;
    if (start != 0)
        json.insert(QStringLiteral("start"), double(start));
    if (end >= 0)
        json.insert(QStringLiteral("end"), double(end));
    if (excludeTail != 0)
        json.insert(QStringLiteral("excludeTail"), double(excludeTail));
    return json;
}

ByteRange ByteRange::fromJson(const QJsonObject &json)
{
    ByteRange range;
    range.start = qint64(json.value(QStringLiteral("start")).toDouble(0));
    range.end = qint64(json.value(QStringLiteral("end")).toDouble(-1));
    range.excludeTail = qint64(json.value(QStringLiteral("excludeTail")).toDouble(0));
    return range;
}

QJsonObject OutputFormat::toJson() const
{
    static const char *bases[] = {"hex", "dec", "bin"};
    return {{QStringLiteral("base"), QString::fromLatin1(bases[int(base)])},
            {QStringLiteral("order"), bigEndian ? QStringLiteral("big") : QStringLiteral("little")},
            {QStringLiteral("prefix"), prefix},
            {QStringLiteral("uppercase"), uppercase}};
}

OutputFormat OutputFormat::fromJson(const QJsonObject &json)
{
    OutputFormat output;
    const QString base = json.value(QStringLiteral("base")).toString();
    if (base == QLatin1String("dec"))
        output.base = Base::Dec;
    else if (base == QLatin1String("bin"))
        output.base = Base::Bin;
    output.bigEndian = json.value(QStringLiteral("order")).toString() != QLatin1String("little");
    output.prefix = json.value(QStringLiteral("prefix")).toBool(false);
    output.uppercase = json.value(QStringLiteral("uppercase")).toBool(true);
    return output;
}

QString format(quint64 value, const CrcSpec &spec, const OutputFormat &output)
{
    value &= spec.mask();
    const int bytes = spec.byteCount();
    // 小端：把整字节倒过来
    const auto ordered = [&] {
        if (output.bigEndian || bytes <= 1)
            return value;
        quint64 swapped = 0;
        for (int i = 0; i < bytes; ++i)
            swapped |= ((value >> (8 * i)) & 0xFF) << (8 * (bytes - 1 - i));
        return swapped;
    };
    switch (output.base) {
    case OutputFormat::Base::Dec:
        return QString::number(value);
    case OutputFormat::Base::Bin: {
        // 位宽不到整字节时按位宽写，超过 8 位的按字节序、每字节之间空一格
        if (bytes <= 1)
            return QString::number(value, 2).rightJustified(spec.width, QLatin1Char('0'));
        const quint64 v = ordered();
        QStringList parts;
        for (int i = bytes - 1; i >= 0; --i)
            parts << QString::number((v >> (8 * i)) & 0xFF, 2).rightJustified(8, QLatin1Char('0'));
        return parts.join(QLatin1Char(' '));
    }
    case OutputFormat::Base::Hex:
        break;
    }
    const QString text = hexText(ordered(), bytes * 2, output.uppercase);
    return output.prefix ? QStringLiteral("0x") + text : text;
}

bool parseValue(const QString &text, const CrcSpec &spec, const OutputFormat &output, quint64 *out)
{
    QString t = text.trimmed();
    bool ok = false;
    quint64 value = 0;
    switch (output.base) {
    case OutputFormat::Base::Dec:
        value = t.toULongLong(&ok, 10);
        break;
    case OutputFormat::Base::Bin:
        t.remove(QLatin1Char(' '));
        if (t.startsWith(QLatin1String("0b"), Qt::CaseInsensitive))
            t = t.mid(2);
        ok = !t.isEmpty() && t.size() <= 64;
        if (ok)
            value = t.toULongLong(&ok, 2);
        break;
    case OutputFormat::Base::Hex:
        t.remove(QLatin1Char(' '));
        if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
            t = t.mid(2);
        ok = !t.isEmpty() && t.size() <= 16;
        if (ok)
            value = t.toULongLong(&ok, 16);
        break;
    }
    if (!ok || (value & ~spec.mask()))
        return false;
    // 小端写满整字节的：倒回来
    const int bytes = spec.byteCount();
    const bool fullBytes = output.base == OutputFormat::Base::Hex ? t.size() == bytes * 2
                                                                   : output.base == OutputFormat::Base::Bin && t.size() == bytes * 8;
    if (!output.bigEndian && bytes > 1 && fullBytes) {
        quint64 swapped = 0;
        for (int i = 0; i < bytes; ++i)
            swapped |= ((value >> (8 * i)) & 0xFF) << (8 * (bytes - 1 - i));
        value = swapped;
    }
    *out = value;
    return true;
}

bool parseHexBytes(const QString &text, QByteArray *out, QString *error)
{
    QString digits;
    static const QRegularExpression prefix(QStringLiteral("0[xX]"));
    QString t = text;
    t.replace(prefix, QStringLiteral(" "));
    for (const QChar c : std::as_const(t)) {
        if (c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char(';') || c == QLatin1Char('-') || c == QLatin1Char(':'))
            continue;
        if (c.unicode() > 0x7F || !std::isxdigit(static_cast<unsigned char>(c.toLatin1()))) {
            if (error)
                *error = tr("十六进制数据中有无效字符「%1」").arg(c);
            return false;
        }
        digits += c;
    }
    if (digits.size() % 2 != 0) {
        if (error)
            *error = tr("十六进制数据的位数为奇数，每个字节需要两位");
        return false;
    }
    *out = QByteArray::fromHex(digits.toLatin1());
    return true;
}

QJsonObject specToJson(const CrcSpec &spec)
{
    const auto hex = [](quint64 v) { return QStringLiteral("0x") + QString::number(v, 16).toUpper(); };
    return {{QStringLiteral("width"), spec.width},
            {QStringLiteral("poly"), hex(spec.poly)},
            {QStringLiteral("init"), hex(spec.init)},
            {QStringLiteral("xorOut"), hex(spec.xorOut)},
            {QStringLiteral("refIn"), spec.refIn},
            {QStringLiteral("refOut"), spec.refOut}};
}

bool specFromJson(const QJsonObject &json, CrcSpec *out, QString *error)
{
    // 64 位的值 JSON 数字存不下，用十六进制字符串；也认数字
    const auto number = [&json](const char *key, quint64 *value) {
        const QJsonValue v = json.value(QLatin1String(key));
        if (v.isUndefined())
            return true;
        if (v.isDouble()) {
            *value = quint64(v.toDouble());
            return v.toDouble() >= 0;
        }
        QString text = v.toString().trimmed();
        if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
            text = text.mid(2);
        bool ok = false;
        *value = text.toULongLong(&ok, 16);
        return ok;
    };
    CrcSpec spec;
    spec.width = json.value(QStringLiteral("width")).toInt(spec.width);
    spec.refIn = json.value(QStringLiteral("refIn")).toBool(false);
    spec.refOut = json.value(QStringLiteral("refOut")).toBool(false);
    if (!spec.isValid() || !number("poly", &spec.poly) || !number("init", &spec.init) || !number("xorOut", &spec.xorOut)) {
        if (error)
            *error = tr("CRC 参数无效：位宽须为 1~64，多项式、初值、结果异或值须为十六进制数");
        return false;
    }
    if ((spec.poly | spec.init | spec.xorOut) & ~spec.mask()) {
        if (error)
            *error = tr("CRC 参数超出位宽：%1 位的多项式、初值、结果异或值最多 %2 位十六进制数")
                         .arg(spec.width)
                         .arg((spec.width + 3) / 4);
        return false;
    }
    *out = spec;
    return true;
}

CrcSpec Settings::effectiveSpec() const
{
    CrcSpec found;
    return findPreset(preset, &found) ? found : spec;
}

QJsonObject Settings::toJson() const
{
    QJsonObject json;
    CrcSpec found;
    if (findPreset(preset, &found))
        json.insert(QStringLiteral("model"), preset);
    else
        json.insert(QStringLiteral("spec"), specToJson(spec));
    if (!range.isWhole())
        json.insert(QStringLiteral("range"), range.toJson());
    json.insert(QStringLiteral("output"), output.toJson());
    json.insert(QStringLiteral("input"), QStringLiteral("raw"));
    return json;
}

Settings Settings::fromJson(const QJsonObject &json)
{
    Settings settings;
    const QString model = json.value(QStringLiteral("model")).toString();
    if (!model.isEmpty() && findPreset(model, &settings.spec)) {
        // 按预设存的：名称统一成目录里的写法
        for (const CrcPreset &preset : presets()) {
            if (normalizedName(preset.name) == normalizedName(model))
                settings.preset = preset.name;
        }
    } else {
        settings.preset.clear();
        if (!specFromJson(json.value(QStringLiteral("spec")).toObject(), &settings.spec))
            settings.spec = CrcSpec{};
    }
    settings.range = ByteRange::fromJson(json.value(QStringLiteral("range")).toObject());
    settings.output = OutputFormat::fromJson(json.value(QStringLiteral("output")).toObject());
    return settings;
}

bool computeData(QByteArrayView data, const CrcSpec &spec, const ByteRange &range, Result *result, QString *error)
{
    qint64 begin = 0;
    qint64 stop = 0;
    if (!range.resolve(data.size(), &begin, &stop, error))
        return false;
    result->value = Crc::compute(spec, data.sliced(begin, stop - begin));
    result->bytes = stop - begin;
    return true;
}

bool computeFile(const QString &path, const CrcSpec &spec, const ByteRange &range, Result *result, QString *error,
                 const Progress &progress)
{
    const auto fail = [error](const QString &text) {
        if (error)
            *error = text;
        return false;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(tr("无法打开文件「%1」：%2").arg(path, file.errorString()));
    qint64 begin = 0;
    qint64 stop = 0;
    if (!range.resolve(file.size(), &begin, &stop, error))
        return false;
    if (begin > 0 && !file.seek(begin))
        return fail(tr("无法读取文件「%1」：%2").arg(path, file.errorString()));
    Crc crc(spec);
    const qint64 total = stop - begin;
    qint64 done = 0;
    QByteArray buffer(1 << 20, Qt::Uninitialized);  // 1 MiB 一块
    if (progress && !progress(0, total))
        return fail(tr("已取消"));
    while (done < total) {
        const qint64 n = file.read(buffer.data(), qMin<qint64>(buffer.size(), total - done));
        if (n <= 0)
            return fail(tr("无法读取文件「%1」：%2").arg(path, n < 0 ? file.errorString() : tr("文件在读取过程中变短")));
        crc.update(QByteArrayView(buffer.constData(), n));
        done += n;
        if (progress && !progress(done, total))
            return fail(tr("已取消"));
    }
    result->value = crc.value();
    result->bytes = total;
    return true;
}

}  // namespace Checksum
