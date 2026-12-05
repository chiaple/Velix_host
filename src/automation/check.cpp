#include "automation/check.h"

#include <QJsonArray>
#include <QObject>

#include "automation/variables.h"

namespace Automation {

QJsonObject Check::toJson() const
{
    QJsonObject json;
    if (!variable.isEmpty())
        json.insert("variable", variable);
    json.insert("extract", extract.toJson());
    json.insert("condition", condition.toJson());
    return json;
}

// 读一个条件：variable(allowVariable 时可写) + match 简写(allowMatch 时可写，意思是整行包含) 或 extract + condition
bool Check::fromJson(const QJsonObject &json, Check &out, bool allowMatch, bool allowVariable, QString *error)
{
    out = Check();
    QString detail;
    if (allowVariable) {
        out.variable = json.value("variable").toString().trimmed();
        if (!out.variable.isEmpty() && !isValidVariableName(out.variable)) {
            *error = QObject::tr("variable「%1」只能用字母、数字、下划线，不能以数字开头").arg(out.variable);
            return false;
        }
    }
    if (allowMatch && json.contains("match")) {
        out.condition.op = Condition::Op::Contains;
        out.condition.expected = json.value("match").toString();
        if (out.condition.expected.isEmpty()) {
            *error = QObject::tr("match 不能是空的");
            return false;
        }
        return true;
    }
    if (!json.contains("condition")) {
        *error = allowMatch ? QObject::tr("缺少等待条件：match、expr 或 extract + condition")
                            : QObject::tr("缺少判断条件 condition 或 expr");
        return false;
    }
    if (!Extract::fromJson(json.value("extract").toObject(), out.extract, &detail)) {
        *error = QObject::tr("提取方式：%1").arg(detail);
        return false;
    }
    if (!Condition::fromJson(json.value("condition").toObject(), out.condition, &detail)) {
        *error = QObject::tr("条件：%1").arg(detail);
        return false;
    }
    return true;
}

bool readMoreChecks(const QJsonObject &json, std::vector<Check> *more, bool *any, bool allowMatch, bool allowVariable,
                    QString *error)
{
    more->clear();
    *any = false;
    const bool hasAnd = json.contains("and");
    const bool hasOr = json.contains("or");
    if (!hasAnd && !hasOr)
        return true;
    if (hasAnd && hasOr) {
        *error = QObject::tr("and 和 or 只能写一种：同一组条件要么全部满足，要么任一满足");
        return false;
    }
    const QString key = hasOr ? QStringLiteral("or") : QStringLiteral("and");
    const QJsonValue list = json.value(key);
    const QJsonArray items = list.toArray();
    if (!list.isArray() || items.isEmpty()) {
        *error = QObject::tr("%1 须为非空的条件数组").arg(key);
        return false;
    }
    if (items.size() + 1 > kMaxChecks) {
        *error = QObject::tr("一组条件最多 %1 个").arg(kMaxChecks);
        return false;
    }
    for (qsizetype i = 0; i < items.size(); ++i) {
        if (!items.at(i).isObject()) {
            *error = QObject::tr("%1 的第 %2 项须为条件对象").arg(key).arg(i + 1);
            return false;
        }
        Check check;
        QString detail;
        if (!Check::fromJson(items.at(i).toObject(), check, allowMatch, allowVariable, &detail)) {
            *error = QObject::tr("%1 的第 %2 项：%3").arg(key).arg(i + 1).arg(detail);
            return false;
        }
        more->push_back(std::move(check));
    }
    *any = hasOr;
    return true;
}

void writeMoreChecks(QJsonObject &json, const std::vector<Check> &more, bool any)
{
    if (more.empty())
        return;
    QJsonArray items;
    for (const Check &check : more)
        items.append(check.toJson());
    json.insert(any ? "or" : "and", items);
}

} // namespace Automation
