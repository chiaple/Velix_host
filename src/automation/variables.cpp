#include "automation/variables.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>

namespace Automation {

namespace {

// static：只编译一次正则，之后每次调用都用这一个
const QRegularExpression &variablePattern()
{
    static const QRegularExpression re(QStringLiteral(R"(\$\{([^}]*)\})"));
    return re;
}

} // namespace

bool isValidVariableName(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return re.match(name).hasMatch();
}

bool hasVariable(const QString &text)
{
    return text.contains(variablePattern());
}

QString wholeVariable(const QString &text)
{
    static const QRegularExpression re(QStringLiteral(R"(^\$\{\s*([A-Za-z_][A-Za-z0-9_]*)\s*\}$)"));
    const QRegularExpressionMatch match = re.match(text.trimmed());
    return match.hasMatch() ? match.captured(1) : QString();
}

QString expandVariables(const QString &text, const Variables &variables, QStringList *missing)
{
    if (!text.contains(QLatin1String("${")))
        return text;  // 绝大多数字符串没有变量，不用走正则

    QString result;
    qsizetype last = 0;
    auto it = variablePattern().globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        const QString name = match.captured(1).trimmed();
        result += text.mid(last, match.capturedStart() - last);
        if (variables.contains(name)) {
            result += variables.value(name);
        } else {
            result += match.captured(0);  // 没定义的原样留着，出错信息里看得到写的是什么
            if (missing && !missing->contains(name))
                missing->append(name);
        }
        last = match.capturedEnd();
    }
    result += text.mid(last);
    return result;
}

QJsonValue expandVariables(const QJsonValue &value, const Variables &variables, QStringList *missing)
{
    if (value.isString())
        return expandVariables(value.toString(), variables, missing);
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue &item : value.toArray())
            array.append(expandVariables(item, variables, missing));
        return array;
    }
    if (value.isObject()) {
        QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            it.value() = expandVariables(it.value(), variables, missing);
        return object;
    }
    return value;  // 数字、true / false、null 原样
}

} // namespace Automation
