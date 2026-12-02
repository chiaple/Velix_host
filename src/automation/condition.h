#pragma once

#include <QJsonObject>
#include <QRegularExpression>
#include <QString>

#include <optional>

namespace Automation {

// 条件判断：拿提取出来的值跟目标值比。比如"Flash CRC 不等于 0x1234"。
//
// 文本比较和数值比较是两回事：
//   文本："0xB76A" 和 "0xb76a" 不相等(可以设成不分大小写)
//   数值：两边都换成数再比，"0xB76A"、"0xb76a"、"46954" 都相等
struct Condition
{
    enum class Op {
        Equal,         // ==
        NotEqual,      // !=
        Contains,      // contains
        NotContains,   // not_contains
        Greater,       // >
        Less,          // <
        GreaterEqual,  // >=
        LessEqual,     // <=
        Exists,        // exists：提取到了(值是什么不管)
        NotExists,     // not_exists：没提取到
        Regex,         // regex：值匹配目标值这个正则
    };
    enum class Compare {
        Auto,    // 不写时：大于小于这类按数值，其余按文本
        Text,
        Number,
    };

    Op op = Op::Exists;
    QString expected;  // 目标值；Regex 时是正则表达式
    Compare compare = Compare::Auto;
    bool caseSensitive = true;  // 文本比较、包含、正则分不分大小写

    // 实际用哪种比较：Auto 按运算符定
    Compare effectiveCompare() const;
    // 是否属于按数值比较的运算符(== != > < >= <= 且 compare 实际为 Number)
    bool isNumericComparison() const;

    // 从配置读。写错了(运算符不认识、数值比较但目标值不是数、正则写错)返回 false，error 里写原因
    static bool fromJson(const QJsonObject &json, Condition &out, QString *error);
    QJsonObject toJson() const;
};

// 判断结果。不满足时 reason 写为什么，比如"提取到的 abc 不是数字"，运行日志里用得上
struct Evaluation
{
    bool matched = false;
    QString reason;
    // 根本比较不了(比如按数值比，提取到的却不是数字)。跟"比了、不满足"分开，
    // 规则引擎靠它在命令行提示，不然配置写错了只会默默地不触发
    bool invalid = false;
};

// value 是 extract() 的结果，没提取到就是空的 optional
Evaluation evaluate(const Condition &condition, const std::optional<QString> &value);
// 直接用数值比较(通道数值规则热路径：免去 double -> QString -> double 往返和重复解析目标值)
Evaluation evaluateNumber(const Condition &condition, double actual,
                          const std::optional<double> &preparsedExpected = std::nullopt);

// 文字 -> 数：0x 开头十六进制，0b 开头二进制，其余按十进制(可以带小数、负号)。不是数返回空。
// 十六进制和二进制按无符号整数解析，最多 64 位
std::optional<double> parseNumber(const QString &text);

// 编译好的正则：同一个表达式只编译一次(规则、流程的等待每来一行都要匹配，以前每行重新编译)。
// 只在主线程用；不同的表达式超过 64 个就清空重来(配置里的正则就那么几个)
const QRegularExpression &cachedRegex(const QString &pattern, bool caseInsensitive = false);

} // namespace Automation
