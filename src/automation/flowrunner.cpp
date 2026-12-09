#include "automation/flowrunner.h"
#include "data/perfmonitor.h"
#include <QScopeGuard>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QRegularExpression>
#include <QDateTime>

#include <QJSEngine>
#include <QJSValue>
#include <QJSValueIterator>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QProcess>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QNetworkAccessManager>

#include <algorithm>
#include <cmath>
#include <limits>

#include <utility>

#include "automation/describe.h"
#include "automation/flowvalidator.h"
#include "automation/recordfile.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "data/remotefileops.h"
#include "data/remotefoldersync.h"
#include "data/hexvalue.h"
#include "data/scriptwatchdog.h"

namespace Automation {

FlowRunner::FlowRunner(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);  // 只响一次：等待超时、延时到了
    // 默认的粗略计时可能提前最多 5% 响(延时 100 ms 可能 95 ms 就到)；流程里的延时、超时要至少等够
    m_timer->setTimerType(Qt::PreciseTimer);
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
        hardStop();  // 收尾也指向旧数据，不能再执行
    m_flows.clear();
    m_runtimeNames.clear();
    for (const Flow &flow : flows) {
        m_flows.insert(flow.id, flow);
        for (const QString &name : stepVariableNames(flow)) {
            if (!m_runtimeNames.contains(name))
                m_runtimeNames.append(name);
        }
    }
}

QString FlowRunner::expand(const QString &text) const
{
    if (!hasVariable(text))
        return text;
    QStringList missing;  // 不认识的名字原样留着(读配置时已经查过，这里一般不会有)
    return expandVariables(text, m_vars, &missing);
}

Extract FlowRunner::resolvedExtract(const Extract &extract) const
{
    Extract ext = extract;
    if (hasVariable(ext.keyword)) ext.keyword = expand(ext.keyword);
    if (hasVariable(ext.delimiter)) ext.delimiter = expand(ext.delimiter);
    if (hasVariable(ext.pattern)) ext.pattern = expand(ext.pattern);
    if (hasVariable(ext.path)) ext.path = expand(ext.path);
    if (hasVariable(ext.channel)) ext.channel = expand(ext.channel);
    return ext;
}

Evaluation FlowRunner::check(const Check &check, const QString *line, qint64 frame) const
{
    // 目标值与提取规则里都可以写 ${变量}(含子流程参数、局部变量、上一步 saveAs 存下来的值)
    Condition condition = check.condition;
    condition.expected = expand(condition.expected);
    const Extract ext = resolvedExtract(check.extract);
    if (check.isChannel()) {
        // 通道数值：通道没有、或者这一帧没有有效值，就是"字段不存在"
        const std::optional<double> number =
            m_channelReader ? m_channelReader(ext.channel, frame) : std::nullopt;
        if (!number && !line)
            return {};  // 按帧判断时，这一帧没有这个通道的值跟这个条件无关
        return evaluate(condition, number ? std::optional<QString>(channelValueText(*number)) : std::nullopt);
    }
    if (check.variable.isEmpty() && !line)
        return {};
    const QString input = check.variable.isEmpty() ? *line : m_vars.value(check.variable);
    return evaluate(condition, extract(ext, input));
}

bool FlowRunner::checkAll(const Step &step, const QString *line, qint64 frame, int *matchedIndex) const
{
    // 不用 step.checks()：按帧判断时每帧都走这里，免得每次拷一份
    const Check primary{step.variable, step.extract, step.condition};
    const size_t count = step.moreChecks.size() + 1;
    int first = -1;
    for (size_t i = 0; i < count; ++i) {
        const bool matched = check(i == 0 ? primary : step.moreChecks[i - 1], line, frame).matched;
        if (matched && first < 0)
            first = int(i);
        if (step.anyCheck && matched)
            break;
        if (!step.anyCheck && !matched)
            return false;
    }
    if (first < 0)
        return false;
    if (matchedIndex)
        *matchedIndex = first;
    return true;
}

QString FlowRunner::waitValue(const Step &step, const QString &line, int index) const
{
    // 存的是按 extract 取出来的那部分(没设提取方式就是整行)；通道条件存通道最新值
    const std::vector<Check> all = step.checks();
    const Check &which = all[size_t(qBound(0, index, int(all.size()) - 1))];
    const Extract ext = resolvedExtract(which.extract);
    if (which.isChannel()) {
        const std::optional<double> number = m_channelReader ? m_channelReader(ext.channel, -1) : std::nullopt;
        return number ? channelValueText(*number) : QString();
    }
    return extract(ext, line).value_or(QString());
}

bool FlowRunner::evaluateCondition(const Step &step, const QString &line, bool *matched, QString *error, qint64 frame)
{
    if (!step.expression.isEmpty())
        return evaluateBoolExpression(step.expression, line, matched, error);
    if (matched)
        *matched = checkAll(step, &line, frame);
    return true;
}

bool FlowRunner::evaluateWait(const Step &step, const QString &line, bool *matched, int *index, QString *error)
{
    *index = 0;
    if (!step.expression.isEmpty())
        return evaluateBoolExpression(step.expression, line, matched, error);
    *matched = checkAll(step, &line, -1, index);
    return true;
}

bool FlowRunner::jumpTo(const QString &target)
{
    // 从最里面那一串往外找：先找同一层，找不到再去外面一层(跳出 if 分支、跳出循环)
    Frame &frame = m_stack.last();
    for (qsizetype b = frame.blocks.size() - 1; b >= 0; --b) {
        const std::vector<Step> &steps = *frame.blocks[b].steps;
        for (size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].id != target)
                continue;
            // 找到了：比它里面的那些串(分支、循环体)都不要了，从这一步接着执行
            while (frame.blocks.size() > b + 1)
                frame.blocks.removeLast();
            frame.blocks[b].index = i;
            return true;
        }
    }
    return false;
}

void FlowRunner::noteFailure(const Frame &outermost)
{
    m_failedFlow = outermost.flow ? outermost.flow->id : QString();
    m_failedStep = outermost.blocks.isEmpty() ? -1 : int(outermost.blocks.first().index) - 1;
}

bool FlowRunner::isCleaningUp() const
{
    return std::any_of(m_stack.cbegin(), m_stack.cend(), [](const Frame &frame) { return frame.inCleanup; });
}

bool FlowRunner::cleanupPending() const
{
    return std::any_of(m_stack.cbegin(), m_stack.cend(),
                       [](const Frame &frame) { return !frame.cleanupStarted && !frame.flow->cleanup.empty(); });
}

void FlowRunner::beginCleanup(Frame &frame, Result result, const QString &message)
{
    // 不管停在什么等待上，都不等了，从收尾的第一步开始
    m_timer->stop();
    m_waiting = Waiting::None;
    m_waitStep = nullptr;
    m_externalStep = nullptr;
    m_pendingLines.clear();
    m_pendingBytes.clear();
    m_byteBuffer.clear();
    m_currentStep = nullptr;
    if (&frame == &m_stack.first() && (result == Result::Failed || result == Result::Timeout))
        noteFailure(frame);  // 记的是正常步骤停在哪(「从失败的那一步重跑」用)，不是收尾的
    frame.inCleanup = true;
    frame.cleanupStarted = true;
    frame.cleanupResult = result;
    frame.cleanupMessage = message;
    frame.blocks = {Block{&frame.flow->cleanup, 0}};
    emit logMessage(message.isEmpty() ? tr("流程「%1」%2，执行收尾步骤").arg(frame.flow->name, resultText(result))
                                      : tr("流程「%1」%2(%3)，执行收尾步骤").arg(frame.flow->name, resultText(result), message),
                    QStringLiteral("warning"));
}

void FlowRunner::abort(const QString &message)
{
    if (!isCleaningUp() && cleanupPending()) {
        // 各层的收尾照常执行(比如死循环保护停下来，也要给设备发停止)
        m_aborting = true;
        finishFrame(Result::Failed, message);
        return;
    }
    if (!m_stack.isEmpty())
        noteFailure(m_stack.first());
    m_timer->stop();
    m_stack.clear();
    m_waiting = Waiting::None;
    m_currentStep = nullptr;
    m_waitStep = nullptr;
    m_pendingLines.clear();
    m_pendingBytes.clear();
    m_byteBuffer.clear();
    cancelExternal();
    m_externalStep = nullptr;
    emit logMessage(tr("流程失败：%1").arg(message), QStringLiteral("error"));
    emit finished(Result::Failed, message);
    emit runningChanged(false);
}

bool FlowRunner::start(const QString &flowId, int delayMs, const QString &triggerLine, const QString &triggerValue,
                       int fromStep)
{
    if (isRunning() || !m_flows.contains(flowId))
        return false;
    if (fromStep < 0 || (fromStep > 0 && size_t(fromStep) >= m_flows[flowId].steps.size()))
        return false;
    m_failedStep = -1;
    m_failedFlow.clear();
    m_aborting = false;
    m_stepExecuted = false;
    m_runClock.start();

    m_waiting = Waiting::None;
    m_currentStep = nullptr;
    m_waitStep = nullptr;
    m_externalStep = nullptr;
    m_lastSent.clear();
    m_lastLine.clear();
    m_pendingLines.clear();
    m_pendingBytes.clear();
    m_byteBuffer.clear();
    // 运行中的变量每次都从头来：全局变量的值，再加上 set / saveAs 用到、但全局里没有的(空的)
    m_vars = m_globals;
    for (const QString &name : std::as_const(m_runtimeNames)) {
        if (!m_vars.contains(name))
            m_vars.insert(name, QString());
    }
    m_vars.insert(kTriggerLine, triggerLine);
    m_vars.insert(kTriggerValue, triggerValue);

    const Flow &flow = m_flows[flowId];
    Frame root;
    root.flow = &flow;
    root.blocks = {Block{&flow.steps, size_t(fromStep)}};
    enterScope(root, flow, {});
    m_stack.append(std::move(root));
    emit runningChanged(true);
    if (delayMs > 0) {
        // 跟延时步骤一样：开定时器，到了 onTimer 里接着 advance()。这期间收到的行不拿去匹配
        emit logMessage(tr("%1 ms 后开始流程「%2」").arg(delayMs).arg(flow.name));
        m_waiting = Waiting::Delay;
        m_waitClock.start();
        m_waitLimitMs = delayMs;
        m_timer->start(delayMs);
        return true;
    }
    if (fromStep > 0)
        emit logMessage(tr("从第 %1 步「%2」开始流程「%3」(前面的步骤跳过)")
                            .arg(fromStep + 1).arg(stepLabel(flow.steps[size_t(fromStep)]), flow.name));
    else
        emit logMessage(tr("开始流程「%1」").arg(flow.name));
    advance();
    return true;
}

void FlowRunner::stop()
{
    if (!isRunning())
        return;
    if (isCleaningUp() || !m_stepExecuted || !cleanupPending()) {
        hardStop();
        return;
    }
    m_timer->stop();
    cancelExternal();
    emit logMessage(tr("正在停止：先执行收尾步骤(再次点击「停止」将立即结束)"), QStringLiteral("warning"));
    finishFrame(Result::Cancelled, tr("手动停止"));
    advance();
}

void FlowRunner::hardStop()
{
    if (!isRunning())
        return;
    m_aborting = false;
    m_timer->stop();
    m_stack.clear();
    m_waiting = Waiting::None;
    m_currentStep = nullptr;
    m_waitStep = nullptr;
    m_pendingLines.clear();
    m_pendingBytes.clear();
    m_byteBuffer.clear();
    cancelExternal();
    m_externalStep = nullptr;
    emit logMessage(tr("已停止"));
    emit finished(Result::Cancelled, tr("手动停止"));
    emit runningChanged(false);
}

QString FlowRunner::currentPath() const
{
    QStringList parts;
    for (const Frame &frame : m_stack)
        parts.append(frame.inCleanup ? tr("%1(收尾)").arg(frame.flow->name) : frame.flow->name);
    if (m_currentStep)
        parts.append(stepLabel(*m_currentStep));
    return parts.join(QStringLiteral(" › "));
}

QString FlowRunner::monitorText() const
{
    if (!isRunning())
        return {};
    auto seconds = [](qint64 ms) { return QString::number(double(ms) / 1000.0, 'f', 1); };
    QStringList parts;
    const qint64 waited = m_waitClock.isValid() ? m_waitClock.elapsed() : 0;
    const QString limit = m_waitLimitMs > 0 ? tr(" / %1 s").arg(seconds(m_waitLimitMs)) : QString();
    switch (m_waiting) {
    case Waiting::Line: {
        const Step &step = *m_waitStep;
        parts << tr("等 %1").arg(describeWait(step))
              << tr("已等 %1 s%2").arg(seconds(waited), limit);
        if (step.retries > 0)
            parts << tr("第 %1/%2 次").arg(m_attempt).arg(step.retries + 1);
        break;
    }
    case Waiting::Delay:
        parts << tr("延时 %1 s%2").arg(seconds(waited), limit);
        break;
    case Waiting::Transfer:
        parts << tr("传输文件，已 %1 s").arg(seconds(waited));
        break;
    case Waiting::User:
        parts << tr("等你点「继续」，已 %1 s").arg(seconds(waited));
        break;
    case Waiting::Checksum:
        parts << tr("计算校验，已 %1 s").arg(seconds(waited));
        break;
    case Waiting::Prepare:
        parts << tr("准备文件(刷新在线文件夹 / 下载)，已 %1 s").arg(seconds(waited));
        break;
    case Waiting::External:
        parts << (m_process ? tr("等待程序运行结束") : tr("等服务器回复")) << tr("已等 %1 s%2").arg(seconds(waited), limit);
        break;
    case Waiting::None:
        break;
    }
    parts << tr("共 %1 s").arg(seconds(m_runClock.elapsed()));
    return parts.join(QStringLiteral(" · "));
}

QString FlowRunner::currentFlowId() const
{
    return m_stack.isEmpty() ? QString() : m_stack.first().flow->id;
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
    const auto resetAdvancing = qScopeGuard([this] { m_advancing = false; });

    for (;;) {
        int executed = 0;  // 这一口气执行了几步(循环体重新开始也算一步)，超过上限当成死循环
        while (!m_stack.isEmpty() && m_waiting == Waiting::None) {
            if (++executed > kMaxStepsWithoutWait) {
                abort(tr("连续执行 %1 步均无等待或延时，可能存在死循环(如 goto 跳回、循环中无等待)。"
                         "请在循环中添加等待或延时步骤").arg(kMaxStepsWithoutWait));
                executed = 0;  // 有收尾时接着执行收尾；没有的话栈已经清空，循环自然结束
                continue;
            }
            Frame &frame = m_stack.last();
            if (frame.blocks.isEmpty()) {  // 这个流程的步骤都走完了：成功返回
                finishFrame(Result::Success, QString());
                continue;
            }
            Block &block = frame.blocks.last();
            if (block.index >= block.steps->size()) {  // 这一串(比如 if 的分支)走完了
                if (block.repeat) {  // 是循环体：看要不要再来一遍
                    const Step &repeat = *block.repeat;
                    bool done = false;
                    if (repeat.forEach) {
                        if (block.iteration < block.items->size()) {
                            const FolderItem &item = block.items->at(block.iteration);
                            ++block.iteration;
                            block.index = 0;
                            assignFolderItem(repeat, item, block.iteration);
                            emit logMessage(tr("第 %1/%2 个文件：%3").arg(block.iteration).arg(block.items->size()).arg(item.name));
                            continue;
                        }
                        done = true;
                    } else if (repeat.whileMode) {
                        if (repeat.times > 0 && block.iteration >= repeat.times) {
                            done = true;
                        } else {
                            bool matched = false;
                            QString exprError;
                            if (!evaluateCondition(repeat, m_lastLine, &matched, &exprError)) {
                                finishFrame(Result::Failed, tr("循环条件表达式出错：%1").arg(exprError));
                                continue;
                            }
                            done = !matched;
                            if (done)
                                emit logMessage(tr("循环条件不再满足，结束循环"));
                        }
                    } else {
                        if (repeat.hasUntil) {
                            bool matched = false;
                            QString exprError;
                            if (!evaluateCondition(repeat, m_lastLine, &matched, &exprError)) {
                                finishFrame(Result::Failed, tr("循环结束条件表达式出错：%1").arg(exprError));
                                continue;
                            }
                            const QString subject = !repeat.expression.isEmpty()
                                                        ? tr("表达式(%1)").arg(repeat.expression)
                                                        : describeChecks(repeat, [this](const QString &name) { return expand(QStringLiteral("${%1}").arg(name)); });
                            emit logMessage(tr("循环结束条件 %1：%2")
                                                .arg(subject,
                                                     matched ? tr("满足，结束循环") : tr("不满足")));
                            done = matched;
                        }
                        if (!done && repeat.times > 0 && block.iteration >= repeat.times)
                            done = true;
                    }
                    if (!done) {
                        ++block.iteration;
                        block.index = 0;
                        emit logMessage(repeat.times > 0 ? tr("第 %1/%2 遍").arg(block.iteration).arg(repeat.times)
                                                         : tr("第 %1 遍").arg(block.iteration));
                        continue;
                    }
                }
                frame.blocks.removeLast();  // 回到外面那一串
                continue;
            }
            // 先把下标往后挪再执行：执行时可能往栈里压东西，frame、block 这两个引用之后就不能再用了
            const Step &step = (*block.steps)[block.index++];
            execute(step);
        }

        // 执行过程中排队的行/字节：如果正好停在对应的等待步骤上，就在这里循环消费掉，避免递归深挖调用栈
        bool matchedPending = false;
        while (m_waiting == Waiting::Line && m_waitStep && m_waitStep->hasLineCheck()
               && m_waitStep->bytes.isEmpty() && !m_pendingLines.isEmpty()) {
            const QString line = m_pendingLines.takeFirst();
            bool matched = false;
            int index = 0;
            QString exprError;
            if (!evaluateWait(*m_waitStep, line, &matched, &index, &exprError)) {
                m_timer->stop();
                m_waiting = Waiting::None;
                finishFrame(Result::Failed, tr("等待条件表达式出错：%1").arg(exprError));
                matchedPending = true;
                break;
            }
            if (!matched)
                continue;
            m_lastLine = line;
            const QString value = waitValue(*m_waitStep, line, index);
            m_timer->stop();
            m_waiting = Waiting::None;
            emit logMessage(tr("等到：%1").arg(line));
            if (!m_waitStep->saveAs.isEmpty()) {
                assign(m_waitStep->saveAs, value);
                emit logMessage(tr("变量 %1 = %2").arg(m_waitStep->saveAs, value));
            }
            matchedPending = true;
            break;
        }
        if (matchedPending)
            continue;

        if (m_waiting == Waiting::Line && m_waitStep && !m_waitStep->bytes.isEmpty() && !m_pendingBytes.isEmpty()) {
            const QByteArray pending = std::exchange(m_pendingBytes, QByteArray());
            if (tryConsumeBytes(pending))
                continue;
        }

        m_pendingLines.clear();
        m_pendingBytes.clear();
        break;
    }
}

void FlowRunner::execute(const Step &step)
{
    m_currentStep = &step;
    m_stepExecuted = true;
    emit stepChanged(currentPath());

    switch (step.type) {
    case Step::Type::ChannelSend: {
        bool ok = false;
        QString error;
        emit channelSendRequested(step.channelAction, step.channelProfile, &ok, &error);
        if (!ok) {
            finishFrame(Result::Failed, error.isEmpty() ? tr("通道发送不可用") : error);
            return;
        }
        emit logMessage(tr("通道发送：%1").arg(step.channelAction == QLatin1String("start") ? tr("启动")
                                           : step.channelAction == QLatin1String("stop") ? tr("停止") : tr("发送一次")));
        return;
    }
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
        command.content = expand(command.content);  // 发送的内容里可以有 ${运行中的变量}
        if (command.format == Command::Format::Hex && HexValue::contains(command.content)) {
            // 十六进制里的 ${变量:i16le} 这种：按变量现在的值编成字节。值写成 0x1F 也认
            QString problem;
            if (!fillHexVariables(&command.content, m_vars, &problem)) {
                finishFrame(Result::Failed, tr("要发送的内容填不了值：%1").arg(problem));
                return;
            }
            if (HexValue::contains(command.content)) {
                finishFrame(Result::Failed, tr("要发送的内容里有没有值的变量：%1").arg(command.content));
                return;
            }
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
        if (!step.bytes.isEmpty()) {
            QString problem;
            if (!BytePattern::parse(expand(step.bytes), &m_bytePattern, &problem)) {
                finishFrame(Result::Failed, tr("等待的字节写错了：%1").arg(problem));
                return;
            }
        }
        startWaitAttempt();
        return;
    case Step::Type::Delay:
        emit logMessage(tr("延时 %1 ms").arg(step.ms));
        m_waiting = Waiting::Delay;
        m_waitClock.start();
        m_waitLimitMs = step.ms;
        m_timer->start(step.ms);
        return;
    case Step::Type::If: {
        bool matched = false;
        QString exprError;
        if (!evaluateCondition(step, m_lastLine, &matched, &exprError)) {
            finishFrame(Result::Failed, tr("判断条件表达式出错：%1").arg(exprError));
            return;
        }
        // 判断变量时写出变量名和它现在的值，不写成「整行」(会误会成在判断设备那一行)
        const QString subject = !step.expression.isEmpty()
                                    ? tr("表达式(%1)").arg(step.expression)
                                    : describeChecks(step, [this](const QString &name) { return expand(QStringLiteral("${%1}").arg(name)); });
        emit logMessage(tr("判断 %1：%2").arg(subject,
                                               matched ? tr("满足") : tr("不满足")));
        const std::vector<Step> &branch = matched ? step.thenSteps : step.elseSteps;
        m_stack.last().blocks.append(Block{&branch, 0});
        return;
    }
    case Step::Type::Log:
        emit logMessage(expand(step.message), step.level);
        return;
    case Step::Type::Repeat:
        if (step.forEach && prepareFiles(step))
            return;
        if (step.forEach) {
            QList<FolderItem> items;
            QString error;
            if (!listFolder(step, &items, &error)) {
                finishFrame(Result::Failed, error);
                return;
            }
            const QString folder = expand(step.forEachFolder);
            const QString shown = step.forEachDisk ? QDir::toNativeSeparators(folder)
                                                   : (folder.isEmpty() ? tr("未分类") : folder);
            if (items.isEmpty()) {
                emit logMessage(tr("文件夹「%1」中没有匹配的文件，跳过循环").arg(shown), QStringLiteral("warning"));
                return;
            }
            emit logMessage(tr("开始遍历文件夹「%1」(共 %2 个文件)").arg(shown).arg(items.size()));
            emit logMessage(tr("第 1/%1 个文件：%2").arg(items.size()).arg(items.first().name));
            assignFolderItem(step, items.first(), 1);
            Block block{&step.repeatSteps, 0, &step, 1};
            block.items = std::make_shared<const QList<FolderItem>>(std::move(items));
            m_stack.last().blocks.append(block);
            return;
        }
        if (step.whileMode) {
            bool matched = false;
            QString exprError;
            if (!evaluateCondition(step, m_lastLine, &matched, &exprError)) {
                finishFrame(Result::Failed, tr("循环条件表达式出错：%1").arg(exprError));
                return;
            }
            if (!matched) {
                emit logMessage(tr("循环条件不满足，跳过循环"));
                return;
            }
        }
        emit logMessage(step.times > 0 ? tr("开始循环(共 %1 遍)").arg(step.times) : tr("开始循环"));
        m_stack.last().blocks.append(Block{&step.repeatSteps, 0, &step, 1});
        return;
    case Step::Type::Break: {
        Frame &frame = m_stack.last();
        for (qsizetype b = frame.blocks.size() - 1; b >= 0; --b) {
            if (frame.blocks[b].repeat) {
                while (frame.blocks.size() > b)
                    frame.blocks.removeLast();
                emit logMessage(tr("跳出循环"));
                return;
            }
        }
        finishFrame(Result::Failed, tr("break 只能写在循环体内"));
        return;
    }
    case Step::Type::Continue: {
        Frame &frame = m_stack.last();
        for (qsizetype b = frame.blocks.size() - 1; b >= 0; --b) {
            if (frame.blocks[b].repeat) {
                while (frame.blocks.size() > b + 1)
                    frame.blocks.removeLast();
                frame.blocks[b].index = frame.blocks[b].steps->size();
                emit logMessage(tr("继续下一轮循环"));
                return;
            }
        }
        finishFrame(Result::Failed, tr("continue 只能写在循环体内"));
        return;
    }
    case Step::Type::Goto:
        emit logMessage(tr("跳到「%1」").arg(step.gotoTarget));
        if (!jumpTo(step.gotoTarget))
            abort(tr("找不到要跳到的步骤「%1」").arg(step.gotoTarget));  // 读配置时查过，一般不会走到
        return;
    case Step::Type::Set: {
        QString value = expand(step.value);
        if (step.calc) {
            QString error;
            if (!calculate(value, &value, &error)) {
                finishFrame(Result::Failed, tr("变量 %1 的算式「%2」出错：%3").arg(step.variable, step.value, error));
                return;
            }
        }
        assign(step.variable, value);
        emit logMessage(tr("变量 %1 = %2").arg(step.variable, value));
        return;
    }
    case Step::Type::Record: {
        QString path = expand(step.file);
        if (QFileInfo(path).isRelative())
            path = QDir(m_recordFolder.isEmpty() ? QDir::currentPath() : m_recordFolder).filePath(path);
        QStringList headers;
        QStringList values;
        if (step.recordTime) {
            headers.append(tr("时间"));
            values.append(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
        }
        for (const auto &[name, value] : step.columns) {
            headers.append(name);
            values.append(expand(value));
        }
        QString error;
        if (!RecordFile::append(path, headers, values, &error)) {
            if (step.continueOnFail)
                emit logMessage(tr("没记下来(%1)，按配置继续往下").arg(error), QStringLiteral("warning"));
            else
                finishFrame(Result::Failed, tr("记录到表格失败：%1").arg(error));
            return;
        }
        emit logMessage(tr("记录到 %1：%2").arg(QFileInfo(path).fileName(), values.join(QStringLiteral(", "))));
        return;
    }
    case Step::Type::Run:
    case Step::Type::Http:
        startExternal(step);
        return;
    case Step::Type::Checksum:
        if (step.checksumSource == Step::ChecksumSource::File && prepareFiles(step))
            return;
        startChecksum(step);
        return;
    case Step::Type::File: {
        if (prepareFiles(step))
            return;
        QString error;
        if (!runFileStep(step, &error)) {
            if (step.continueOnFail)
                emit logMessage(tr("%1，按配置继续往下").arg(error), QStringLiteral("warning"));
            else
                finishFrame(Result::Failed, error);
        }
        return;
    }
    case Step::Type::Extension: {
        // 扩展系统已移除(#9)：老流程里的扩展步骤保留配置，运行到这里按失败处理
        const QString error = tr("扩展步骤 %1 已不再支持，请改用「执行脚本」或「HTTP 请求」步骤").arg(step.extensionStep);
        if (step.continueOnFail)
            emit logMessage(tr("%1，按配置继续往下").arg(error), QStringLiteral("warning"));
        else
            finishFrame(Result::Failed, error);
        return;
    }
    case Step::Type::Script: {
        QString error;
        if (!runScript(step, &error)) {
            if (step.continueOnFail)
                emit logMessage(tr("%1，按配置继续往下").arg(error), QStringLiteral("warning"));
            else
                finishFrame(Result::Failed, error);
        }
        return;
    }
    case Step::Type::Notify:
        emit logMessage(tr("提示：%1").arg(expand(step.message)));
        if (step.waitForUser) {
            m_waiting = Waiting::User;  // 先标成在等，再发信号：界面可能当场就回答
            m_waitClock.start();
            m_waitLimitMs = 0;
        }
        emit notifyRequested(expand(step.message), step.waitForUser);
        return;
    case Step::Type::Sound:
        emit logMessage(tr("提示音 %1").arg(describeStep(step, nullptr)));
        emit soundRequested(step.sound, step.durationMs);
        return;
    case Step::Type::Return:
        finishFrame(step.success ? Result::Success : Result::Failed, expand(step.message), expand(step.value));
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
        // 实参在调用方作用域中求值，再压入子流程作用域
        QHash<QString, QString> resolvedArgs;
        QStringList argLog;
        for (const auto &[argName, argExpr] : step.callArgs) {
            const QString val = expand(argExpr);
            resolvedArgs.insert(argName, val);
            argLog.append(QStringLiteral("%1=%2").arg(argName, val));
        }
        emit logMessage(argLog.isEmpty()
                            ? tr("调用子流程「%1」").arg(found->name)
                            : tr("调用子流程「%1」(%2)").arg(found->name, argLog.join(QStringLiteral(", "))));
        Frame child;
        child.flow = &*found;
        child.callStep = &step;
        child.blocks = {Block{&found->steps, 0}};
        enterScope(child, *found, resolvedArgs);
        m_stack.append(std::move(child));
        return;
    }
    case Step::Type::Transfer: {
        if (prepareFiles(step))
            return;
        // 限定了文件夹、写了通配符或取最新：这里先找好，按文件编号交给主窗口
        QString key = expand(step.file);
        FileStore::Match by = step.fileBy;
        if (step.fileScoped || step.fileNewest || FileStore::isWildcard(key)) {
            QString error;
            const int index = resolveFile(step, &error);
            if (index < 0) {
                failFileStep(step, tr("传输文件失败：%1").arg(error));
                return;
            }
            emit logMessage(tr("找到文件「%1」").arg(m_files->at(index).name));
            key = m_files->at(index).id;
            by = FileStore::Match::Any;
        }
        // 先标成"在等传输"再发信号：主窗口可能当场就失败(没连接、文件不在了)并马上调 transferFinished
        m_waitStep = &step;
        m_waiting = Waiting::Transfer;
        m_waitClock.start();
        m_waitLimitMs = 0;
        emit transferRequested(key, step.ownTransferOptions,
                               step.ownTransferOptions ? step.transferOptions.toJson() : QJsonObject(), by);
        return;
    }
    }
}

void FlowRunner::startWaitAttempt()
{
    const Step &step = *m_waitStep;
    const int attempts = step.retries + 1;
    emit logMessage(attempts > 1 ? tr("等待 %1(%2 ms，第 %3/%4 次)")
                                       .arg(describeWait(step))
                                       .arg(step.timeoutMs)
                                       .arg(m_attempt)
                                       .arg(attempts)
                                 : tr("等待 %1(%2 ms)").arg(describeWait(step)).arg(step.timeoutMs));
    m_byteBuffer.clear();  // 按字节等：只看这一次等待开始以后收到的
    m_waiting = Waiting::Line;
    m_waitClock.start();
    m_waitLimitMs = step.timeoutMs;
    m_timer->start(step.timeoutMs);
}

void FlowRunner::feedLine(const QString &line)
{
    QElapsedTimer clock;
    clock.start();
    const auto report = qScopeGuard([this, &clock] {
        PerfMonitor::add(PerfMonitor::Kind::Flow, m_stack.isEmpty() ? QString() : m_stack.first().flow->name,
                         clock.nsecsElapsed());
    });
    if (m_advancing) {
        m_pendingLines.append(line);
        return;
    }
    if (m_waiting != Waiting::Line || !m_waitStep->hasLineCheck() || !m_waitStep->bytes.isEmpty())
        return;  // 没在等，或者等的只是通道数值(按帧判断，见 feedFrames)、字节(见 feedBytes)：这一行跟流程无关

    bool matched = false;
    int index = 0;
    QString exprError;
    if (!evaluateWait(*m_waitStep, line, &matched, &index, &exprError)) {
        m_timer->stop();
        m_waiting = Waiting::None;
        finishFrame(Result::Failed, tr("等待条件表达式出错：%1").arg(exprError));
        advance();
        return;
    }
    if (!matched)
        return;

    m_lastLine = line;
    waitMatched(line, waitValue(*m_waitStep, line, index));
}

void FlowRunner::feedFrames(qint64 firstFrame, int count)
{
    if (m_advancing || m_waiting != Waiting::Line || !m_waitStep->bytes.isEmpty() || !m_waitStep->expression.isEmpty()
        || !m_waitStep->hasChannelCheck() || !m_channelReader)
        return;
    QElapsedTimer clock;
    clock.start();
    const auto report = qScopeGuard([this, &clock] {
        PerfMonitor::add(PerfMonitor::Kind::Flow, m_stack.isEmpty() ? QString() : m_stack.first().flow->name,
                         clock.nsecsElapsed());
    });
    for (qint64 frame = firstFrame; frame < firstFrame + count; ++frame) {
        int index = 0;
        if (!checkAll(*m_waitStep, nullptr, frame, &index))
            continue;
        // 按帧满足的一定是通道条件(看一行的条件这时都不满足)
        const Check which = m_waitStep->checks()[size_t(index)];
        const QString channel = expand(which.extract.channel);
        const std::optional<double> number = m_channelReader(channel, frame);
        const QString value = number ? channelValueText(*number) : QString();
        waitMatched(tr("%1 = %2").arg(channel, value), value);
        return;  // 已经往下走了：后面的帧不归这个等待步骤管
    }
}

bool FlowRunner::tryConsumeBytes(const QByteArray &data)
{
    if (m_waiting != Waiting::Line || !m_waitStep || m_waitStep->bytes.isEmpty())
        return false;
    m_byteBuffer += data;
    const BytePattern::Match match = m_bytePattern.find(m_byteBuffer);
    if (!match.found()) {
        // 没等到：只留最后几个字节(可能是一帧的开头，后面的还没来)，前面的不可能再对上了
        const qsizetype keep = qMax(0, m_bytePattern.maxLength() - 1);
        if (m_byteBuffer.size() > keep)
            m_byteBuffer.remove(0, m_byteBuffer.size() - keep);
        return false;
    }
    const QByteArray matched = m_byteBuffer.mid(match.start, match.length);
    // 后面剩下的：如果接着又是按字节等，由 advance 外层循环继续消费，不递归调用
    m_pendingBytes = m_byteBuffer.mid(match.start + match.length);
    const auto captured = m_bytePattern.captures(match, m_byteBuffer);
    m_byteBuffer.clear();
    const QString shown = QString::fromLatin1(matched.toHex(' ').toUpper());
    m_lastLine = shown;  // 后面的「判断」拿它比(比如 == "79")
    for (const auto &[name, value] : captured) {
        assign(name, value);
        emit logMessage(tr("变量 %1 = %2").arg(name, value));
    }
    m_timer->stop();
    m_waiting = Waiting::None;
    emit logMessage(tr("等到：%1").arg(shown));
    if (!m_waitStep->saveAs.isEmpty()) {
        assign(m_waitStep->saveAs, shown);
        emit logMessage(tr("变量 %1 = %2").arg(m_waitStep->saveAs, shown));
    }
    return true;
}

void FlowRunner::feedBytes(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    if (m_advancing) {
        m_pendingBytes += data;
        return;
    }
    if (tryConsumeBytes(data))
        advance();
}

void FlowRunner::waitMatched(const QString &shown, const QString &value)
{
    m_timer->stop();
    m_waiting = Waiting::None;
    emit logMessage(tr("等到：%1").arg(shown));
    if (!m_waitStep->saveAs.isEmpty()) {
        assign(m_waitStep->saveAs, value);
        emit logMessage(tr("变量 %1 = %2").arg(m_waitStep->saveAs, value));
    }
    advance();
}

void FlowRunner::transferFinished(bool success, const QString &message)
{
    if (m_waiting != Waiting::Transfer)
        return;
    m_waiting = Waiting::None;
    if (!success) {
        if (m_waitStep->continueOnFail)
            emit logMessage(tr("传输没成功(%1)，按配置继续往下").arg(message));
        else
            finishFrame(Result::Failed, tr("传输文件失败：%1").arg(message));
    }
    advance();  // 当场失败时正在 advance 里面，这次调用直接返回，外层的循环接着走
}

void FlowRunner::notifyAnswered(bool proceed)
{
    if (m_waiting != Waiting::User)
        return;
    m_waiting = Waiting::None;
    if (!proceed) {
        stop();  // 用户点了「停止流程」：跟手动停止一样，按取消结束
        return;
    }
    advance();
}

void FlowRunner::startExternal(const Step &step)
{
    m_externalStep = &step;
    m_waiting = Waiting::External;  // 先标成在等：程序起不来时信号可能当场就来
    m_waitClock.start();
    m_waitLimitMs = step.timeoutMs;
    if (step.type == Step::Type::Run) {
#if QT_CONFIG(process)
        const QString program = expand(step.program);
        QStringList arguments;
        for (const QString &argument : step.arguments)
            arguments.append(expand(argument));
        emit logMessage(tr("运行：%1").arg(QStringList(QStringList{program} + arguments).join(QLatin1Char(' '))));
        m_process = new QProcess(this);
        m_process->setProcessChannelMode(QProcess::MergedChannels);  // 输出和出错信息合在一起
        connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
            const QString output = QString::fromLocal8Bit(m_process->readAll());
            if (status == QProcess::CrashExit)
                externalFinished(false, code, output, tr("程序崩溃退出了"));
            else
                externalFinished(code == 0, code, output, tr("程序退出码是 %1(不是 0 算失败)").arg(code));
        });
        connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                externalFinished(false, -1, QString(), tr("程序起不来：%1(路径对不对？)").arg(m_process->errorString()));
        });
        if (step.timeoutMs > 0)
            m_timer->start(step.timeoutMs);
        m_process->start(program, arguments);
#else
        externalFinished(false, -1, QString(), tr("这个版本(网页版)不能运行程序"));
#endif
        return;
    }

    if (!m_network)
        m_network = new QNetworkAccessManager(this);
    const QString url = expand(step.url);
    QNetworkRequest request{QUrl(url)};
    for (const auto &[name, value] : step.headers)
        request.setRawHeader(name.toUtf8(), expand(value).toUtf8());
    const QByteArray body = expand(step.body).toUtf8();
    if (!body.isEmpty() && !request.hasRawHeader("Content-Type"))
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    emit logMessage(tr("HTTP %1 %2").arg(step.method, url));
    if (step.timeoutMs > 0)
        m_timer->start(step.timeoutMs);
    m_reply = m_network->sendCustomRequest(request, step.method.toLatin1(), body);
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString response = QString::fromUtf8(m_reply->readAll());
        if (m_reply->error() != QNetworkReply::NoError && status == 0)
            externalFinished(false, 0, response, tr("请求没成功：%1").arg(m_reply->errorString()));
        else
            externalFinished(m_reply->error() == QNetworkReply::NoError && status >= 200 && status < 400,
                             status, response, tr("服务器回了 %1").arg(status));
    });
}

void FlowRunner::cancelExternal()
{
    cancelChecksum();
    cancelPreparation();
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(1000);
        m_process->deleteLater();
        m_process = nullptr;
    }
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
}

void FlowRunner::startChecksum(const Step &step)
{
    const Checksum::Settings &settings = step.checksum;
    Checksum::CrcSpec spec = settings.effectiveSpec();
    QString model = settings.preset.isEmpty() ? tr("自定义 CRC") : settings.preset;
    if (model.contains(QLatin1String("${"))) {
        // 模型写的是变量：运行时按变量的值找预设
        const QString name = expand(model).trimmed();
        if (!Checksum::findPreset(name, &spec)) {
            checksumFinished(step, false, 0, 0, QString(),
                             name.isEmpty() ? tr("校验模型「%1」的值为空").arg(model)
                                            : tr("不认识的校验模型「%1」(来自 %2)").arg(name, model));
            return;
        }
        model = Checksum::presetName(spec).isEmpty() ? name : Checksum::presetName(spec);
    }
    m_checksumSpec = spec;

    // 十六进制字节、文本：数据就在手边，当场算完
    if (step.checksumSource == Step::ChecksumSource::Hex || step.checksumSource == Step::ChecksumSource::Text) {
        const QString text = expand(step.checksumInput);
        QByteArray data;
        QString error;
        if (step.checksumSource == Step::ChecksumSource::Text) {
            data = text.toUtf8();
        } else if (!Checksum::parseHexBytes(text, &data, &error)) {
            checksumFinished(step, false, 0, 0, QString(), tr("十六进制字节「%1」无法解析：%2").arg(text, error));
            return;
        }
        Checksum::Result result;
        const bool ok = Checksum::computeData(data, spec, settings.range, &result, &error);
        checksumFinished(step, ok, result.value, result.bytes, tr("%1 字节数据").arg(data.size()), error);
        return;
    }

    // 文件：先找到电脑上的路径，再放到后台线程分块读
    QString path;
    QString what;
    if (step.checksumSource == Step::ChecksumSource::Path) {
        path = expand(step.checksumInput);
        what = QFileInfo(path).fileName();
    } else {
        QString error;
        const int index = resolveFile(step, &error);
        if (index < 0) {
            checksumFinished(step, false, 0, 0, QString(), error);
            return;
        }
        const FileEntry &entry = m_files->at(index);
        path = entry.path;
        what = entry.name;
        if (!entry.remote.isEmpty() && !QFileInfo::exists(path)) {
            checksumFinished(step, false, 0, 0, QString(),
                             tr("「%1」是在线文件，本机还没有副本，请先在文件区「保存到本机」或开启「自动下载」").arg(entry.name));
            return;
        }
    }
    emit logMessage(tr("计算校验(%1)：%2").arg(model, QDir::toNativeSeparators(path)));
    if (!m_checksumPool) {
        m_checksumPool = new QThreadPool(this);
        m_checksumPool->setMaxThreadCount(1);
    }
    m_currentStep = &step;
    m_waiting = Waiting::Checksum;
    m_waitClock.start();
    m_waitLimitMs = 0;
    auto cancel = std::make_shared<std::atomic_bool>(false);
    m_checksumCancel = cancel;
    const quint64 generation = ++m_checksumGeneration;
    const Step *stepPtr = &step;
    m_checksumPool->start([this, path, spec, range = settings.range, cancel, generation, stepPtr, what] {
        Checksum::Result result;
        QString error;
        const bool ok = Checksum::computeFile(path, spec, range, &result, &error,
                                              [cancel](qint64, qint64) { return !cancel->load(); });
        QMetaObject::invokeMethod(this, [=] {
            if (generation != m_checksumGeneration || m_waiting != Waiting::Checksum)
                return;  // 已经停止或者换了一次运行
            m_waiting = Waiting::None;
            m_checksumCancel.reset();
            checksumFinished(*stepPtr, ok, result.value, result.bytes, what, error);
            advance();
        }, Qt::QueuedConnection);
    });
}

bool FlowRunner::listFolder(const Step &step, QList<FolderItem> *items, QString *error) const
{
    // 文件名通配符：*.bin;*.hex，不分大小写
    QList<QRegularExpression> filters;
    for (const QString &pattern : expand(step.forEachFilter).split(QRegularExpression(QStringLiteral("[;,\\s]+")), Qt::SkipEmptyParts))
        filters.append(QRegularExpression(QRegularExpression::wildcardToRegularExpression(pattern),
                                          QRegularExpression::CaseInsensitiveOption));
    const auto accepted = [&filters](const QString &fileName) {
        return filters.isEmpty() || std::any_of(filters.cbegin(), filters.cend(), [&](const QRegularExpression &re) {
                   return re.match(fileName).hasMatch();
               });
    };
    const QString folder = expand(step.forEachFolder).trimmed();

    if (step.forEachDisk) {
        const QFileInfo info(folder);
        if (!info.isDir()) {
            *error = tr("电脑上找不到文件夹「%1」").arg(QDir::toNativeSeparators(folder));
            return false;
        }
        QDirIterator it(folder, QDir::Files | QDir::Readable,
                        step.forEachRecursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
        while (it.hasNext() && items->size() < kMaxForEachFiles) {
            const QFileInfo file(it.next());
            if (accepted(file.fileName()))
                items->append({file.absoluteFilePath(), file.fileName(), file.absoluteFilePath(), file.size(),
                               file.lastModified()});
        }
    } else {
        if (!m_files) {
            *error = tr("文件区不可用，无法遍历文件夹「%1」").arg(folder);
            return false;
        }
        const QString normalized = folder.endsWith(QLatin1Char('/')) ? folder.chopped(1) : folder;
        if (!normalized.isEmpty() && !m_files->folders().contains(normalized)) {
            *error = tr("文件区中没有文件夹「%1」").arg(normalized);
            return false;
        }
        for (int i = 0; i < m_files->count() && items->size() < kMaxForEachFiles; ++i) {
            const FileEntry &entry = m_files->at(i);
            const bool inside = entry.folder == normalized
                                || (step.forEachRecursive && !normalized.isEmpty()
                                    && entry.folder.startsWith(normalized + QLatin1Char('/')));
            if (!inside || !accepted(entry.fileName().isEmpty() ? entry.name : entry.fileName()))
                continue;
            const QFileInfo file(entry.path);
            const bool exists = !entry.path.isEmpty() && file.isFile();
            items->append({entry.id, entry.name, entry.path, exists ? file.size() : -1,
                           exists ? file.lastModified() : QDateTime()});
        }
    }
    // 默认按名称自然顺序(第2段在第10段前面)，同名按路径；也可以按修改时间(没有本机副本的算最旧)
    const auto byName = [](const FolderItem &a, const FolderItem &b) {
        const int c = FileStore::naturalCompare(a.name, b.name);
        return c != 0 ? c < 0 : FileStore::naturalCompare(a.path, b.path) < 0;
    };
    const QString sort = step.forEachSort;
    std::stable_sort(items->begin(), items->end(), [&](const FolderItem &a, const FolderItem &b) {
        if (sort == QLatin1String("name_desc"))
            return byName(b, a);
        if (sort == QLatin1String("oldest") || sort == QLatin1String("newest")) {
            const qint64 ta = a.modified.isValid() ? a.modified.toMSecsSinceEpoch() : std::numeric_limits<qint64>::min();
            const qint64 tb = b.modified.isValid() ? b.modified.toMSecsSinceEpoch() : std::numeric_limits<qint64>::min();
            if (ta != tb)
                return sort == QLatin1String("oldest") ? ta < tb : ta > tb;
        }
        return byName(a, b);
    });
    return true;
}

void FlowRunner::assignFolderItem(const Step &step, const FolderItem &item, int index)
{
    const QStringList names = step.forEachVariables();
    assign(names.at(0), item.key);
    assign(names.at(1), item.name);
    assign(names.at(2), item.path);
    assign(names.at(3), item.size >= 0 ? QString::number(item.size) : QString());
    assign(names.at(4), QString::number(index));
    const QString fileName = QFileInfo(item.path.isEmpty() ? item.name : item.path).fileName();
    assign(names.at(5), QFileInfo(fileName).suffix());
    assign(names.at(6), item.modified.isValid() ? item.modified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QString());
}

int FlowRunner::resolveFile(const Step &step, QString *error) const
{
    const QString key = expand(step.file).trimmed();
    if (!m_files) {
        *error = tr("文件区不可用，无法查找「%1」").arg(key);
        return -1;
    }
    const FileStore::Scope scope = step.fileScope(expand(step.fileFolder));
    if (scope.scoped && !scope.folder.isEmpty() && !m_files->folders().contains(scope.folder)) {
        *error = tr("文件区中没有文件夹「%1」").arg(scope.folder);
        return -1;
    }
    return m_files->find(key, step.fileBy, scope, error);
}

bool FlowRunner::prepareFiles(const Step &step)
{
    if (m_preparedStep == &step) {  // 刚准备好、重新执行这一步
        m_preparedStep = nullptr;
        return false;
    }
    if (!m_files)
        return false;
    // 1. 刷新：关联本机目录当场同步；在线文件夹在后台读(连同子文件夹时逐层读)
    if (step.fileRefresh) {
        const QString raw = step.forEach ? step.forEachFolder : (step.fileScoped ? step.fileFolder : QString());
        QString folder = expand(raw).trimmed();
        while (folder.endsWith(QLatin1Char('/')))
            folder.chop(1);
        const bool recursive = step.forEach ? step.forEachRecursive : step.fileSubfolders;
        if (!folder.isEmpty() && m_files->isLinkedFolder(folder)) {
            const FileStore::LocalSyncResult r = m_files->syncLinkedFolder(folder);
            if (!r.error.isEmpty())
                emit logMessage(tr("刷新文件夹「%1」失败：%2").arg(folder, r.error), QStringLiteral("warning"));
            else
                emit logMessage(tr("已刷新文件夹「%1」(新增 %2 个，移除 %3 个)").arg(folder).arg(r.added).arg(r.removed));
        } else if (!folder.isEmpty() && m_files->isOnlineFolder(folder)) {
            if (!m_ops) {
                emit logMessage(tr("无法刷新在线文件夹「%1」：在线位置不可用").arg(folder), QStringLiteral("warning"));
            } else {
                QStringList queue{folder};
                if (recursive) {
                    for (const QString &f : m_files->folders())
                        if (f.startsWith(folder + QLatin1Char('/')) && !m_files->folderRemote(f).isEmpty())
                            queue.append(f);
                }
                m_waiting = Waiting::Prepare;
                m_waitClock.start();
                m_waitLimitMs = 0;
                ++m_prepareGeneration;
                refreshNextFolder(step, queue, 0);
                return true;
            }
        }
    }
    // 2. 下载没有本机副本的在线文件
    return startDownload(step);
}

void FlowRunner::refreshNextFolder(const Step &step, QStringList queue, int visited)
{
    constexpr int kMaxFolders = 200;
    if (queue.isEmpty() || visited >= kMaxFolders) {
        if (!startDownload(step))
            preparationDone(step, QString());
        return;
    }
    const QString folder = queue.takeFirst();
    const RemoteRef ref = RemoteRef::parse(m_files->folderRemote(folder));
    if (!ref.isValid()) {
        refreshNextFolder(step, queue, visited);
        return;
    }
    QString error;
    RemoteFolderSync *sync = RemoteFolderSync::create(m_ops->connections(), ref, m_files, folder, this, &error, true);
    if (!sync) {
        preparationDone(step, tr("刷新在线文件夹「%1」失败：%2").arg(folder, error));
        return;
    }
    emit logMessage(tr("正在刷新在线文件夹「%1」…").arg(folder));
    m_prepareSync = sync;
    const quint64 generation = m_prepareGeneration;
    const bool recursive = step.forEach ? step.forEachRecursive : step.fileSubfolders;
    connect(sync, &RemoteFolderSync::done, this,
            [this, &step, queue, visited, folder, generation, recursive](int added, const QString &error, bool) mutable {
        if (generation != m_prepareGeneration || m_waiting != Waiting::Prepare)
            return;
        m_prepareSync = nullptr;
        if (!error.isEmpty()) {
            preparationDone(step, tr("刷新在线文件夹「%1」失败：%2").arg(folder, error));
            return;
        }
        if (added > 0)
            emit logMessage(tr("在线文件夹「%1」新增 %2 个文件").arg(folder).arg(added));
        if (recursive) {  // 刚读出来的子文件夹也读一遍
            for (const QString &f : m_files->folders())
                if (FileStore::folderParent(f) == folder && !m_files->folderRemote(f).isEmpty() && !queue.contains(f))
                    queue.append(f);
        }
        refreshNextFolder(step, queue, visited + 1);
    });
    sync->start();
}

bool FlowRunner::startDownload(const Step &step)
{
    if (!step.fileDownload || !m_ops || step.type == Step::Type::Repeat)
        return false;
    QString error;
    const int index = resolveFile(step, &error);
    if (index < 0)
        return false;  // 找不到留给步骤本身报错
    const FileEntry &entry = m_files->at(index);
    if (entry.remote.isEmpty() || QFileInfo(entry.path).isFile())
        return false;
    emit logMessage(tr("正在下载在线文件「%1」…").arg(entry.name));
    if (m_waiting != Waiting::Prepare) {
        m_waiting = Waiting::Prepare;
        m_waitClock.start();
        m_waitLimitMs = 0;
        ++m_prepareGeneration;
    }
    const quint64 generation = m_prepareGeneration;
    const QString name = entry.name;
    m_ops->download(entry.id, [this, &step, generation, name](const QString &error) {
        if (generation != m_prepareGeneration || m_waiting != Waiting::Prepare)
            return;
        preparationDone(step, error.isEmpty() ? QString() : tr("下载在线文件「%1」失败：%2").arg(name, error));
    });
    return true;
}

void FlowRunner::preparationDone(const Step &step, const QString &error)
{
    m_waiting = Waiting::None;
    m_prepareSync = nullptr;
    if (!error.isEmpty()) {
        failFileStep(step, error);
    } else {
        m_preparedStep = &step;
        execute(step);
    }
    advance();
}

void FlowRunner::failFileStep(const Step &step, const QString &error)
{
    if (step.continueOnFail)
        emit logMessage(tr("%1，按配置继续往下").arg(error), QStringLiteral("warning"));
    else
        finishFrame(Result::Failed, error);
}

void FlowRunner::cancelPreparation()
{
    ++m_prepareGeneration;
    m_preparedStep = nullptr;
    if (m_prepareSync) {
        m_prepareSync->cancel();
        m_prepareSync = nullptr;
    }
}

bool FlowRunner::runFileStep(const Step &step, QString *error)
{
    const QString key = expand(step.file).trimmed();
    if (!m_files) {
        *error = tr("文件区不可用，无法处理「%1」").arg(key);
        return false;
    }
    QString findError;
    int index = resolveFile(step, &findError);
    if (index < 0 && !step.fileScoped) {
        // 也认本机路径(遍历电脑上文件夹时 ${F} 是路径)：文件区里登记了这个路径就算它
        const QString wanted = QFileInfo(key).absoluteFilePath();
        for (int i = 0; i < m_files->count() && index < 0; ++i) {
            if (!m_files->at(i).path.isEmpty() && QFileInfo(m_files->at(i).path).absoluteFilePath() == wanted)
                index = i;
        }
    }
    if (index < 0) {
        *error = QFileInfo(key).isAbsolute() ? tr("「%1」不在文件区中，请先将其添加到文件区").arg(QDir::toNativeSeparators(key))
                                             : tr("文件操作失败：%1").arg(findError);
        return false;
    }
    FileEntry entry = m_files->at(index);
    const QStringList before = entry.tags;
    QStringList tags;
    QStringList removeList;
    for (const QString &tag : step.tagsRemove)
        removeList.append(expand(tag).trimmed());
    const QString prefix = expand(step.tagRemovePrefix).trimmed();
    for (const QString &tag : std::as_const(entry.tags)) {
        if (removeList.contains(tag))
            continue;
        if (!prefix.isEmpty() && tag.startsWith(prefix, Qt::CaseInsensitive))
            continue;
        tags.append(tag);
    }
    // 先把要加的标签都查一遍冲突，报错时文件区一点不改
    QStringList adding;
    QList<int> owners;
    for (const QString &raw : step.tagsAdd) {
        const QString tag = expand(raw).trimmed();
        if (tag.isEmpty() || tags.contains(tag) || adding.contains(tag))
            continue;
        const int owner = m_files->tagOwner(tag, entry.id);
        if (owner >= 0) {
            if (step.tagConflict == Step::TagConflict::Fail) {
                *error = tr("标签「%1」已在文件「%2」上(同一标签只能标在一个文件上)").arg(tag, m_files->at(owner).name);
                return false;
            }
            if (step.tagConflict == Step::TagConflict::Skip) {
                emit logMessage(tr("标签「%1」已在文件「%2」上，跳过").arg(tag, m_files->at(owner).name),
                                QStringLiteral("warning"));
                continue;
            }
        }
        adding.append(tag);
        owners.append(owner);
    }
    for (int i = 0; i < adding.size(); ++i) {
        if (owners.at(i) < 0)
            continue;
        FileEntry other = m_files->at(owners.at(i));
        other.tags.removeAll(adding.at(i));
        m_files->update(owners.at(i), other);
        emit logMessage(tr("标签「%1」从文件「%2」转移过来").arg(adding.at(i), other.name));
    }
    tags.append(adding);
    if (tags == before) {
        emit logMessage(tr("文件「%1」的标签无需改动(%2)").arg(entry.name, tags.join(QStringLiteral(", "))));
        return true;
    }
    entry.tags = tags;
    m_files->update(index, entry);
    emit logMessage(tr("文件「%1」的标签：%2").arg(entry.name, tags.isEmpty() ? tr("(无)") : tags.join(QStringLiteral(", "))));
    return true;
}

void FlowRunner::cancelChecksum()
{
    if (m_checksumCancel)
        m_checksumCancel->store(true);
    m_checksumCancel.reset();
    ++m_checksumGeneration;
}

// 算完：存变量、核对期望值，出错 / 不符按 onFail 处理。调用方负责接着 advance
void FlowRunner::checksumFinished(const Step &step, bool ok, quint64 value, qint64 bytes, const QString &what,
                                  const QString &error)
{
    const auto failed = [&](const QString &message) {
        if (step.continueOnFail)
            emit logMessage(tr("%1，按配置继续往下").arg(message), QStringLiteral("warning"));
        else
            finishFrame(Result::Failed, message);
    };
    if (!ok) {
        failed(tr("计算校验失败：%1").arg(error));
        return;
    }
    const Checksum::CrcSpec spec = m_checksumSpec;
    const QString text = Checksum::format(value, spec, step.checksum.output);
    emit logMessage(tr("校验值：%1(%2，%3 字节参与计算)").arg(text, what).arg(bytes));
    if (!step.saveAs.isEmpty())
        assign(step.saveAs, text);
    if (!step.sizeAs.isEmpty())
        assign(step.sizeAs, QString::number(bytes));
    if (step.expect.isEmpty())
        return;
    const QString expectText = expand(step.expect).trimmed();
    quint64 expected = 0;
    if (!Checksum::parseValue(expectText, spec, step.checksum.output, &expected)) {
        failed(tr("期望值「%1」无法按当前输出格式解析").arg(expectText));
        return;
    }
    if (expected != (value & spec.mask())) {
        failed(tr("校验值不符：计算得 %1，期望 %2").arg(text, Checksum::format(expected, spec, step.checksum.output)));
        return;
    }
    emit logMessage(tr("校验值与期望值一致"), QStringLiteral("success"));
}

void FlowRunner::externalFinished(bool ok, int code, const QString &output, const QString &error)
{
    if (m_waiting != Waiting::External || !m_externalStep)
        return;
    m_timer->stop();
    m_waiting = Waiting::None;
    const Step &step = *m_externalStep;
    m_externalStep = nullptr;
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    const QString trimmed = output.trimmed();
    if (!trimmed.isEmpty()) {
        // 输出可能很长：日志里只写开头几行
        QStringList lines = trimmed.split(QLatin1Char('\n'));
        const bool cut = lines.size() > 5;
        lines = lines.mid(0, 5);
        emit logMessage(tr("输出：%1%2").arg(lines.join(QStringLiteral(" ⏎ ")), cut ? tr(" …") : QString()));
    }
    if (!step.saveAs.isEmpty())
        assign(step.saveAs, trimmed);
    if (!step.codeAs.isEmpty())
        assign(step.codeAs, QString::number(code));
    if (!ok) {
        if (step.continueOnFail)
            emit logMessage(tr("%1，按配置继续往下").arg(error), QStringLiteral("warning"));
        else
            finishFrame(Result::Failed, error);
    }
    advance();
}

void FlowRunner::onTimer()
{
    if (m_waiting == Waiting::External) {
        const int limit = m_waitLimitMs;
        cancelExternal();
        externalFinished(false, -1, QString(), tr("超过 %1 秒仍未完成，已停止").arg(double(limit) / 1000.0));
        return;
    }
    if (m_waiting == Waiting::Delay) {
        m_waiting = Waiting::None;
        advance();
        return;
    }
    if (m_waiting != Waiting::Line)
        return;

    const Step &step = *m_waitStep;
    const QString what = describeWait(step);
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
    if (!step.gotoTarget.isEmpty()) {
        emit logMessage(tr("没等到 %1，跳到「%2」").arg(what, step.gotoTarget));
        if (!jumpTo(step.gotoTarget))
            abort(tr("找不到要跳到的步骤「%1」").arg(step.gotoTarget));
    } else if (step.continueOnTimeout) {
        emit logMessage(tr("没等到 %1，继续往下").arg(what));
    } else {
        finishFrame(Result::Timeout, tr("等待超时：%1").arg(what));
    }
    advance();
}

// 当前这一层流程结束。最外层结束就是整个运行结束；
// 子流程结束就回到调用它的地方，失败的话看 call 步骤要不要一起失败
void FlowRunner::finishFrame(Result resultIn, const QString &messageIn, const QString &returnValueIn)
{
    Result result = resultIn;
    QString message = messageIn;
    QString returnValue = returnValueIn;
    Frame &current = m_stack.last();
    if (current.inCleanup) {
        // 收尾结束(走完、return、或者收尾里出错)：这一层按进入收尾时的结果结束
        if (result == Result::Success)
            emit logMessage(tr("流程「%1」的收尾步骤执行完毕").arg(current.flow->name));
        else
            emit logMessage(tr("流程「%1」的收尾步骤未能完成：%2")
                                .arg(current.flow->name, message.isEmpty() ? resultText(result) : message),
                            QStringLiteral("error"));
        result = current.cleanupResult;
        message = current.cleanupMessage;
        returnValue.clear();
        current.inCleanup = false;
    } else if (result != Result::Success && !current.cleanupStarted && !current.flow->cleanup.empty()) {
        beginCleanup(current, result, message);
        return;  // 收尾走完再来这里结束这一层
    }
    const Frame done = m_stack.takeLast();
    // 恢复被当前流程参数 / 局部变量覆盖的外层变量
    for (qsizetype i = done.savedVars.size() - 1; i >= 0; --i) {
        const SavedVar &saved = done.savedVars.at(i);
        if (saved.existed)
            m_vars.insert(saved.name, saved.value);
        else
            m_vars.remove(saved.name);
    }
    m_currentStep = nullptr;
    emit logMessage(message.isEmpty() ? tr("流程「%1」%2").arg(done.flow->name, resultText(result))
                                      : tr("流程「%1」%2：%3").arg(done.flow->name, resultText(result), message),
                    result == Result::Success ? QStringLiteral("success") : QStringLiteral("error"));

    if (m_stack.isEmpty()) {
        m_timer->stop();
        m_waiting = Waiting::None;
        m_waitStep = nullptr;
        m_pendingLines.clear();
        m_pendingBytes.clear();
        m_byteBuffer.clear();
        cancelExternal();
        m_externalStep = nullptr;
        if ((result == Result::Failed || result == Result::Timeout) && !done.cleanupStarted)
            noteFailure(done);  // 执行过收尾的在进入收尾时记过了
        m_aborting = false;
        emit finished(result, message);
        emit runningChanged(false);
        return;
    }

    if (result == Result::Success) {
        // 只接收 return 写的返回值；没写返回值(或没有 return)时调用方的变量保持原值，
        // 不拿 return 的提示文字充当返回值
        if (done.callStep && !done.callStep->saveAs.isEmpty() && !returnValue.isEmpty()) {
            assign(done.callStep->saveAs, returnValue);
            emit logMessage(tr("变量 %1 = %2").arg(done.callStep->saveAs, returnValue));
        }
        return;  // 回到上一层，接着执行 call 后面的步骤
    }
    if (result != Result::Cancelled && !m_aborting && done.callStep && done.callStep->continueOnFail) {
        emit logMessage(tr("子流程没成功，按配置继续往下"));
        return;
    }
    finishFrame(result, message);  // 上一层也跟着结束，一直传到最外层或者允许继续的那一层
}

void FlowRunner::enterScope(Frame &frame, const Flow &flow, const QHash<QString, QString> &args)
{
    auto bind = [&](const QString &name, const QString &value) {
        const bool existed = m_vars.contains(name);
        frame.savedVars.append(SavedVar{name, existed, existed ? m_vars.value(name) : QString()});
        frame.scopedNames.insert(name);
        m_vars.insert(name, value);
    };
    for (const auto &[pName, def] : flow.params) {
        const QString val = args.contains(pName) ? args.value(pName) : expand(def);
        bind(pName, val);
    }
    for (const auto &[lName, init] : flow.locals) {
        bind(lName, expand(init));
    }
}

bool FlowRunner::isScoped(const QString &name) const
{
    for (const Frame &frame : m_stack) {
        if (frame.scopedNames.contains(name))
            return true;
    }
    return false;
}

FlowRunner::~FlowRunner()
{
    cancelExternal();
    if (m_checksumPool)
        m_checksumPool->waitForDone();  // 后台线程算完回调会用到 this：先等它停下
}

void FlowRunner::assign(const QString &name, const QString &value)
{
    m_vars.insert(name, value);
    if (!m_kept.contains(name) || isScoped(name))
        return;
    m_globals.insert(name, value);  // 下次运行从这个值开始
    emit keptVariableChanged(name, value);
}

void FlowRunner::setSharedValue(const QString &name, const QString &value)
{
    if (!m_kept.contains(name)) return;
    m_globals.insert(name, value);
    if (!isScoped(name)) {
        m_vars.insert(name, value);
        return;
    }
    // 正被某层流程的同名参数 / 局部变量遮住：改最外层那份快照(就是共享变量本身)，
    // 那层流程结束、恢复外层变量时用上新值，不会退回到进入前的旧值
    for (Frame &frame : m_stack) {
        for (SavedVar &saved : frame.savedVars) {
            if (saved.name == name) {
                saved.existed = true;
                saved.value = value;
                return;
            }
        }
    }
}

namespace {
// 变量的值像数就当数(算 N + 1 时是加法，不是拼字符串)，不然当文字
QJSValue variableValue(const QString &text)
{
    bool ok = false;
    const double number = text.trimmed().toDouble(&ok);
    if (ok && !text.trimmed().isEmpty())
        return QJSValue(number);
    return QJSValue(text);
}

// 算出来的结果写成文字存进变量：整数不带 .0，小数最多 15 位有效数字
QString calcResultText(const QJSValue &value)
{
    if (value.isUndefined() || value.isNull())
        return QString();
    if (value.isBool())
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isNumber()) {
        const double number = value.toNumber();
        if (std::isfinite(number) && number == std::floor(number) && std::abs(number) < 1e15)
            return QString::number(qint64(number));
        return QString::number(number, 'g', 15);
    }
    return value.toString();
}
} // namespace

double CalcChannels::value(const QString &name) const
{
    const std::optional<double> number = reader ? reader(name, -1) : std::nullopt;
    return number ? *number : std::numeric_limits<double>::quiet_NaN();
}

void FlowRunner::ensureCalcEngine()
{
    if (!m_calcEngine) {
        m_calcEngine = std::make_unique<QJSEngine>();
        m_watchdog = std::make_unique<ScriptWatchdog>();
        m_calcChannels = new CalcChannels(m_calcEngine.get());
        m_calcEngine->globalObject().setProperty(QStringLiteral("__channels"), m_calcEngine->newQObject(m_calcChannels));
        m_calcEngine->evaluate(QStringLiteral("function ch(name) { return __channels.value(String(name)); }\n"
                                              "var __logs = [];\n"
                                              "function log() { __logs.push(Array.prototype.map.call(arguments, String).join(' ')); }"));
    }
    m_calcChannels->reader = m_channelReader;
}

bool FlowRunner::runScript(const Step &step, QString *error)
{
    ensureCalcEngine();
    QJSEngine &engine = *m_calcEngine;
    QJSValue global = engine.globalObject();
    // vars：运行中的变量，像数的当数；跑完跟原来的比，改了的写回去("007" 没动过就还是 "007"，不会变成 7)
    QJSValue vars = engine.newObject();
    QHash<QString, QJSValue> before;
    for (auto it = m_vars.cbegin(); it != m_vars.cend(); ++it) {
        const QJSValue value = variableValue(it.value());
        vars.setProperty(it.key(), value);
        before.insert(it.key(), value);
    }
    global.setProperty(QStringLiteral("vars"), vars);
    global.setProperty(QStringLiteral("line"), m_lastLine);
    global.setProperty(QStringLiteral("__logs"), engine.newArray());

    QString message;
    QJSValue value;
    // 包进函数里跑：代码里可以直接 return
    const QString wrapped = QStringLiteral("(function () {\n%1\n})()").arg(step.code);
    m_watchdog->execute(&engine, [&] {
        value = engine.evaluate(wrapped);
        if (value.isError())
            message = scriptErrorText(value);
        else if (engine.hasError())
            message = scriptErrorText(engine.catchError());
    }, message);

    const QJSValue logs = global.property(QStringLiteral("__logs"));
    const int count = logs.property(QStringLiteral("length")).toInt();
    for (int i = 0; i < count && i < 50; ++i)
        emit logMessage(tr("脚本：%1").arg(logs.property(quint32(i)).toString()));
    if (!message.isEmpty()) {
        if (error) *error = tr("脚本出错：%1").arg(message);
        return false;
    }
    QJSValueIterator it(vars);
    while (it.hasNext()) {
        it.next();
        if (!isValidVariableName(it.name()))
            continue;
        const auto old = before.constFind(it.name());
        if (old != before.cend() && old->strictlyEquals(it.value()))
            continue;
        const QString text = calcResultText(it.value());
        assign(it.name(), text);
        emit logMessage(tr("变量 %1 = %2").arg(it.name(), text));
    }
    if (value.isBool() && !value.toBool()) {
        if (error) *error = tr("脚本返回了 false");
        return false;
    }
    if (!step.saveAs.isEmpty()) {
        const QString text = calcResultText(value);
        assign(step.saveAs, text);
        emit logMessage(tr("变量 %1 = %2").arg(step.saveAs, text));
    }
    return true;
}

bool FlowRunner::calculate(const QString &expression, QString *result, QString *error)
{
    ensureCalcEngine();
    QJSEngine &engine = *m_calcEngine;
    QJSValue global = engine.globalObject();
    struct SavedGlobal {
        QString name;
        bool existed = false;
        QJSValue value;
    };
    QList<SavedGlobal> saved;
    saved.reserve(m_vars.size());
    // 变量名直接当名字用：N + 1、VERSION + "-rc"；跳过内置函数与内部变量，算完立即恢复/清理，避免污染后续运行或覆盖 ch()
    for (auto it = m_vars.cbegin(); it != m_vars.cend(); ++it) {
        if (!isValidVariableName(it.key()) || it.key().startsWith(QLatin1String("__")))
            continue;
        const bool existed = global.hasOwnProperty(it.key());
        const QJSValue current = existed ? global.property(it.key()) : QJSValue();
        if (existed && current.isCallable())
            continue;
        saved.append({it.key(), existed, current});
        global.setProperty(it.key(), variableValue(it.value()));
    }
    const auto restoreGlobals = qScopeGuard([&] {
        for (const SavedGlobal &item : std::as_const(saved)) {
            if (item.existed)
                global.setProperty(item.name, item.value);
            else
                global.deleteProperty(item.name);
        }
    });

    QString message;
    QJSValue value;
    m_watchdog->execute(&engine, [&] {
        value = engine.evaluate(expression);
        if (value.isError())
            message = scriptErrorText(value);
        else if (engine.hasError())
            message = scriptErrorText(engine.catchError());
    }, message);
    if (!message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    if (result)
        *result = calcResultText(value);
    return true;
}

bool FlowRunner::evaluateBoolExpression(const QString &expression, const QString &line, bool *matched, QString *error)
{
    ensureCalcEngine();
    QJSEngine &engine = *m_calcEngine;
    QJSValue global = engine.globalObject();
    struct SavedGlobal {
        QString name;
        bool existed = false;
        QJSValue value;
    };
    QList<SavedGlobal> saved;
    saved.reserve(m_vars.size() + 2);

    auto bindGlobal = [&](const QString &name, const QJSValue &val) {
        const bool existed = global.hasOwnProperty(name);
        const QJSValue current = existed ? global.property(name) : QJSValue();
        if (existed && current.isCallable())
            return;
        saved.append({name, existed, current});
        global.setProperty(name, val);
    };

    for (auto it = m_vars.cbegin(); it != m_vars.cend(); ++it) {
        if (!isValidVariableName(it.key()) || it.key().startsWith(QLatin1String("__")))
            continue;
        bindGlobal(it.key(), variableValue(it.value()));
    }
    bindGlobal(QStringLiteral("line"), QJSValue(line));

    const auto restoreGlobals = qScopeGuard([&] {
        for (qsizetype i = saved.size() - 1; i >= 0; --i) {
            const SavedGlobal &item = saved.at(i);
            if (item.existed)
                global.setProperty(item.name, item.value);
            else
                global.deleteProperty(item.name);
        }
    });

    QString message;
    QJSValue value;
    m_watchdog->execute(&engine, [&] {
        value = engine.evaluate(QStringLiteral("Boolean(%1)").arg(expression));
        if (value.isError())
            message = scriptErrorText(value);
        else if (engine.hasError())
            message = scriptErrorText(engine.catchError());
    }, message);
    if (!message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    if (matched)
        *matched = value.toBool();
    return true;
}

} // namespace Automation
