#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include <functional>

#include "ai/aiclient.h"

namespace Automation {
class AutomationStore;
class ProfileStore;
}
class ChannelProfiles;
class ChannelStore;
class CommandLoop;
class CommandStore;
struct Command;
class CustomProtocolStore;
class FileStore;
class FrameLog;
class FunctionManager;
class TimeWindow;

namespace Ai {

struct ToolResult
{
    bool ok = false;
    QString output;
};

using ToolDone = std::function<void(ToolResult)>;

struct ToolHost
{
    // 核心数据与业务对象（均属于 velixcore，无界面依赖）
    Automation::AutomationStore *automation = nullptr;
    Automation::ProfileStore *profiles = nullptr;
    CommandStore *commands = nullptr;
    CommandLoop *commandLoop = nullptr;
    FileStore *files = nullptr;
    ChannelStore *channels = nullptr;
    FunctionManager *functions = nullptr;
    CustomProtocolStore *protocols = nullptr;
    ChannelProfiles *channelProfiles = nullptr;
    TimeWindow *timeWindow = nullptr;
    FrameLog *frameLog = nullptr;

    // 读与状态采集回调
    std::function<QList<QPair<QString, double>>()> readChannels;
    std::function<QStringList(int maxLines)> readRecentTerminal;
    std::function<QJsonObject()> readAppState;
    std::function<QJsonObject()> readWorkspaceLayout;
    std::function<QJsonObject()> readConfigBundle;

    // 设备、连接与自动化执行回调
    // 发一条指令(已保存的指令或临时拼的文本 / 十六进制)，校验、行尾都按 Command 的设置
    std::function<bool(const Command &command, QString *error)> sendToDevice;
    std::function<bool(const QString &flowId, QString *error)> startFlow;
    std::function<bool(const QString &flowId, int fromStep, QString *error)> startFlowFromStep;
    std::function<void()> stopFlow;
    // 有没有流程正在运行：写入流程 / 变量会重新加载配置、停止正在运行的流程，确认卡片上要写明
    std::function<bool()> isFlowRunning;
    std::function<bool(const QString &action, const QString &kind, const QJsonObject &settings,
                       const QString &protocol, QString *error)> controlConnection;

    // 工作台（页面与控件拖动/缩放/排列）
    std::function<bool(const QString &action, const QJsonObject &args, QJsonObject *result, QString *error)> controlWorkspace;

    // 自定义协议、通道发送、协议帧采集
    std::function<void()> refreshProtocols;
    std::function<QJsonArray()> listChannelSendProfiles;
    std::function<bool(const QString &action, const QJsonObject &args, QString *error)> manageChannelSend;
    std::function<bool(bool enable)> setFrameCapture;

    // 文件传输、录制、数据导出、终端与界面/设置操控
    std::function<bool(const QString &action, const QJsonObject &args, QJsonObject *result, QString *error)> controlTransferAndRecording;
    std::function<bool(const QString &action, const QJsonObject &args, ToolDone done)> startFileAction;
    std::function<bool(const QString &action, const QJsonObject &args, QJsonObject *result, QString *error)> controlUiAndSettings;
};

QList<ToolSpec> defaultTools();
bool toolRequiresApproval(const QString &name);
QString toolDisplayTitle(const QString &name);
// 确认卡片上的说明：要做什么；会停止正在运行的流程时附上提醒
QString describeApproval(const ToolCall &call, const ToolHost &host = {});
ToolResult executeTool(const ToolCall &call, const ToolHost &host);
void executeTool(const ToolCall &call, const ToolHost &host, ToolDone done);
QString defaultSystemPrompt();
// 系统提示词里附的完整示例流程(代码视图写法)；单元测试检查它始终能被解析器接受
QString exampleFlowCode();

} // namespace Ai
