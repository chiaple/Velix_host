#include "automation/automationstore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

#include "automation/flowvalidator.h"

namespace Automation {

AutomationStore::AutomationStore(QObject *parent)
    : QObject(parent)
{
}

const Flow *AutomationStore::findFlow(const QString &id) const
{
    for (const Flow &flow : m_flows) {
        if (flow.id == id)
            return &flow;
    }
    return nullptr;
}

void AutomationStore::setManualSend(ManualSend mode)
{
    if (mode == m_manualSend)
        return;
    m_manualSend = mode;
    emit changed();
}

void AutomationStore::setRuleEnabled(const QString &ruleId, bool enabled)
{
    for (Rule &rule : m_rules) {
        if (rule.id == ruleId && rule.enabled != enabled) {
            rule.enabled = enabled;
            emit rulesChanged();
            emit changed();
            return;
        }
    }
}

bool AutomationStore::load(const QJsonObject &json, const CommandStore *commands, QStringList *errors,
                           QStringList *warnings)
{
    QStringList problems;
    QString error;

    ManualSend manualSend = ManualSend::Ask;
    const QString mode = json.value("manualSend").toString(QStringLiteral("ask"));
    if (mode == QLatin1String("allow"))
        manualSend = ManualSend::Allow;
    else if (mode != QLatin1String("ask"))
        problems.append(tr("manualSend 只能是 ask(先提示)或 allow(直接发送)"));

    QList<Flow> flows;
    for (const QJsonValue &value : json.value("flows").toArray()) {
        Flow flow;
        if (Flow::fromJson(value.toObject(), flow, &error))
            flows.append(flow);
        else
            problems.append(error);
    }

    QList<Rule> rules;
    QSet<QString> ruleIds;
    for (const QJsonValue &value : json.value("rules").toArray()) {
        Rule rule;
        if (!Rule::fromJson(value.toObject(), rule, &error)) {
            problems.append(error);
            continue;
        }
        if (ruleIds.contains(rule.id))
            problems.append(tr("有两条规则的编号都是「%1」").arg(rule.id));
        ruleIds.insert(rule.id);
        rules.append(rule);
    }

    // 结构上的问题(编号重复、调用不存在的流程、循环调用)挡着不让用；
    // 指令台里找不到的指令只提醒：指令可能待会儿才加
    const QStringList structural = validateFlows(flows, nullptr);
    problems += structural;
    if (warnings) {
        warnings->clear();
        for (const QString &item : validateFlows(flows, commands)) {
            if (!structural.contains(item))
                warnings->append(item);
        }
    }
    for (const Rule &rule : std::as_const(rules)) {
        const bool exists = std::any_of(flows.cbegin(), flows.cend(), [&](const Flow &f) { return f.id == rule.startFlow; });
        if (!exists)
            problems.append(tr("规则「%1」要启动的流程「%2」不存在").arg(rule.name, rule.startFlow));
    }

    if (!problems.isEmpty()) {
        if (errors)
            *errors = problems;
        return false;
    }

    m_rules = rules;
    m_flows = flows;
    m_manualSend = manualSend;
    m_unparsed = QJsonObject();
    emit rulesChanged();
    emit flowsChanged();
    emit changed();
    return true;
}

QJsonObject AutomationStore::toJson() const
{
    const QString mode = m_manualSend == ManualSend::Allow ? QStringLiteral("allow") : QStringLiteral("ask");
    if (!m_unparsed.isEmpty()) {
        QJsonObject json = m_unparsed;  // 读不进来的那份原样写回去，只更新手动发送的设置
        json.insert("manualSend", mode);
        return json;
    }

    QJsonArray rules;
    for (const Rule &rule : m_rules)
        rules.append(rule.toJson());
    QJsonArray flows;
    for (const Flow &flow : m_flows)
        flows.append(flow.toJson());
    return {{"manualSend", mode}, {"rules", rules}, {"flows", flows}};
}

QStringList AutomationStore::restore(const QJsonObject &json, const CommandStore *commands)
{
    QStringList errors;
    if (load(json, commands, &errors))
        return {};

    // 读不进来：现在什么规则、流程都不用，但那份配置留着，保存时原样写回去
    m_rules.clear();
    m_flows.clear();
    m_manualSend = json.value("manualSend").toString() == QLatin1String("allow") ? ManualSend::Allow : ManualSend::Ask;
    m_unparsed = json;
    emit rulesChanged();
    emit flowsChanged();
    emit changed();
    return errors;
}

QJsonObject AutomationStore::example()
{
    // 测试数据收到命令会回「收到命令：xxx」，所以这份示例不接板子也能跑通
    static const char kExample[] = R"json({
  "manualSend": "ask",
  "flows": [
    {
      "id": "PingTest",
      "name": "握手测试",
      "steps": [
        {"type": "send", "data": "PING"},
        {"type": "wait", "id": "等待回复", "match": "收到命令：PING", "timeoutMs": 1000, "retries": 2, "resend": true},
        {"type": "log", "message": "设备有回应"}
      ]
    },
    {
      "id": "Main",
      "name": "示例主流程",
      "steps": [
        {"type": "log", "message": "先做握手测试"},
        {"type": "call", "flow": "PingTest"},
        {"type": "send", "data": "VERSION"},
        {"type": "wait", "id": "等版本号", "extract": {"mode": "after_keyword", "keyword": "收到命令"},
         "condition": {"op": "exists"}, "timeoutMs": 1000},
        {"type": "if", "extract": {"mode": "after_keyword", "keyword": "收到命令"},
         "condition": {"op": "==", "expected": "VERSION"},
         "then": [{"type": "log", "message": "版本号对得上"}],
         "else": [{"type": "return", "result": "fail", "message": "版本号不对"}]},
        {"type": "log", "message": "全部完成"}
      ]
    }
  ],
  "rules": [
    {
      "id": "AfterFiveSeconds",
      "name": "测试数据运行到第 5 秒时跑一次握手测试",
      "enabled": false,
      "extract": {"mode": "regex", "pattern": "已运行 (\\d+) 秒"},
      "condition": {"op": ">=", "expected": 5},
      "trigger": {"mode": "once"},
      "startFlow": "PingTest"
    }
  ]
})json";
    return QJsonDocument::fromJson(kExample).object();
}

} // namespace Automation
