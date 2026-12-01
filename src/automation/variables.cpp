#include "automation/variables.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>

#include <limits>

#include "data/hexvalue.h"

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
        QString name = match.captured(1).trimmed();
        result += text.mid(last, match.capturedStart() - last);
        const qsizetype colon = name.indexOf(QLatin1Char(':'));
        if (colon >= 0) {
            // ${名字:类型}：十六进制指令里按类型编成字节，发送时才换(见 HexValue)。这里原样留着，只记下用到了这个变量
            name = name.left(colon).trimmed();
            result += match.captured(0);
            if (!variables.contains(name) && missing && !missing->contains(name))
                missing->append(name);
            last = match.capturedEnd();
            continue;
        }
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

bool fillHexVariables(QString *content, const Variables &variables, QString *error)
{
    return HexValue::fill(content, [&variables](const QString &name, double *value) {
        if (!variables.contains(name)) return false;
        const QString text = variables.value(name).trimmed();
        bool ok = false;
        *value = text.toDouble(&ok);
        if (!ok) *value = double(text.toLongLong(&ok, 0));
        if (!ok) *value = std::numeric_limits<double>::quiet_NaN();
        return true;
    }, error);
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
        for (auto it = object.begin(); it != object.end(); ++it) {
            // 脚本步骤的代码不换：里面的 ${…} 是 JavaScript 自己的模板字符串，变量用 vars.名字 取
            if (it.key() == QLatin1String("code"))
                continue;
            it.value() = expandVariables(it.value(), variables, missing);
        }
        return object;
    }
    return value;  // 数字、true / false、null 原样
}

} // namespace Automation
