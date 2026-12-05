#include "automation/rule.h"

#include <QTimer>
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
    const QString source = json.value("source").toString(QStringLiteral("line"));
    if (source == QLatin1String("line")) {
        rule.source = Source::Line;
        if (!Extract::fromJson(json.value("extract").toObject(), rule.extract, &detail))
            return fail(QObject::tr("规则「%1」的提取方式：%2").arg(rule.name, detail));
        if (!Condition::fromJson(json.value("condition").toObject(), rule.condition, &detail))
            return fail(QObject::tr("规则「%1」的条件：%2").arg(rule.name, detail));
        if (!readMoreChecks(json, &rule.moreChecks, &rule.anyCheck, false, false, &detail))
            return fail(QObject::tr("规则「%1」的组合条件：%2").arg(rule.name, detail));
        for (const Check &check : rule.moreChecks) {
            if (check.extract.isChannel() != rule.extract.isChannel())
                return fail(QObject::tr("规则「%1」的组合条件须全部判断文字行，或全部判断通道数值").arg(rule.name));
        }
    } else if (source == QLatin1String("bytes")) {
        rule.source = Source::Bytes;
        rule.bytes = json.value("bytes").toString().trimmed();
        if (!BytePattern::variableNames(rule.bytes).isEmpty())
            return fail(QObject::tr("规则「%1」的 bytes 里不能写 ${变量:类型}：等到的字节在流程里是 ${TRIGGER_LINE}，"
                                    "要取数在流程里用等待步骤取").arg(rule.name));
        if (!BytePattern::hasUntypedVariable(rule.bytes) && !BytePattern::parse(rule.bytes, nullptr, &detail))
            return fail(QObject::tr("规则「%1」的 bytes：%2").arg(rule.name, detail));
    } else if (source == QLatin1String("timer")) {
        rule.source = Source::Timer;
        rule.intervalMs = json.value("intervalMs").toInt(0);
        if (rule.intervalMs < 100)
            return fail(QObject::tr("规则「%1」的定时间隔 intervalMs 至少 100 毫秒").arg(rule.name));
    } else if (source == QLatin1String("disconnect")) {
        rule.source = Source::Disconnect;
    } else {
        return fail(QObject::tr("规则「%1」的 source \"%2\" 不认识，可以用 line、bytes、timer、disconnect").arg(rule.name, source));
    }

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

    QJsonObject json{
        {"id", id},
        {"name", name},
        {"enabled", enabled},
        {"trigger", trigger},
        {"startFlow", startFlow},
    };
    switch (source) {
    case Source::Line:
        json.insert("extract", extract.toJson());
        json.insert("condition", condition.toJson());
        writeMoreChecks(json, moreChecks, anyCheck);
        break;
    case Source::Bytes:
        json.insert("source", "bytes");
        json.insert("bytes", bytes);
        break;
    case Source::Timer:
        json.insert("source", "timer");
        json.insert("intervalMs", intervalMs);
        break;
    case Source::Disconnect:
        json.insert("source", "disconnect");
        break;
    }
    return json;
}

RuleEngine::RuleEngine(QObject *parent)
    : QObject(parent)
{
}

void RuleEngine::setRules(const QList<Rule> &rules)
{
    m_rules = rules;
    m_states.clear();
    rebuildSources();
}

void RuleEngine::rebuildSources()
{
    m_patterns.clear();
    m_channelRules.clear();
    QSet<QString> keepTimers;
    for (const Rule &rule : std::as_const(m_rules)) {
        if (!rule.enabled)
            continue;
        if (rule.source == Rule::Source::Line && rule.extract.isChannel()) {
            PreparedChannelRule item;
            item.rule = rule;
            item.numeric = rule.condition.isNumericComparison();
            if (item.numeric)
                item.expectedNumber = parseNumber(rule.condition.expected);
            if (!rule.moreChecks.empty()) {
                std::vector<Check> all{Check{QString(), rule.extract, rule.condition}};
                all.insert(all.end(), rule.moreChecks.begin(), rule.moreChecks.end());
                for (const Check &check : all) {
                    PreparedCheck prepared{check, check.condition.isNumericComparison(), std::nullopt};
                    if (prepared.numeric)
                        prepared.expectedNumber = parseNumber(check.condition.expected);
                    item.group.push_back(std::move(prepared));
                }
            }
            m_channelRules.append(std::move(item));
        } else if (rule.source == Rule::Source::Bytes) {
            BytePattern pattern;
            if (BytePattern::parse(rule.bytes, &pattern))
                m_patterns.insert(rule.id, pattern);
        } else if (rule.source == Rule::Source::Timer) {
            keepTimers.insert(rule.id);
            QTimer *timer = m_timers.value(rule.id);
            if (!timer) {
                timer = new QTimer(this);
                const QString id = rule.id;
                connect(timer, &QTimer::timeout, this, [this, id] {
                    for (const Rule &current : std::as_const(m_rules)) {
                        if (current.id == id && current.enabled && current.source == Rule::Source::Timer) {
                            const Rule copy = current;  // 触发后接收方可能换规则
                            fire(copy, true, QString(), [&copy] {
                                return tr("定时(每 %1 秒)").arg(double(copy.intervalMs) / 1000.0);
                            });
                            return;
                        }
                    }
                });
                m_timers.insert(rule.id, timer);
            }
            if (timer->interval() != rule.intervalMs || timer->isActive() != m_timersActive) {
                timer->setInterval(rule.intervalMs);
                if (m_timersActive) timer->start(); else timer->stop();
            }
        }
    }
    for (auto it = m_byteBuffers.begin(); it != m_byteBuffers.end();)
        it = m_patterns.contains(it.key()) ? std::next(it) : m_byteBuffers.erase(it);
    for (auto it = m_timers.begin(); it != m_timers.end();) {
        if (keepTimers.contains(it.key())) {
            ++it;
            continue;
        }
        it.value()->deleteLater();
        it = m_timers.erase(it);
    }
}

void RuleEngine::setTimersActive(bool active)
{
    m_timersActive = active;
    for (QTimer *timer : std::as_const(m_timers)) {
        if (active) timer->start(); else timer->stop();
    }
}

void RuleEngine::feedBytes(const QByteArray &data)
{
    if (m_patterns.isEmpty() || data.isEmpty())
        return;
    const QList<Rule> rules = m_rules;
    for (const Rule &rule : rules) {
        if (!rule.enabled || rule.source != Rule::Source::Bytes || !m_patterns.contains(rule.id))
            continue;
        const BytePattern pattern = m_patterns.value(rule.id);
        QStringList matchedTexts;
        {
            QByteArray &buffer = m_byteBuffers[rule.id];
            buffer += data;
            // 先收集命中并裁剪缓冲，再发触发信号，防止槽函数重入或修改规则导致引用悬空
            for (BytePattern::Match match = pattern.find(buffer); match.found(); match = pattern.find(buffer)) {
                matchedTexts.append(QString::fromLatin1(buffer.mid(match.start, match.length).toHex(' ').toUpper()));
                buffer.remove(0, match.start + match.length);
            }
            const qsizetype keep = qMax(0, pattern.maxLength() - 1);
            if (buffer.size() > keep)
                buffer.remove(0, buffer.size() - keep);
        }
        for (const QString &shown : std::as_const(matchedTexts))
            fire(rule, true, shown, [shown] { return shown; });
    }
}

void RuleEngine::feedDisconnect()
{
    const QList<Rule> rules = m_rules;
    for (const Rule &rule : rules) {
        if (rule.enabled && rule.source == Rule::Source::Disconnect)
            fire(rule, true, QString(), [] { return tr("设备断开"); });
    }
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
    rebuildSources();
}

void RuleEngine::reset()
{
    m_states.clear();
    m_byteBuffers.clear();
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
        if (!rule.enabled || rule.source != Rule::Source::Line || rule.extract.isChannel())  // 通道数值规则按帧检查，见 feedFrames
            continue;
        if (!rule.moreChecks.empty()) {
            applyGroup(rule, line);
            continue;
        }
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
    return !m_channelRules.isEmpty();
}

void RuleEngine::feedFrames(qint64 firstFrame, int count)
{
    if (!m_channelReader || count <= 0 || m_channelRules.isEmpty())
        return;
    QElapsedTimer clock;
    clock.start();
    const auto report = qScopeGuard([&clock] { PerfMonitor::add(PerfMonitor::Kind::Rules, {}, clock.nsecsElapsed()); });
    const QList<PreparedChannelRule> rules = m_channelRules;
    for (qint64 frame = firstFrame; frame < firstFrame + count; ++frame) {
        for (const PreparedChannelRule &item : rules) {
            const Rule &rule = item.rule;
            if (rule.once) {
                const auto it = m_states.constFind(rule.id);
                if (it != m_states.cend() && it->fired)
                    continue;
            }
            if (!item.group.empty()) {
                applyChannelGroup(item, frame);
                continue;
            }
            const std::optional<double> number = m_channelReader(rule.extract.channel, frame);
            if (!number)  // 这一帧这个通道没有有效值：跟这条规则无关
                continue;
            if (item.numeric) {
                const Evaluation evaluation = evaluateNumber(rule.condition, *number, item.expectedNumber);
                if (evaluation.invalid) {
                    const QString value = channelValueText(*number);
                    emit cannotEvaluate(rule.id, tr("规则「%1」从「%2」%3，无法比较")
                                                     .arg(rule.name, tr("%1 = %2").arg(rule.extract.channel, value),
                                                          evaluation.reason));
                }
                fireNumeric(rule, evaluation.matched, *number);
                continue;
            }
            const QString value = channelValueText(*number);
            apply(rule, value, [&rule, &value] { return tr("%1 = %2").arg(rule.extract.channel, value); });
        }
    }
}

void RuleEngine::fireNumeric(const Rule &rule, bool matched, double number)
{
    if (!matched) {
        if (rule.trigger == Rule::Trigger::Consecutive) {
            auto it = m_states.find(rule.id);
            if (it != m_states.end())
                it->matches = 0;
        } else if (rule.trigger == Rule::Trigger::Rising) {
            auto it = m_states.find(rule.id);
            if (it != m_states.end()) {
                it->matches = 0;
                it->active = false;
            }
        }
        return;
    }
    State &state = m_states[rule.id];
    if (rule.once && state.fired)
        return;
    if (rule.trigger == Rule::Trigger::Rising) {
        if (state.active)
            return;
        if (++state.matches < qMax(1, rule.n))
            return;
        if (m_busy) {
            emit suppressed(rule.id, tr("有流程正在运行，规则「%1」没有启动「%2」").arg(rule.name, rule.startFlow));
            return;
        }
        state.active = true;
        if (rule.once)
            state.fired = true;
        const QString value = channelValueText(number);
        emit triggered(rule.id, rule.startFlow, tr("%1 = %2").arg(rule.extract.channel, value), value);
        return;
    }
    if (rule.trigger != Rule::Trigger::Every && state.matches + 1 < rule.n) {
        ++state.matches;
        return;
    }
    if (m_busy) {
        emit suppressed(rule.id, tr("有流程正在运行，规则「%1」没有启动「%2」").arg(rule.name, rule.startFlow));
        return;
    }
    state.matches = 0;
    if (rule.once)
        state.fired = true;
    const QString value = channelValueText(number);
    emit triggered(rule.id, rule.startFlow, tr("%1 = %2").arg(rule.extract.channel, value), value);
}

void RuleEngine::apply(const Rule &rule, const std::optional<QString> &value, const ContextText &context)
{
    // m_states[id]：表里没有这一项时会自动建一个默认值(计数 0、没触发过)
    State &state = m_states[rule.id];
    if (rule.once && state.fired)
        return;

    const Evaluation evaluation = evaluate(rule.condition, value);
    if (evaluation.invalid)
        emit cannotEvaluate(rule.id, tr("规则「%1」从「%2」%3，无法比较").arg(rule.name, context(), evaluation.reason));
    fire(rule, evaluation.matched, value.value_or(QString()), context);
}

void RuleEngine::applyGroup(const Rule &rule, const QString &line)
{
    std::vector<Check> all{Check{QString(), rule.extract, rule.condition}};
    all.insert(all.end(), rule.moreChecks.begin(), rule.moreChecks.end());
    bool related = false;
    bool matched = !rule.anyCheck;  // 并且：全部满足；或者：任一满足
    QString value;
    bool haveValue = false;
    for (const Check &check : all) {
        const std::optional<QString> got = extract(check.extract, line);
        if (got || check.condition.op == Condition::Op::NotExists)
            related = true;
        const Evaluation evaluation = evaluate(check.condition, got);
        if (evaluation.invalid)
            emit cannotEvaluate(rule.id, tr("规则「%1」从「%2」%3，无法比较").arg(rule.name, line, evaluation.reason));
        if (evaluation.matched && !haveValue) {
            value = got.value_or(QString());  // 交给流程的 ${TRIGGER_VALUE}：第一个满足的条件取到的值
            haveValue = true;
        }
        matched = rule.anyCheck ? (matched || evaluation.matched) : (matched && evaluation.matched);
    }
    // 一个条件都没取到值的行跟这条规则无关：不算满足，也不打断"连续"
    if (!related)
        return;
    fire(rule, matched, value, [&line] { return line; });
}

void RuleEngine::applyChannelGroup(const PreparedChannelRule &item, qint64 frame)
{
    const Rule &rule = item.rule;
    bool related = false;
    bool matched = !rule.anyCheck;
    QString value;
    QString context;
    for (const PreparedCheck &prepared : item.group) {
        const std::optional<double> number = m_channelReader(prepared.check.extract.channel, frame);
        if (number)
            related = true;
        Evaluation evaluation;
        if (number && prepared.numeric)
            evaluation = evaluateNumber(prepared.check.condition, *number, prepared.expectedNumber);
        else
            evaluation = evaluate(prepared.check.condition,
                                  number ? std::optional<QString>(channelValueText(*number)) : std::nullopt);
        if (evaluation.invalid && number)
            emit cannotEvaluate(rule.id, tr("规则「%1」从「%2」%3，无法比较")
                                             .arg(rule.name,
                                                  tr("%1 = %2").arg(prepared.check.extract.channel, channelValueText(*number)),
                                                  evaluation.reason));
        if (evaluation.matched && context.isEmpty() && number) {
            value = channelValueText(*number);
            context = tr("%1 = %2").arg(prepared.check.extract.channel, value);
        }
        matched = rule.anyCheck ? (matched || evaluation.matched) : (matched && evaluation.matched);
    }
    if (!related)  // 这一帧这些通道都没有有效值：跟这条规则无关
        return;
    fire(rule, matched, value, [&context] { return context; });
}

void RuleEngine::fire(const Rule &rule, bool matched, const QString &value, const ContextText &context)
{
    State &state = m_states[rule.id];
    if (rule.once && state.fired)
        return;
    if (rule.trigger == Rule::Trigger::Rising) {
        applyRising(rule, state, matched, value, context);
        return;
    }
    if (!matched) {
        if (rule.trigger == Rule::Trigger::Consecutive)
            state.matches = 0;  // 断了，从头数
        return;
    }

    if (rule.trigger != Rule::Trigger::Every && state.matches + 1 < rule.n) {
        ++state.matches;
        return;
    }

    if (m_busy) {
        emit suppressed(rule.id, tr("有流程正在运行，规则「%1」没有启动「%2」").arg(rule.name, rule.startFlow));
        return;
    }

    state.matches = 0;
    if (rule.once)
        state.fired = true;
    emit triggered(rule.id, rule.startFlow, context(), value);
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
