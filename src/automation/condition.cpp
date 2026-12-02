#include "automation/condition.h"

#include <QObject>
#include <QHash>
#include <QRegularExpression>

#include "automation/variables.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Automation {

namespace {

struct OpName
{
    Condition::Op op;
    const char *name;
};

constexpr OpName kOpNames[] = {
    {Condition::Op::Equal, "=="},
    {Condition::Op::NotEqual, "!="},
    {Condition::Op::Contains, "contains"},
    {Condition::Op::NotContains, "not_contains"},
    {Condition::Op::Greater, ">"},
    {Condition::Op::Less, "<"},
    {Condition::Op::GreaterEqual, ">="},
    {Condition::Op::LessEqual, "<="},
    {Condition::Op::Exists, "exists"},
    {Condition::Op::NotExists, "not_exists"},
    {Condition::Op::Regex, "regex"},
};

QString opName(Condition::Op op)
{
    for (const OpName &item : kOpNames) {
        if (item.op == op)
            return QLatin1String(item.name);
    }
    return QString();
}

bool isOrdering(Condition::Op op)
{
    return op == Condition::Op::Greater || op == Condition::Op::Less || op == Condition::Op::GreaterEqual
           || op == Condition::Op::LessEqual;
}

// 这几种运算符才有"文本还是数值"的区别
bool comparesValues(Condition::Op op)
{
    return op == Condition::Op::Equal || op == Condition::Op::NotEqual || isOrdering(op);
}

Evaluation result(bool matched, const QString &reason = QString())
{
    return {matched, reason};
}

} // namespace

std::optional<double> parseNumber(const QString &text)
{
    const QString t = text.trimmed();
    bool ok = false;
    if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        const qulonglong v = t.mid(2).toULongLong(&ok, 16);
        return ok ? std::optional<double>(double(v)) : std::nullopt;
    }
    if (t.startsWith(QLatin1String("0b"), Qt::CaseInsensitive)) {
        const qulonglong v = t.mid(2).toULongLong(&ok, 2);
        return ok ? std::optional<double>(double(v)) : std::nullopt;
    }
    const double v = t.toDouble(&ok);  // 十进制，可以是 1.5、-3、1e3
    return (ok && std::isfinite(v)) ? std::optional<double>(v) : std::nullopt;
}

Condition::Compare Condition::effectiveCompare() const
{
    if (compare != Compare::Auto)
        return compare;
    return isOrdering(op) ? Compare::Number : Compare::Text;
}

bool Condition::isNumericComparison() const
{
    return comparesValues(op) && effectiveCompare() == Compare::Number;
}

namespace {

Evaluation compareNumbers(Condition::Op op, double actual, double expected)
{
    switch (op) {
    case Condition::Op::Equal: return result(actual == expected);
    case Condition::Op::NotEqual: return result(actual != expected);
    case Condition::Op::Greater: return result(actual > expected);
    case Condition::Op::Less: return result(actual < expected);
    case Condition::Op::GreaterEqual: return result(actual >= expected);
    case Condition::Op::LessEqual: return result(actual <= expected);
    default: break;
    }
    return result(false);
}

} // namespace

Evaluation evaluateNumber(const Condition &condition, double actual, const std::optional<double> &preparsedExpected)
{
    const std::optional<double> expected = preparsedExpected ? preparsedExpected : parseNumber(condition.expected);
    if (!expected)
        return {false, QObject::tr("目标值 \"%1\" 不是数字").arg(condition.expected), true};
    return compareNumbers(condition.op, actual, *expected);
}

Evaluation evaluate(const Condition &condition, const std::optional<QString> &value)
{
    using Op = Condition::Op;

    // 先处理"有没有提取到"
    if (condition.op == Op::Exists)
        return value ? result(true) : result(false, QObject::tr("没有提取到字段"));
    if (condition.op == Op::NotExists)
        return value ? result(false, QObject::tr("提取到了 \"%1\"").arg(*value)) : result(true);
    if (!value)
        return result(false, QObject::tr("没有提取到字段"));

    const QString &text = *value;
    const Qt::CaseSensitivity cs = condition.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    switch (condition.op) {
    case Op::Contains:
        return result(text.contains(condition.expected, cs));
    case Op::NotContains:
        return result(!text.contains(condition.expected, cs));
    case Op::Regex: {
        return result(cachedRegex(condition.expected, !condition.caseSensitive).match(text).hasMatch());
    }
    default:
        break;
    }

    // 剩下 == != > < >= <=
    if (condition.effectiveCompare() == Condition::Compare::Text) {
        const int order = QString::compare(text, condition.expected, cs);
        switch (condition.op) {
        case Op::Equal: return result(order == 0);
        case Op::NotEqual: return result(order != 0);
        case Op::Greater: return result(order > 0);
        case Op::Less: return result(order < 0);
        case Op::GreaterEqual: return result(order >= 0);
        case Op::LessEqual: return result(order <= 0);
        default: break;
        }
        return result(false);
    }

    const std::optional<double> actual = parseNumber(text);
    const std::optional<double> expected = parseNumber(condition.expected);
    if (!actual)
        return {false, QObject::tr("提取到的 \"%1\" 不是数字").arg(text), true};
    if (!expected)
        return {false, QObject::tr("目标值 \"%1\" 不是数字").arg(condition.expected), true};
    return compareNumbers(condition.op, *actual, *expected);
}

bool Condition::fromJson(const QJsonObject &json, Condition &out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    Condition condition;
    const QString op = json.value("op").toString();
    const auto found = std::find_if(std::begin(kOpNames), std::end(kOpNames),
                                    [&](const OpName &item) { return op == QLatin1String(item.name); });
    if (found == std::end(kOpNames))
        return fail(QObject::tr("运算符 \"%1\" 不认识，可以用 == != contains not_contains > < >= <= exists not_exists regex").arg(op));
    condition.op = found->op;

    // 目标值可以写成字符串，也可以直接写数字
    const QJsonValue expected = json.value("expected");
    condition.expected = expected.isDouble() ? QString::number(expected.toDouble(), 'g', 15) : expected.toString();

    const QString compare = json.value("compare").toString();
    if (compare == QLatin1String("text"))
        condition.compare = Compare::Text;
    else if (compare == QLatin1String("number"))
        condition.compare = Compare::Number;
    else if (!compare.isEmpty())
        return fail(QObject::tr("比较方式 \"%1\" 不认识，可以用 text 或 number").arg(compare));
    condition.caseSensitive = json.value("caseSensitive").toBool(true);

    // 用到目标值的运算符，目标值要能用。
    // 目标值里有 ${变量} 时先不查是不是数字、正则对不对：换成变量的值以后再查(AutomationStore 读配置时)
    const bool deferred = hasVariable(condition.expected);
    const bool needsExpected = condition.op != Op::Exists && condition.op != Op::NotExists;
    if (needsExpected && condition.expected.isEmpty() && condition.op != Op::Equal && condition.op != Op::NotEqual)
        return fail(QObject::tr("运算符 %1 要填目标值 expected").arg(op));
    if (!deferred && comparesValues(condition.op) && condition.effectiveCompare() == Compare::Number
        && !parseNumber(condition.expected)) {
        // 像 b76a 这种：是十六进制但没写 0x(不带 0x 的话分不清 1234 是十进制还是十六进制)。
        // 两种改法都说：写成 0x…，或者取值时跳过 0x、改成按文字比
        static const QRegularExpression hexDigits(QStringLiteral("^[0-9A-Fa-f]+$"));
        const QString hint = hexDigits.match(condition.expected.trimmed()).hasMatch()
                                 ? QObject::tr("。按数值比较时十六进制须以 0x 开头(0x%1)；"
                                               "如需比较 %1 这类文本，请将比较方式改为「按文字」")
                                       .arg(condition.expected.trimmed())
                                 : QString();
        return fail(QObject::tr("按数值比较，但目标值 \"%1\" 不是数字%2").arg(condition.expected, hint));
    }
    if (!deferred && condition.op == Op::Regex) {
        const QRegularExpression re(condition.expected);
        if (!re.isValid())
            return fail(QObject::tr("正则表达式写错了：%1").arg(re.errorString()));
    }

    out = condition;
    return true;
}

QJsonObject Condition::toJson() const
{
    QJsonObject json{{"op", opName(op)}};
    if (op != Op::Exists && op != Op::NotExists)
        json.insert("expected", expected);
    if (compare == Compare::Text)
        json.insert("compare", "text");
    else if (compare == Compare::Number)
        json.insert("compare", "number");
    if (!caseSensitive)
        json.insert("caseSensitive", false);
    return json;
}

const QRegularExpression &cachedRegex(const QString &pattern, bool caseInsensitive)
{
    static QHash<QString, QRegularExpression> cache[2];
    QHash<QString, QRegularExpression> &table = cache[caseInsensitive ? 1 : 0];
    auto it = table.find(pattern);
    if (it == table.end()) {
        if (table.size() >= 64)
            table.clear();
        QRegularExpression re(pattern, caseInsensitive ? QRegularExpression::CaseInsensitiveOption
                                                       : QRegularExpression::NoPatternOption);
        re.optimize();
        it = table.insert(pattern, re);
    }
    return it.value();
}

} // namespace Automation
