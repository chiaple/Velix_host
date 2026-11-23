#include "comm/textlineparser.h"

#include <QRegularExpression>
#include <QStringList>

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
QList<ChannelMeta> parseChannelInfo(const QString &spec)
{
    QList<ChannelMeta> channels;
    const QStringList items = spec.split(QLatin1Char(','));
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

// #VAL 模式=2,故障码=0x01,目标转速[rpm]=1500：名字(可以带 [单位])= 数(整数、小数、科学计数法、0x 十六进制)。
// 写错的项跳过；一项都没对上返回 false(整行当普通文字显示，看得出写错了)
bool parseStaticValues(const QString &spec, QList<ChannelMeta> *names, QList<float> *values)
{
    for (const QString &raw : spec.split(QLatin1Char(','))) {
        const qsizetype equal = raw.indexOf(QLatin1Char('='));
        if (equal <= 0)
            continue;
        const QList<ChannelMeta> meta = parseChannelInfo(raw.left(equal));
        if (meta.isEmpty() || meta.first().name.isEmpty())
            continue;
        const QString text = raw.mid(equal + 1).trimmed();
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
            continue;
        names->append(meta.first());
        values->append(float(value));
    }
    return !names->isEmpty();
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

} // namespace

Match TextLineParser::probe(QByteArrayView data) const
{
    const qsizetype maxLength = data.startsWith("#CH") ? kMaxChannelLineLength : kMaxLineLength;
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
    if (line.startsWith(QLatin1String("#CH "))) {
        message.kind = Message::Kind::ChannelInfo;
        message.channels = parseChannelInfo(line.mid(4));
    } else if (line.startsWith(QLatin1String("#DT ")) && parseInterval(line.mid(4), &message.intervalUs)) {
        // 写错了(比如 "#DT abc")就不当成间隔，照普通文字显示在命令行里，用户看得到哪里写错了
        message.kind = Message::Kind::FrameInterval;
    } else if (line.startsWith(QLatin1String("#VAL ")) && parseStaticValues(line.mid(5), &message.channels, &message.values)) {
        message.kind = Message::Kind::StaticValues;
    } else if (line.startsWith(QLatin1String("#ID ")) && !line.mid(4).trimmed().isEmpty()) {
        message.kind = Message::Kind::DeviceId;
        message.deviceId = line.mid(4).trimmed();
    } else if (!line.isEmpty() && parseFireWater(line, message.values)) {
        message.kind = Message::Kind::Frame;
    } else {
        message.kind = Message::Kind::Text;
    }
    return message;
}

Match DescriptorLineParser::probe(QByteArrayView data) const
{
    static const QByteArrayView prefixes[] = {QByteArrayView("#CH "), QByteArrayView("#DT "), QByteArrayView("#ID "),
                                              QByteArrayView("#VAL ")};
    bool possible = false;
    for (const QByteArrayView prefix : prefixes) {
        const qsizetype n = qMin(prefix.size(), data.size());
        if (data.first(n) == prefix.first(n)) {
            possible = true;
            break;
        }
    }
    if (!possible)
        return {Match::NoMatch, 0};
    if (data.size() < 5)
        return {Match::NeedMore, 0};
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

qsizetype DescriptorLineParser::skippableBytes(QByteArrayView data) const
{
    const qsizetype hash = data.indexOf('#');
    return hash < 0 ? data.size() : hash;
}
