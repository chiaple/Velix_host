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
};

struct ToolResult
{
    bool ok = false;
    QString output;
};

QList<ToolSpec> defaultTools();
bool toolRequiresApproval(const QString &name);
QString toolDisplayTitle(const QString &name);
QString describeApproval(const ToolCall &call);
ToolResult executeTool(const ToolCall &call, const ToolHost &host);
QString defaultSystemPrompt();

} // namespace Ai
