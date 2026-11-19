#include "automation/extractor.h"
#include "automation/condition.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QObject>
#include <QRegularExpression>

#include <algorithm>
#include <iterator>

namespace Automation {

namespace {

// 配置文件里模式的写法和枚举一一对应
struct ModeName
{
    Extract::Mode mode;
    const char *name;
};

constexpr ModeName kModeNames[] = {
    {Extract::Mode::WholeLine, "whole_line"},
    {Extract::Mode::AfterKeyword, "after_keyword"},
    {Extract::Mode::Split, "split"},
    {Extract::Mode::Fixed, "fixed"},
    {Extract::Mode::Regex, "regex"},
    {Extract::Mode::Json, "json"},
    {Extract::Mode::Channel, "channel"},
};

// JSON 里的值转成文字，跟设备发来的文字一样交给条件判断
QString jsonValueText(const QJsonValue &value)
{
    switch (value.type()) {
    case QJsonValue::String:
        return value.toString();
    case QJsonValue::Double:
        return QString::number(value.toDouble(), 'g', 15);
    case QJsonValue::Bool:
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    case QJsonValue::Null:
        return QStringLiteral("null");
    case QJsonValue::Object:
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    case QJsonValue::Array:
        return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    case QJsonValue::Undefined:
        break;
    }
    return QString();
}

std::optional<QString> extractJson(const QString &path, const QString &line)
{
    const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8());
    if (document.isNull())
        return std::nullopt;  // 这一行不是 JSON

    QJsonValue value = document.isObject() ? QJsonValue(document.object()) : QJsonValue(document.array());
    // "inv.crc" 一层层往下找；遇到数组，这一段当下标("list.0")
    for (const QString &part : path.split(QLatin1Char('.'), Qt::SkipEmptyParts)) {
        if (value.isObject()) {
            value = value.toObject().value(part);
        } else if (value.isArray()) {
            bool ok = false;
            const int index = part.toInt(&ok);
            const QJsonArray array = value.toArray();
            if (!ok || index < 0 || index >= array.size())
                return std::nullopt;
            value = array.at(index);
        } else {
            return std::nullopt;
        }
        if (value.isUndefined())
            return std::nullopt;
    }
    return jsonValueText(value);
}

} // namespace

std::optional<QString> extract(const Extract &rule, const QString &line)
{
    switch (rule.mode) {
    case Extract::Mode::WholeLine:
        return line;

    case Extract::Mode::AfterKeyword: {
        const Qt::CaseSensitivity cs = rule.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
        const qsizetype at = rule.keyword.isEmpty() ? -1 : line.indexOf(rule.keyword, 0, cs);
        if (at < 0)
            return std::nullopt;
        if (rule.position >= 1) {
            // 按位置原样取：关键字后面第 1 个字符就是第 1 位，空格、冒号都算
            const QString after = line.mid(at + rule.keyword.size());
            if (rule.position > after.size())
                return std::nullopt;  // 关键字后面没这么多字符
            return after.mid(rule.position - 1, rule.length);  // length 为 -1 时 mid 取到末尾
        }
        QString rest = line.mid(at + rule.keyword.size()).trimmed();
        // 跳过分隔符：配置了就跳过配置的；没配置就跳过一个 : 或 =(中文冒号也算)
        if (!rule.delimiter.isEmpty()) {
            if (rest.startsWith(rule.delimiter))
                rest = rest.mid(rule.delimiter.size()).trimmed();
        } else if (!rest.isEmpty()
                   && (rest.front() == QLatin1Char(':') || rest.front() == QLatin1Char('=') || rest.front() == QChar(0xFF1A))) {
            rest = rest.mid(1).trimmed();
        }
        return rest;
    }

    case Extract::Mode::Split: {
        const QStringList parts = line.split(rule.delimiter);
        const qsizetype index = rule.index < 0 ? parts.size() + rule.index : rule.index;
        if (rule.delimiter.isEmpty() || index < 0 || index >= parts.size())
            return std::nullopt;
        return parts.at(index).trimmed();
    }

    case Extract::Mode::Fixed:
        if (rule.offset < 0 || rule.offset >= line.size())
            return std::nullopt;
        return line.mid(rule.offset, rule.length);

    case Extract::Mode::Regex: {
        const QRegularExpression &re = cachedRegex(rule.pattern);
        const QRegularExpressionMatch match = re.match(line);
        if (!re.isValid() || !match.hasMatch())
            return std::nullopt;
        return re.captureCount() > 0 ? match.captured(1) : match.captured(0);
    }

    case Extract::Mode::Json:
        return extractJson(rule.path, line);

    case Extract::Mode::Channel:
        return std::nullopt;  // 通道值不在文字行里
    }
    return std::nullopt;
}

QString channelValueText(double value)
{
    return QString::number(value, 'g', 10);
}

bool Extract::fromJson(const QJsonObject &json, Extract &out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    Extract rule;
    const QString mode = json.value("mode").toString(QStringLiteral("whole_line"));
    const auto found = std::find_if(std::begin(kModeNames), std::end(kModeNames),
                                    [&](const ModeName &item) { return mode == QLatin1String(item.name); });
    if (found == std::end(kModeNames))
        return fail(QObject::tr("提取方式 \"%1\" 不认识").arg(mode));
    rule.mode = found->mode;

    rule.keyword = json.value("keyword").toString();
    rule.delimiter = json.value("delimiter").toString();
    rule.index = json.value("index").toInt(0);
    rule.offset = json.value("offset").toInt(0);
    rule.length = json.value("length").toInt(-1);
    rule.pattern = json.value("pattern").toString();
    rule.path = json.value("path").toString();
    rule.channel = json.value("channel").toString().trimmed();
    rule.caseSensitive = json.value("caseSensitive").toBool(true);
    rule.position = json.value("position").toInt(0);  // 没写的是老配置：自动跳过空格和冒号

    switch (rule.mode) {
    case Mode::AfterKeyword:
        if (rule.keyword.isEmpty())
            return fail(QObject::tr("\"关键字之后\"要填关键字 keyword"));
        if (rule.position < 0)
            return fail(QObject::tr("从第几位 position 不能是负数(从 1 数；0 表示自动跳过空格和冒号)"));
        if (rule.position > 0 && (rule.length == 0 || rule.length < -1))
            return fail(QObject::tr("取几位 length 要大于 0(取到行尾写 -1)"));
        break;
    case Mode::Split:
        if (rule.delimiter.isEmpty())
            return fail(QObject::tr("\"按分隔符\"要填分隔符 delimiter"));
        break;
    case Mode::Fixed:
        if (rule.offset < 0)
            return fail(QObject::tr("起始位置 offset 不能是负数"));
        if (rule.length == 0 || rule.length < -1)
            return fail(QObject::tr("长度 length 要大于 0(取到行尾写 -1)"));
        break;
    case Mode::Regex: {
        const QRegularExpression re(rule.pattern);
        if (rule.pattern.isEmpty())
            return fail(QObject::tr("\"正则\"要填表达式 pattern"));
        if (!re.isValid())
            return fail(QObject::tr("正则表达式写错了：%1").arg(re.errorString()));
        break;
    }
    case Mode::Channel:
        if (rule.channel.isEmpty())
            return fail(QObject::tr("\"通道数值\"要填通道名 channel"));
        break;
    case Mode::WholeLine:
    case Mode::Json:
        break;
    }

    out = rule;
    return true;
}

QJsonObject Extract::toJson() const
{
    QJsonObject json;
    for (const ModeName &item : kModeNames) {
        if (item.mode == mode)
            json.insert("mode", QLatin1String(item.name));
    }
    // 只写这种模式用得到的字段，文件里干净一些
    switch (mode) {
    case Mode::AfterKeyword:
        json.insert("keyword", keyword);
        json.insert("position", position);
        if (position > 0)
            json.insert("length", length);
        else if (!delimiter.isEmpty())
            json.insert("delimiter", delimiter);
        if (!caseSensitive)
            json.insert("caseSensitive", false);
        break;
    case Mode::Split:
        json.insert("delimiter", delimiter);
        json.insert("index", index);
        break;
    case Mode::Fixed:
        json.insert("offset", offset);
        json.insert("length", length);
        break;
    case Mode::Regex:
        json.insert("pattern", pattern);
        break;
    case Mode::Json:
        json.insert("path", path);
        break;
    case Mode::Channel:
        json.insert("channel", channel);
        break;
    case Mode::WholeLine:
        break;
    }
    return json;
}

} // namespace Automation
