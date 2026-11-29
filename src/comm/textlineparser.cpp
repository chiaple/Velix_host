#include "comm/textlineparser.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>

#include "comm/justfloatparser.h"

namespace {

// 能出现在文字行里的字节：可打印 ASCII、Tab、\r，以及 UTF-8 中文这类多字节字符(>= 0x80)。
// 二进制数据里几乎总会有 0x00 这类控制字节，靠这一点和文字区分开
bool isTextByte(uchar c)
{
    return c == '\t' || c == '\r' || (c >= 0x20 && c != 0x7f);
}

// "#CH " 后面的部分："Ia[A], Ib[A], Speed[rpm]"，方括号里是单位，可以省略
QList<ChannelMeta> parseChannelInfo(const QString &spec, const QString &separator)
{
    QList<ChannelMeta> channels;
    const QStringList items = spec.split(separator);
    for (const QString &raw : items) {
        const QString item = raw.trimmed();
        ChannelMeta meta;
        const qsizetype open = item.indexOf(QLatin1Char('['));
        if (open >= 0 && item.endsWith(QLatin1Char(']'))) {
            meta.name = item.left(open).trimmed();
            meta.unit = item.mid(open + 1, item.size() - open - 2).trimmed();
        } else {
            meta.name = item;
        }
        channels.append(meta);
    }
    return channels;
}

// 说明行里能不能用这段文字：不能有替换字符 U+FFFD(收到的字节拼不成合法的 UTF-8，多半是丢了字节、从半个汉字开始收)，
// 不能有控制字符，名字里不能有 '#'(丢了换行时下一行的 "#VAL " 会接在名字里)。
// 不合格的整行不当说明行：照普通文字显示，看得出收坏了，不会拿它建出乱码的通道
bool cleanText(const QString &text, bool allowHash = true)
{
    for (const QChar c : text) {
        if (c == QChar(QChar::ReplacementCharacter) || (c.unicode() < 0x20 && c != QLatin1Char('\t')) || c.unicode() == 0x7f)
            return false;
        if (!allowHash && c == QLatin1Char('#'))
            return false;
    }
    return true;
}

// #VAL 模式=2,故障码=0x01,目标转速[rpm]=1500：名字(可以带 [单位])= 数(整数、小数、科学计数法、0x 十六进制)。
// 有一项写错(没有等号、值不是数、名字里有 '#' 或乱码)整行都不认，返回 false(整行当普通文字显示，看得出写错了)：
// 收的时候丢了字节，两行拼在一起时，往往只有中间那一项是坏的，只跳过坏的那项就会留下拼错的名字。
// 空的项(比如末尾多了个逗号)不算错
bool parseStaticValues(const QString &spec, const DescriptorSyntax &syntax, QList<ChannelMeta> *names, QList<float> *values)
{
    QList<ChannelMeta> parsedNames;
    QList<float> parsedValues;
    for (const QString &raw : spec.split(syntax.separator)) {
        if (raw.trimmed().isEmpty())
            continue;
        const qsizetype equal = raw.indexOf(syntax.assign);
        if (equal <= 0)
            return false;
        const QList<ChannelMeta> meta = parseChannelInfo(raw.left(equal), syntax.separator);
        if (meta.isEmpty() || meta.first().name.isEmpty() || !cleanText(meta.first().name, false))
            return false;
        const QString text = raw.mid(equal + syntax.assign.size()).trimmed();
        bool ok = false;
        double value = 0.0;
        if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) || text.startsWith(QLatin1String("-0x"), Qt::CaseInsensitive)) {
            const bool negative = text.startsWith(QLatin1Char('-'));
            value = double(text.mid(negative ? 3 : 2).toULongLong(&ok, 16));
            if (negative)
                value = -value;
        } else {
            value = text.toDouble(&ok);
        }
        if (!ok || !std::isfinite(value))
            return false;
        parsedNames.append(meta.first());
        parsedValues.append(float(value));
    }
    if (parsedNames.isEmpty())
        return false;
    *names = parsedNames;
    *values = parsedValues;
    return true;
}

// FireWater："1.5,2,3" 或 "前缀:1.5,2,3"，逗号分开的每一项都必须是数字
bool parseFireWater(const QString &line, QList<float> &values)
{
    const qsizetype colon = line.indexOf(QLatin1Char(':'));
    const QString payload = colon >= 0 ? line.mid(colon + 1) : line;
    const QStringList items = payload.split(QLatin1Char(','));
    if (items.size() > JustFloatParser::kMaxChannels)
        return false;

    values.clear();
    for (const QString &item : items) {
        bool ok = false;
        const float value = item.trimmed().toFloat(&ok);
        if (!ok)
            return false;
        values.append(value);
    }
    return true;
}

// 前缀以字母、数字结尾：后面要跟空格(或 Tab)才算
bool needsBoundary(const QString &prefix)
{
    return !prefix.isEmpty() && prefix.back().isLetterOrNumber();
}

} // namespace

QList<DescriptorSyntax::Prefix> DescriptorSyntax::prefixes() const
{
    QList<Prefix> result;
    const Prefix all[] = {{channels, Kind::Channels}, {interval, Kind::Interval}, {deviceId, Kind::DeviceId}, {statics, Kind::Statics}};
    for (const Prefix &prefix : all) {
        if (!prefix.text.isEmpty())
            result.append(prefix);
    }
    std::stable_sort(result.begin(), result.end(), [](const Prefix &a, const Prefix &b) { return a.text.size() > b.text.size(); });
    return result;
}

bool DescriptorSyntax::matches(const QString &line, const QString &prefix, QString *rest)
{
    if (prefix.isEmpty() || !line.startsWith(prefix))
        return false;
    if (needsBoundary(prefix)) {
        if (line.size() <= prefix.size())
            return false;
        const QChar next = line.at(prefix.size());
        if (next != QLatin1Char(' ') && next != QLatin1Char('\t'))
            return false;
    }
    if (rest)
        *rest = line.mid(prefix.size()).trimmed();
    return true;
}

QString DescriptorSyntax::label(Kind kind) const
{
    const QString text = kind == Kind::Channels ? channels : kind == Kind::Interval ? interval : kind == Kind::DeviceId ? deviceId : statics;
    return text.isEmpty() ? QStringLiteral("?") : text;
}

bool DescriptorSyntax::validate(QString *error) const
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    const QString all[] = {channels, interval, deviceId, statics, assign, separator};
    for (const QString &text : all) {
        if (text.contains(QLatin1Char('\n')) || text.contains(QLatin1Char('\r')))
            return fail(QCoreApplication::translate("DescriptorSyntax", "说明行的前缀、分隔符里不能有换行"));
        if (text.size() > 32)
            return fail(QCoreApplication::translate("DescriptorSyntax", "说明行的前缀、分隔符太长了(最多 32 个字)"));
    }
    if (assign.isEmpty() || separator.isEmpty())
        return fail(QCoreApplication::translate("DescriptorSyntax", "「名字和值之间」「各项之间」不能空着"));
    if (assign == separator)
        return fail(QCoreApplication::translate("DescriptorSyntax", "「名字和值之间」和「各项之间」不能一样"));
    const QList<Prefix> list = prefixes();
    for (int i = 0; i < list.size(); ++i) {
        for (int j = i + 1; j < list.size(); ++j) {
            if (list.at(i).text == list.at(j).text)
                return fail(QCoreApplication::translate("DescriptorSyntax", "两种说明行的前缀一样(%1)").arg(list.at(i).text));
        }
    }
    if (error)
        error->clear();
    return true;
}

QJsonObject DescriptorSyntax::toJson() const
{
    return QJsonObject{{QStringLiteral("channels"), channels}, {QStringLiteral("interval"), interval},
                       {QStringLiteral("deviceId"), deviceId}, {QStringLiteral("static"), statics},
                       {QStringLiteral("assign"), assign},     {QStringLiteral("separator"), separator}};
}

DescriptorSyntax DescriptorSyntax::fromJson(const QJsonObject &json)
{
    DescriptorSyntax syntax;
    auto read = [&json](const char *key, QString *out, bool trim) {
        const QJsonValue value = json.value(QLatin1String(key));
        if (value.isString())
            *out = trim ? value.toString().trimmed() : value.toString();
    };
    read("channels", &syntax.channels, true);
    read("interval", &syntax.interval, true);
    read("deviceId", &syntax.deviceId, true);
    read("static", &syntax.statics, true);
    read("assign", &syntax.assign, false);  // 分隔符可以带空格("; ")
    read("separator", &syntax.separator, false);
    return syntax;
}

void TextLineParser::setSyntax(const DescriptorSyntax &syntax)
{
    m_syntax = syntax;
    m_prefixes = syntax.prefixes();
    m_bytePrefixes.clear();
    for (const DescriptorSyntax::Prefix &prefix : std::as_const(m_prefixes))
        m_bytePrefixes.append({prefix.text.toUtf8(), needsBoundary(prefix.text)});
}

Match TextLineParser::probe(QByteArrayView data) const
{
    bool descriptor = false;
    for (const BytePrefix &prefix : m_bytePrefixes) {
        if (data.startsWith(prefix.bytes)) {
            descriptor = true;
            break;
        }
    }
    const qsizetype maxLength = descriptor ? kMaxChannelLineLength : kMaxLineLength;
    const qsizetype limit = qMin<qsizetype>(data.size(), maxLength);
    for (qsizetype i = 0; i < limit; ++i) {
        const auto c = uchar(data[i]);
        if (c == '\n')
            return {Match::Weak, i + 1};
        // 有的设备只用 \r 换行。\r 后面紧跟 \n 就连在一起算一个行尾；
        // \r 正好是这一批的最后一个字节时不等下一批，直接当行尾：
        // 只用 \r 的设备发完一行可能就停了，等下去这一行就一直出不来。
        // 万一下一批开头是 \n，那就是一个空行，解码器会忽略
        if (c == '\r') {
            const bool crlf = i + 1 < data.size() && data[i + 1] == '\n';
            return {Match::Weak, i + (crlf ? 2 : 1)};
        }
        if (!isTextByte(c))
            return {};
    }

    // 还没看到换行：行可能还没收完；超过最大长度就不认为是文字了
    if (data.size() < maxLength)
        return {Match::NeedMore, 0};
    return {};
}

bool TextLineParser::parseInterval(const QString &spec, double *microseconds)
{
    // 数字(可以有小数) + 可选的空格 + 可选的单位。单位不分大小写，µs / us 都行
    static const QRegularExpression pattern(QStringLiteral(R"(^\s*([0-9]*\.?[0-9]+)\s*(us|µs|ms|s)?\s*$)"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(spec);
    if (!match.hasMatch())
        return false;
    const double number = match.captured(1).toDouble();
    const QString unit = match.captured(2).toLower();
    const double scale = unit == QLatin1String("s") ? 1e6 : unit == QLatin1String("ms") ? 1e3 : 1.0;
    const double value = number * scale;
    if (!std::isfinite(value))
        return false;
    if (microseconds)
        *microseconds = value;
    return true;
}

Message TextLineParser::take(QByteArrayView data, qsizetype length)
{
    const QString line = QString::fromUtf8(data.first(length)).trimmed();  // 去掉结尾的 \r\n

    Message message;
    message.text = line;  // 不管拆成哪种，原文都带着：命令行把收到的每一行都显示出来
    for (const DescriptorSyntax::Prefix &prefix : m_prefixes) {
        QString rest;
        if (!DescriptorSyntax::matches(line, prefix.text, &rest))
            continue;
        if (!cleanText(rest))
            break;  // 收坏了的行(乱码、控制字符)：不当说明行，照普通文字显示
        // 写错了(比如 "#DT abc"、一项都对不上的 "#VAL")就不当说明行，照普通文字显示在命令行里，用户看得到哪里写错了
        switch (prefix.kind) {
        case DescriptorSyntax::Kind::Channels: {
            // 名字里有 '#'：多半是丢了换行，下一行接了进来
            const QList<ChannelMeta> channels = parseChannelInfo(rest, m_syntax.separator);
            if (std::any_of(channels.cbegin(), channels.cend(), [](const ChannelMeta &meta) {
                    return !cleanText(meta.name, false) || !cleanText(meta.unit, false);
                }))
                break;
            message.kind = Message::Kind::ChannelInfo;
            message.channels = channels;
            return message;
        }
        case DescriptorSyntax::Kind::Interval:
            if (parseInterval(rest, &message.intervalUs)) {
                message.kind = Message::Kind::FrameInterval;
                return message;
            }
            break;
        case DescriptorSyntax::Kind::Statics:
            if (parseStaticValues(rest, m_syntax, &message.channels, &message.values)) {
                message.kind = Message::Kind::StaticValues;
                return message;
            }
            message.channels.clear();
            message.values.clear();
            break;
        case DescriptorSyntax::Kind::DeviceId:
            if (!rest.isEmpty() && cleanText(rest, false)) {
                message.kind = Message::Kind::DeviceId;
                message.deviceId = rest;
                return message;
            }
            break;
        }
    }
    if (!line.isEmpty() && parseFireWater(line, message.values)) {
        message.kind = Message::Kind::Frame;
    } else {
        message.kind = Message::Kind::Text;
    }
    return message;
}

Match DescriptorLineParser::probe(QByteArrayView data) const
{
    // 开头对上某个前缀(以字母、数字结尾的前缀还要后面跟空格)才算；数据比前缀短、对得上的部分一样：等下一批
    bool possible = false;
    bool full = false;
    for (const TextLineParser::BytePrefix &prefix : m_text.bytePrefixes()) {
        const QByteArray &bytes = prefix.bytes;
        const bool boundary = prefix.boundary;
        const qsizetype n = qMin(bytes.size(), data.size());
        if (data.first(n) != QByteArrayView(bytes).first(n))
            continue;
        if (data.size() < bytes.size() + (boundary ? 1 : 0)) {
            possible = true;
            continue;
        }
        if (boundary && data[bytes.size()] != ' ' && data[bytes.size()] != '\t')
            continue;
        full = true;
        break;
    }
    if (!full)
        return {possible ? Match::NeedMore : Match::NoMatch, 0};
    const qsizetype limit = qMin<qsizetype>(data.size(), TextLineParser::kMaxChannelLineLength);
    const qsizetype end = data.first(limit).indexOf('\n');
    if (end >= 0)
        return {Match::Strong, end + 1};
    return {limit >= TextLineParser::kMaxChannelLineLength ? Match::NoMatch : Match::NeedMore, 0};
}

Message DescriptorLineParser::take(QByteArrayView data, qsizetype length)
{
    return m_text.take(data, length);
}

QString DescriptorLineParser::displayName() const
{
    QStringList names;
    for (const DescriptorSyntax::Prefix &prefix : m_text.prefixes())
        names << prefix.text;
    return names.join(QStringLiteral(" / "));
}

qsizetype DescriptorLineParser::skippableBytes(QByteArrayView data) const
{
    qsizetype first = data.size();
    for (const TextLineParser::BytePrefix &prefix : m_text.bytePrefixes()) {
        const qsizetype at = data.first(first).indexOf(prefix.bytes.front());
        if (at >= 0)
            first = qMin(first, at);
    }
    return first;
}
