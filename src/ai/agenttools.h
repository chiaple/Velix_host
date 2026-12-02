#pragma once

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include <functional>

#include "ai/aiclient.h"

namespace Automation {
class AutomationStore;
}
class CommandStore;
class FileStore;

namespace Ai {

struct ToolHost
{
    Automation::AutomationStore *automation = nullptr;
    const CommandStore *commands = nullptr;
    const FileStore *files = nullptr;
    std::function<QList<QPair<QString, double>>()> readChannels;
    std::function<QStringList(int maxLines)> readRecentTerminal;
    std::function<bool(const QString &data, bool isHex, const QByteArray &lineEnding, QString *error)> sendToDevice;
    std::function<bool(const QString &flowId, QString *error)> startFlow;
    // 有没有流程正在运行：写入流程 / 变量会重新加载配置、停止正在运行的流程，确认卡片上要写明
    std::function<bool()> isFlowRunning;
};

struct ToolResult
{
    bool ok = false;
    QString output;
};

QList<ToolSpec> defaultTools();
bool toolRequiresApproval(const QString &name);
QString toolDisplayTitle(const QString &name);
// 确认卡片上的说明：要做什么；会停止正在运行的流程时附上提醒
QString describeApproval(const ToolCall &call, const ToolHost &host = {});
ToolResult executeTool(const ToolCall &call, const ToolHost &host);
QString defaultSystemPrompt();
// 系统提示词里附的完整示例流程(代码视图写法)；单元测试检查它始终能被解析器接受
QString exampleFlowCode();

} // namespace Ai
