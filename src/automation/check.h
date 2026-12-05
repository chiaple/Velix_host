#pragma once

#include <QJsonObject>
#include <QString>

#include <vector>

#include "automation/condition.h"
#include "automation/extractor.h"

namespace Automation {

// 组合条件里的一个条件：取值(最近一行 / 通道 / 变量) + 判断。
// 流程的等待、判断、循环条件和触发规则都用：第一个条件写在原来的位置，其余写在 "and" / "or" 里
struct Check
{
    QString variable;  // 非空：判断这个变量的值(流程的判断、循环才能用)
    Extract extract;
    Condition condition;

    bool isChannel() const { return variable.isEmpty() && extract.isChannel(); }
    bool isLine() const { return variable.isEmpty() && !extract.isChannel(); }  // 看设备发来的一行
    QJsonObject toJson() const;

    // 读一个条件：variable(allowVariable 时可写) + match 简写(allowMatch 时可写，意思是整行包含) 或 extract + condition。
    // 出错返回 false，error 里写原因
    static bool fromJson(const QJsonObject &json, Check &out, bool allowMatch, bool allowVariable, QString *error);
};

// 一个条件对象里的组合条件："and": [...](全部满足) 或 "or": [...](任一满足)，每项写法同 Check::fromJson。
// 都没写返回 true、more 为空。一组最多 kMaxChecks 个(含第一个)
constexpr int kMaxChecks = 16;
bool readMoreChecks(const QJsonObject &json, std::vector<Check> *more, bool *any, bool allowMatch, bool allowVariable,
                    QString *error);
// 有组合条件时写进 json("and" / "or")
void writeMoreChecks(QJsonObject &json, const std::vector<Check> &more, bool any);

} // namespace Automation
