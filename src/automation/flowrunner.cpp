#include "automation/flowrunner.h"

#include <QTimer>

#include <utility>

#include "automation/flowvalidator.h"
#include "data/commandstore.h"

namespace Automation {

namespace {

// 日志里描述"在等什么 / 在判断什么"，比如「INV Flash CRC != 0x1234」「包含 "C"」
QString checkText(const Extract &extract, const Condition &condition)
{
    QString subject;
    switch (extract.mode) {
    case Extract::Mode::AfterKeyword: subject = extract.keyword; break;
    case Extract::Mode::Json: subject = extract.path; break;
    case Extract::Mode::WholeLine: subject = QObject::tr("整行"); break;
    default: subject = QObject::tr("提取值"); break;
    }

    const QString expected = QStringLiteral("\"%1\"").arg(condition.expected);
    switch (condition.op) {
    case Condition::Op::Equal: return subject + QStringLiteral(" == ") + expected;
    case Condition::Op::NotEqual: return subject + QStringLiteral(" != ") + expected;
    case Condition::Op::Contains: return subject + QObject::tr(" 包含 ") + expected;
    case Condition::Op::NotContains: return subject + QObject::tr(" 不包含 ") + expected;
    case Condition::Op::Greater: return subject + QStringLiteral(" > ") + expected;
    case Condition::Op::Less: return subject + QStringLiteral(" < ") + expected;
    case Condition::Op::GreaterEqual: return subject + QStringLiteral(" >= ") + expected;
    case Condition::Op::LessEqual: return subject + QStringLiteral(" <= ") + expected;
    case Condition::Op::Exists: return subject + QObject::tr(" 存在");
    case Condition::Op::NotExists: return subject + QObject::tr(" 不存在");
    case Condition::Op::Regex: return subject + QObject::tr(" 匹配 ") + expected;
    }
    return subject;
}

} // namespace

FlowRunner::FlowRunner(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);  // 只响一次：等待超时、延时到了
    connect(m_timer, &QTimer::timeout, this, &FlowRunner::onTimer);
}

QString FlowRunner::resultText(Result result)
{
    switch (result) {
    case Result::Success: return tr("成功");
    case Result::Failed: return tr("失败");
    case Result::Timeout: return tr("超时");
    case Result::Cancelled: return tr("已取消");
    }
    return QString();
}

void FlowRunner::setFlows(const QList<Flow> &flows)
{
    // 运行中的步骤指向 m_flows 里的数据，换之前必须先停
    if (isRunning())
        stop();
    m_flows.clear();
    for (const Flow &flow : flows)
        m_flows.insert(flow.id, flow);
}

bool FlowRunner::start(const QString &flowId)
{
    if (isRunning() || !m_flows.contains(flowId))
        return false;

    m_waiting = Waiting::None;
    m_lastSent.clear();
    m_lastLine.clear();
    m_pendingLines.clear();

    const Flow &flow = m_flows[flowId];
    m_stack.append(Frame{&flow, nullptr, {Block{&flow.steps, 0}}});
    emit logMessage(tr("开始流程「%1」").arg(flow.name));
    emit runningChanged(true);
    advance();
    return true;
}

void FlowRunner::stop()
{
    if (!isRunning())
        return;
    m_timer->stop();
    m_stack.clear();
    m_waiting = Waiting::None;
    m_pendingLines.clear();
    emit logMessage(tr("已停止"));
    emit finished(Result::Cancelled, tr("手动停止"));
    emit runningChanged(false);
}

QString FlowRunner::currentPath() const
{
    QStringList parts;
    for (const Frame &frame : m_stack)
        parts.append(frame.flow->name);
    if (m_currentStep)
        parts.append(stepLabel(*m_currentStep));
    return parts.join(QStringLiteral(" › "));
}

QString FlowRunner::stepLabel(const Step &step) const
{
    return step.id.isEmpty() ? stepTypeName(step.type) : step.id;
}

// 一步步往下执行，直到要等待、或者整个流程结束
void FlowRunner::advance()
{
    if (m_advancing)
        return;  // 已经在执行了(比如步骤里发出的信号绕回来又调到这里)，外层的循环会接着走
    m_advancing = true;

    while (!m_stack.isEmpty() && m_waiting == Waiting::None) {
        Frame &frame = m_stack.last();
        if (frame.blocks.isEmpty()) {  // 这个流程的步骤都走完了：成功返回
            finishFrame(Result::Success, QString());
            continue;
        }
        Block &block = frame.blocks.last();
        if (block.index >= block.steps->size()) {  // 这一串(比如 if 的分支)走完了，回到外面那一串
            frame.blocks.removeLast();
            continue;
        }
        // 先把下标往后挪再执行：执行时可能往栈里压东西，frame、block 这两个引用之后就不能再用了
        const Step &step = (*block.steps)[block.index++];
        execute(step);
    }

    m_advancing = false;

    // 执行过程中排队的行：正在等的话拿出来看看；不在等就扔掉(它们不是给后面的等待步骤的)
    const QStringList pending = std::exchange(m_pendingLines, QStringList());
    for (const QString &line : pending) {
        if (m_waiting != Waiting::Line)
            break;
        feedLine(line);
    }
}

void FlowRunner::execute(const Step &step)
{
    m_currentStep = &step;
    emit stepChanged(currentPath());

    switch (step.type) {
    case Step::Type::Send: {
        Command command = step.inlineCommand;
        if (!step.command.isEmpty()) {
            const int index = m_commands ? m_commands->indexOf(step.command) : -1;
            if (index < 0) {
                finishFrame(Result::Failed, tr("指令台里没有指令「%1」").arg(step.command));
                return;
            }
            command = m_commands->at(index);
        }
        bool ok = false;
        m_lastSent = command.payload(&ok);
        if (!ok || m_lastSent.isEmpty()) {
            finishFrame(Result::Failed, tr("要发送的内容是空的或者写错了"));
            return;
        }
        m_lastSentShown = command.format == Command::Format::Hex
                              ? QString::fromLatin1(m_lastSent.toHex(' ').toUpper())
                              : command.content;
        emit logMessage(tr("发送：%1").arg(m_lastSentShown));
        emit sendRequested(m_lastSent, m_lastSentShown);
        return;
    }
    case Step::Type::Wait:
        m_waitStep = &step;
        m_attempt = 1;
        startWaitAttempt();
        return;
    case Step::Type::Delay:
        emit logMessage(tr("延时 %1 ms").arg(step.ms));
        m_waiting = Waiting::Delay;
        m_timer->start(step.ms);
        return;
    case Step::Type::If: {
        const Evaluation result = evaluate(step.condition, extract(step.extract, m_lastLine));
        emit logMessage(tr("判断 %1：%2").arg(checkText(step.extract, step.condition),
                                               result.matched ? tr("满足") : tr("不满足")));
        const std::vector<Step> &branch = result.matched ? step.thenSteps : step.elseSteps;
        m_stack.last().blocks.append(Block{&branch, 0});
        return;
    }
    case Step::Type::Log:
        emit logMessage(step.message);
        return;
    case Step::Type::Return:
        finishFrame(step.success ? Result::Success : Result::Failed, step.message);
        return;
    case Step::Type::Call: {
        const auto found = m_flows.constFind(step.flow);
        if (found == m_flows.constEnd()) {
            finishFrame(Result::Failed, tr("没有流程「%1」").arg(step.flow));
            return;
        }
        if (m_stack.size() >= kMaxCallDepth) {
            finishFrame(Result::Failed, tr("子流程嵌套超过 %1 层").arg(kMaxCallDepth));
            return;
        }
        emit logMessage(tr("调用子流程「%1」").arg(found->name));
        m_stack.append(Frame{&*found, &step, {Block{&found->steps, 0}}});
        return;
    }
    }
}

void FlowRunner::startWaitAttempt()
{
    const Step &step = *m_waitStep;
    const int attempts = step.retries + 1;
    emit logMessage(attempts > 1 ? tr("等待 %1(%2 ms，第 %3/%4 次)")
                                       .arg(checkText(step.extract, step.condition))
                                       .arg(step.timeoutMs)
                                       .arg(m_attempt)
                                       .arg(attempts)
                                 : tr("等待 %1(%2 ms)").arg(checkText(step.extract, step.condition)).arg(step.timeoutMs));
    m_waiting = Waiting::Line;
    m_timer->start(step.timeoutMs);
}

void FlowRunner::feedLine(const QString &line)
{
    if (m_advancing) {
        m_pendingLines.append(line);
        return;
    }
    if (m_waiting != Waiting::Line)
        return;  // 没在等：这一行跟流程无关

    if (!evaluate(m_waitStep->condition, extract(m_waitStep->extract, line)).matched)
        return;

    m_timer->stop();
    m_waiting = Waiting::None;
    m_lastLine = line;
    emit logMessage(tr("等到：%1").arg(line));
    advance();
}

void FlowRunner::onTimer()
{
    if (m_waiting == Waiting::Delay) {
        m_waiting = Waiting::None;
        advance();
        return;
    }
    if (m_waiting != Waiting::Line)
        return;

    const Step &step = *m_waitStep;
    const QString what = checkText(step.extract, step.condition);
    if (m_attempt <= step.retries) {  // 还有重试次数
        ++m_attempt;
        emit logMessage(tr("没等到 %1，重试").arg(what));
        if (step.resendOnRetry && !m_lastSent.isEmpty()) {
            emit logMessage(tr("重发：%1").arg(m_lastSentShown));
            emit sendRequested(m_lastSent, m_lastSentShown);
        }
        startWaitAttempt();
        return;
    }

    m_waiting = Waiting::None;
    if (step.continueOnTimeout) {
        emit logMessage(tr("没等到 %1，继续往下").arg(what));
    } else {
        finishFrame(Result::Timeout, tr("等待超时：%1").arg(what));
    }
    advance();
}

// 当前这一层流程结束。最外层结束就是整个运行结束；
// 子流程结束就回到调用它的地方，失败的话看 call 步骤要不要一起失败
void FlowRunner::finishFrame(Result result, const QString &message)
{
    const Frame done = m_stack.takeLast();
    m_currentStep = nullptr;
    emit logMessage(message.isEmpty() ? tr("流程「%1」%2").arg(done.flow->name, resultText(result))
                                      : tr("流程「%1」%2：%3").arg(done.flow->name, resultText(result), message));

    if (m_stack.isEmpty()) {
        m_timer->stop();
        m_waiting = Waiting::None;
        emit finished(result, message);
        emit runningChanged(false);
        return;
    }

    if (result == Result::Success)
        return;  // 回到上一层，接着执行 call 后面的步骤
    if (result != Result::Cancelled && done.callStep && done.callStep->continueOnFail) {
        emit logMessage(tr("子流程没成功，按配置继续往下"));
        return;
    }
    finishFrame(result, message);  // 上一层也跟着结束，一直传到最外层或者允许继续的那一层
}

} // namespace Automation
