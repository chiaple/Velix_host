#include "automation/flowvalidator.h"

#include <QHash>
#include <QObject>
#include <QSet>

#include <algorithm>
#include <functional>

#include "data/commandstore.h"

namespace Automation {

namespace {

// 把一串步骤(包括 if 分支里的)走一遍，收集它调用了哪些流程、传入的参数、以及引用了哪些指令
void collect(const std::vector<Step> &steps, QList<const Step *> &calls, QStringList &commands)
{
    for (const Step &step : steps) {
        if (step.type == Step::Type::Call)
            calls.append(&step);
        if (step.type == Step::Type::Send && !step.command.isEmpty())
            commands.append(step.command);
        collect(step.thenSteps, calls, commands);
        collect(step.elseSteps, calls, commands);
        collect(step.repeatSteps, calls, commands);
    }
}

// 检查 goto(和等待的「超时跳到」)：目标只能是同一串里、或者外面几层里的步骤(从里往外找，跟执行时一样)。
// ancestors：从流程最外层到当前这一串，一层一层的步骤列表
void checkGotos(const std::vector<Step> &steps, QList<const std::vector<Step> *> &ancestors, const QString &flowId,
                int loopDepth, QStringList &problems)
{
    ancestors.append(&steps);
    for (const Step &step : steps) {
        if ((step.type == Step::Type::Break || step.type == Step::Type::Continue) && loopDepth <= 0) {
            problems.append(QObject::tr("流程「%1」中的 %2 只能写在循环体内")
                                .arg(flowId, stepTypeName(step.type)));
        }
        const bool jumps = step.type == Step::Type::Goto || (step.type == Step::Type::Wait && !step.gotoTarget.isEmpty());
        if (jumps) {
            const bool found = std::any_of(ancestors.cbegin(), ancestors.cend(), [&](const std::vector<Step> *list) {
                return std::any_of(list->cbegin(), list->cend(), [&](const Step &s) { return s.id == step.gotoTarget; });
            });
            if (!found)
                problems.append(QObject::tr("流程「%1」里要跳到的步骤「%2」不存在(只能跳到同一层或者外面几层的步骤)")
                                    .arg(flowId, step.gotoTarget));
        }
        checkGotos(step.thenSteps, ancestors, flowId, loopDepth, problems);
        checkGotos(step.elseSteps, ancestors, flowId, loopDepth, problems);
        checkGotos(step.repeatSteps, ancestors, flowId, loopDepth + 1, problems);
    }
    ancestors.removeLast();
}

} // namespace

QStringList validateFlows(const QList<Flow> &flows, const CommandStore *commandStore)
{
    QStringList problems;

    // 流程编号 -> 它调用的流程
    QHash<QString, QStringList> callGraph;
    for (const Flow &flow : flows) {
        if (callGraph.contains(flow.id)) {
            problems.append(QObject::tr("有两个流程的编号都是「%1」").arg(flow.id));
            continue;
        }
        QList<const Step *> callSteps;
        QStringList commands;
        collect(flow.steps, callSteps, commands);
        collect(flow.cleanup, callSteps, commands);
        QList<const std::vector<Step> *> ancestors;
        checkGotos(flow.steps, ancestors, flow.id, 0, problems);
        // 收尾单独查：收尾里只能跳到收尾里的步骤，正常步骤也跳不进收尾
        checkGotos(flow.cleanup, ancestors, flow.id, 0, problems);

        QStringList callIds;
        for (const Step *callStep : std::as_const(callSteps)) {
            callIds.append(callStep->flow);
            const auto targetIt = std::find_if(flows.cbegin(), flows.cend(),
                                               [&](const Flow &f) { return f.id == callStep->flow; });
            if (targetIt == flows.cend()) {
                problems.append(QObject::tr("流程「%1」调用的流程「%2」不存在").arg(flow.id, callStep->flow));
                continue;
            }
            if (!callStep->callArgs.isEmpty()) {
                const QStringList declared = targetIt->paramNames();
                for (const auto &[argName, argVal] : callStep->callArgs) {
                    Q_UNUSED(argVal);
                    if (!declared.contains(argName))
                        problems.append(QObject::tr("流程「%1」调用「%2」时传入了未定义的参数「%3」")
                                            .arg(flow.id, targetIt->id, argName));
                }
            }
        }
        callGraph.insert(flow.id, callIds);
        if (commandStore) {
            for (const QString &command : std::as_const(commands)) {
                if (commandStore->indexOf(command) < 0)
                    problems.append(QObject::tr("流程「%1」发送的指令「%2」在指令台里不存在").arg(flow.id, command));
            }
        }
    }

    // 找环、算最深的调用链：深度优先搜索。
    // 走到一个流程时把它标成"正在走"，它调用的流程都走完了再标成"走完"；
    // 往下走时又碰到"正在走"的流程，说明绕回来了，就是环
    enum class Mark { None, Visiting, Done };
    QHash<QString, Mark> marks;
    QHash<QString, int> depth;  // 从这个流程往下，最长的调用链有几层(自己算 1 层)
    QSet<QString> reported;

    // std::function：能装 lambda 的变量。lambda 要调用自己(递归)，得先有个名字
    std::function<int(const QString &, QStringList &)> visit = [&](const QString &id, QStringList &path) -> int {
        if (!callGraph.contains(id))
            return 0;  // 不存在的流程上面已经报过了
        if (marks.value(id) == Mark::Done)
            return depth.value(id);
        if (marks.value(id) == Mark::Visiting) {
            const QStringList cycle = path.mid(path.indexOf(id)) << id;
            const QString text = cycle.join(QStringLiteral(" → "));
            if (!reported.contains(id)) {
                problems.append(QObject::tr("子流程循环调用：%1").arg(text));
                for (const QString &member : cycle)
                    reported.insert(member);
            }
            return 0;
        }

        marks[id] = Mark::Visiting;
        path.append(id);
        int deepest = 0;
        for (const QString &target : callGraph.value(id))
            deepest = std::max(deepest, visit(target, path));
        path.removeLast();
        marks[id] = Mark::Done;
        depth[id] = deepest + 1;
        return depth[id];
    };

    for (const Flow &flow : flows) {
        QStringList path;
        if (visit(flow.id, path) > kMaxCallDepth)
            problems.append(QObject::tr("流程「%1」的子流程嵌套超过 %2 层").arg(flow.id).arg(kMaxCallDepth));
    }

    return problems;
}

} // namespace Automation
