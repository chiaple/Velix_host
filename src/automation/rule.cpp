#include "automation/rule.h"
#include "data/perfmonitor.h"

#include <QElapsedTimer>
#include <QScopeGuard>

#include <algorithm>
#include <QSet>

namespace Automation {

bool Rule::fromJson(const QJsonObject &json, Rule &out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    Rule rule;
    rule.id = json.value("id").toString().trimmed();
    if (rule.id.isEmpty())
        return fail(QObject::tr("规则要有编号 id"));
    rule.name = json.value("name").toString(rule.id);
    rule.enabled = json.value("enabled").toBool(true);
    rule.startFlow = json.value("startFlow").toString().trimmed();
    if (rule.startFlow.isEmpty())
        return fail(QObject::tr("规则「%1」没写触发后启动哪个流程 startFlow").arg(rule.name));

    QString detail;
    if (!Extract::fromJson(json.value("extract").toObject(), rule.extract, &detail))
        return fail(QObject::tr("规则「%1」的提取方式：%2").arg(rule.name, detail));
    if (!Condition::fromJson(json.value("condition").toObject(), rule.condition, &detail))
        return fail(QObject::tr("规则「%1」的条件：%2").arg(rule.name, detail));

    const QJsonObject trigger = json.value("trigger").toObject();
    const QString mode = trigger.value("mode").toString(QStringLiteral("every"));
    rule.once = trigger.value("once").toBool(false);
    rule.n = trigger.value("n").toInt(1);
    rule.delayMs = trigger.value("delayMs").toInt(0);
    if (rule.delayMs < 0)
        return fail(QObject::tr("规则「%1」的触发后延时 delayMs 不能是负数").arg(rule.name));
    if (mode == QLatin1String("every")) {
        rule.trigger = Trigger::Every;
    } else if (mode == QLatin1String("once")) {
        rule.trigger = Trigger::Every;
        rule.once = true;
    } else if (mode == QLatin1String("count")) {
        rule.trigger = Trigger::Count;
    } else if (mode == QLatin1String("consecutive")) {
        rule.trigger = Trigger::Consecutive;
    } else if (mode == QLatin1String("rising")) {
        rule.trigger = Trigger::Rising;
    } else {
        return fail(QObject::tr("规则「%1」的触发方式 \"%2\" 不认识，可以用 every、once、count、consecutive、rising")
                        .arg(rule.name, mode));
    }
    if (rule.trigger != Trigger::Every && rule.n < 1)
        return fail(QObject::tr("规则「%1」的次数 n 要大于 0").arg(rule.name));

    out = rule;
    return true;
}

QJsonObject Rule::toJson() const
{
    QJsonObject trigger;
    switch (this->trigger) {
    case Trigger::Every:
        trigger.insert("mode", "every");
        break;
    case Trigger::Count:
        trigger.insert("mode", "count");
        trigger.insert("n", n);
        break;
    case Trigger::Consecutive:
        trigger.insert("mode", "consecutive");
        trigger.insert("n", n);
        break;
    case Trigger::Rising:
        trigger.insert("mode", "rising");
        if (n > 1)
            trigger.insert("n", n);
        break;
    }
    if (once)
        trigger.insert("once", true);
    if (delayMs > 0)
        trigger.insert("delayMs", delayMs);

    return {
        {"id", id},
        {"name", name},
        {"enabled", enabled},
        {"extract", extract.toJson()},
        {"condition", condition.toJson()},
        {"trigger", trigger},
        {"startFlow", startFlow},
    };
}

RuleEngine::RuleEngine(QObject *parent)
    : QObject(parent)
{
}

void RuleEngine::setRules(const QList<Rule> &rules)
{
    m_rules = rules;
    m_states.clear();
}

void RuleEngine::updateRules(const QList<Rule> &rules)
{
    QSet<QString> ids;
    for (const Rule &rule : rules) ids.insert(rule.id);
    for (auto it = m_states.begin(); it != m_states.end();) {
        if (!ids.contains(it.key())) it = m_states.erase(it);
        else ++it;
    }
    m_rules = rules;
}

void RuleEngine::reset()
{
    m_states.clear();
}

void RuleEngine::feedLine(const QString &line)
{
    QElapsedTimer clock;
    clock.start();
    const auto report = qScopeGuard([&clock] { PerfMonitor::add(PerfMonitor::Kind::Rules, {}, clock.nsecsElapsed()); });
    // 先复制一份再遍历：triggered 发出去以后，接收方可能马上换规则(setRules)，
    // 直接遍历 m_rules 的话正在遍历的表就被换掉了。
    // Qt 的容器是"隐式共享"的：复制时只是多一个引用，没人改就不会真的拷贝，几乎不花时间
    const QList<Rule> rules = m_rules;
    for (const Rule &rule : rules) {
        if (!rule.enabled || rule.extract.isChannel())  // 通道数值规则按帧检查，见 feedFrames
            continue;
        const std::optional<QString> value = extract(rule.extract, line);
        // 提取不到这个字段的行跟这条规则无关：不算满足，也不打断"连续"
        // (只有"字段不存在"这种条件本来就是要看提取不到的行)
        if (!value && rule.condition.op != Condition::Op::NotExists)
            continue;
        apply(rule, value, [&line] { return line; });
    }
}

bool RuleEngine::hasChannelRules() const
{
    return std::any_of(m_rules.cbegin(), m_rules.cend(),
                       [](const Rule &rule) { return rule.enabled && rule.extract.isChannel(); });
}

void RuleEngine::feedFrames(qint64 firstFrame, int count)
{
    if (!m_channelReader || count <= 0 || !hasChannelRules())
        return;
    QElapsedTimer clock;
    clock.start();
    const auto report = qScopeGuard([&clock] { PerfMonitor::add(PerfMonitor::Kind::Rules, {}, clock.nsecsElapsed()); });
    const QList<Rule> rules = m_rules;
    for (qint64 frame = firstFrame; frame < firstFrame + count; ++frame) {
        for (const Rule &rule : rules) {
            if (!rule.enabled || !rule.extract.isChannel())
                continue;
            const std::optional<double> number = m_channelReader(rule.extract.channel, frame);
            if (!number)  // 这一帧这个通道没有有效值：跟这条规则无关
                continue;
            const QString value = channelValueText(*number);
            apply(rule, value, [&rule, &value] { return tr("%1 = %2").arg(rule.extract.channel, value); });
        }
    }
}

void RuleEngine::apply(const Rule &rule, const std::optional<QString> &value, const ContextText &context)
{
    // m_states[id]：表里没有这一项时会自动建一个默认值(计数 0、没触发过)
    State &state = m_states[rule.id];
    if (rule.once && state.fired)
        return;

    const Evaluation evaluation = evaluate(rule.condition, value);
    if (evaluation.invalid)
        emit cannotEvaluate(rule.id, tr("规则「%1」从「%2」%3，没法比较").arg(rule.name, context(), evaluation.reason));
    if (rule.trigger == Rule::Trigger::Rising) {
        applyRising(rule, state, evaluation.matched, value.value_or(QString()), context);
        return;
    }
    if (!evaluation.matched) {
        if (rule.trigger == Rule::Trigger::Consecutive)
            state.matches = 0;  // 断了，从头数
        return;
    }

    if (m_busy) {
        emit suppressed(rule.id, tr("有流程正在运行，规则「%1」没有启动「%2」").arg(rule.name, rule.startFlow));
        return;
    }

    ++state.matches;
    if (rule.trigger != Rule::Trigger::Every && state.matches < rule.n)
        return;

    state.matches = 0;
    if (rule.once)
        state.fired = true;
    emit triggered(rule.id, rule.startFlow, context(), value.value_or(QString()));
}

void RuleEngine::applyRising(const Rule &rule, State &state, bool matched, const QString &value,
                             const ContextText &context)
{
    if (!matched) {  // 不满足了：下次再满足又可以触发
        state.matches = 0;
        state.active = false;
        return;
    }
    if (state.active)
        return;  // 一直满足着：已经触发过了，不再触发
    if (++state.matches < qMax(1, rule.n))
        return;  // 还没连续满足够 n 次(防毛刺)
    if (m_busy) {
        // 有流程在跑：先不算触发过(active 不变)，等流程结束、下一次还满足时再触发，这次超限不会丢
        emit suppressed(rule.id, tr("有流程正在运行，规则「%1」没有启动「%2」").arg(rule.name, rule.startFlow));
        return;
    }
    state.active = true;
    if (rule.once)
        state.fired = true;
    emit triggered(rule.id, rule.startFlow, context(), value);
}

} // namespace Automation
