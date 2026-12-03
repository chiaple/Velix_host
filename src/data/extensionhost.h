#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QVariant>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

#include "data/extension.h"

class ChannelStore;
class CommandRegistry;

namespace Extension {

class Runtime;

// 扩展宿主(#9 第 3 阶段)：运行扩展的 JavaScript，给它们 velix.* 接口。
//
// 每个扩展一个独立的 JS 引擎(互不影响)，main 指向的文件按 CommonJS 写：
//
//   exports.activate = function (context) {
//       context.subscriptions.push(velix.commands.registerCommand('acme.hello', () => {
//           velix.window.showInformationMessage('你好');
//       }));
//   };
//   exports.deactivate = function () {};
//
// 启动时机：activationEvents 里有 onStartup(或 *)的随软件启动；
// 执行它在 contributes.commands 里声明的命令时按需启动(不写 onCommand: 也一样，跟 VS Code 相同)。
//
// 每次进入扩展的代码(启动、命令、定时器、事件)都有看门狗：超过 kCallTimeoutMs 就打断，
// 并且停用这个扩展(死循环的扩展不能拖住整个软件)；普通的异常只记下来，扩展继续可用。
//
// 第一批接口(见 extensionhost.cpp 里的 kPrelude)：
//   velix.commands   registerCommand / executeCommand / getCommands
//   velix.channels   list / latest / onDidUpdate                 需要 channels:read
//   velix.device     isConnected / send / onDidReceiveLine        send 需要 device:send，收需要 terminal:read
//   velix.window     showInformationMessage / showWarningMessage / showErrorMessage / setStatusBarMessage
//   velix.storage    get / set / keys                              需要 storage
//   velix.configuration  get / update(只能是 contributes.configuration 里声明的)
//   velix.views      postMessage / onDidReceiveMessage：跟自己声明的侧边栏面板、工作台控件的页面互发消息
//                    (页面里是 velix.extension.postMessage / onMessage)
// 流程步骤的 handler 文件也按 CommonJS 写，导出 run(args, ctx)(见 Runtime::runFlowStep)
//   setTimeout / setInterval / clearTimeout / clearInterval、console.log / warn / error
//
// 属于 velixcore，不依赖界面：发送、提示、权限确认都由主窗口通过 Services 给出。
class Host : public QObject
{
    Q_OBJECT
public:
    enum class State { Inactive, Active, Failed };
    enum class Level { Info, Warning, Error };

    struct Services
    {
        // 发给设备。失败时 error 写原因(没连接、流程运行中不允许……)
        std::function<bool(const QByteArray &data, QString *error)> send;
        std::function<bool()> isConnected;
        // velix.window.show*Message：显示给用户
        std::function<void(const Manifest &extension, Level level, const QString &text)> showMessage;
        std::function<void(const QString &text, int timeoutMs)> statusMessage;
        // 扩展申请了危险权限(发送、自动化、网络)：启动前问用户。不给 = 都不许
        std::function<bool(const Manifest &extension)> approve;

        // 交互对话与剪贴板（由主窗口实现，异步 Promise 派发，不阻塞看门狗）
        std::function<std::optional<QString>(const QJsonObject &options)> showInputBox;
        std::function<std::optional<int>(const QJsonArray &items, const QJsonObject &options)> showQuickPick;
        std::function<std::optional<QJsonObject>(const QJsonObject &options)> showOpenDialog;
        std::function<std::optional<QJsonObject>(const QByteArray &content, const QJsonObject &options)> showSaveDialog;
        std::function<QString()> clipboardRead;
        std::function<void(const QString &text)> clipboardWrite;

        // 自动化变量与流程触发（需 automation 权限）
        std::function<QString(const QString &name)> getAutomationVar;
        std::function<void(const QString &name, const QString &value)> setAutomationVar;
        std::function<bool(const QString &flowId, QString *error)> runAutomationFlow;
    };

    struct Status
    {
        State state = State::Inactive;
        QString lastError;
    };

    static constexpr int kCallTimeoutMs = 2000;
    static constexpr int kChannelEventIntervalMs = 100;  // onDidUpdate 最多每秒 10 次

    Host(CommandRegistry *commands, ChannelStore *channels, QObject *parent = nullptr);
    ~Host() override;

    void setServices(const Services &services) { m_services = services; }
    // 扩展的 storage 存在这里(每个扩展一个 JSON 文件)。不设就不能用 storage
    void setStorageDir(const QString &dir) { m_storageDir = dir; }
    // 设置项(contributes.configuration)的值存在 QSettings 的这个前缀下
    void setSettingsPrefix(const QString &prefix) { m_settingsPrefix = prefix; }

    // 换一批扩展：先停用、卸掉现在的，再登记新的(声明的命令进命令面板)，onStartup 的在下一轮事件循环启动
    void load(const QList<Manifest> &extensions);
    void unloadAll();

    QList<Manifest> extensions() const { return m_extensions; }
    const Manifest *find(const QString &id) const;
    Status status(const QString &id) const { return m_status.value(id); }

    bool activate(const QString &id, QString *error = nullptr);
    void deactivate(const QString &id);
    bool isActive(const QString &id) const;

    // 执行扩展命令(扩展还没启动就先启动)。不是扩展的命令返回 false。
    // 参数和返回值按 JSON 能表示的转换(各扩展的引擎是分开的，不能直接传 JS 对象)
    bool executeCommand(const QString &commandId, const QVariantList &args = {}, QVariant *result = nullptr,
                        QString *error = nullptr);
    bool providesCommand(const QString &commandId) const;

    // 流程步骤(contributes.flowSteps)：扩展还没启动就先启动，运行 handler 文件导出的 run(args, ctx)。
    // 不是扩展的步骤 call->handled 为 false
    bool providesFlowStep(const QString &type) const;
    void runFlowStep(StepCall *call);

    // 设备发来一行文字 / 连接状态变化：分别通知 onDidReceiveLine 与 onDidChangeConnection
    void notifyLine(const QString &line);
    void notifyConnectionChanged(bool connected, const QString &description = QString());

    // 面板 / 控件页面(ID 是侧边栏面板 ID 或控件类型)。哪个扩展声明的；不是扩展的返回空
    QString ownerOfView(const QString &viewId) const;
    // 页面打开了：启动声明它的扩展(跟 VS Code 一样，声明了面板就隐含 onView 启动)
    void viewOpened(const QString &viewId);
    // 页面发来消息：交给声明它的扩展(没启动就先启动)的 onDidReceiveMessage。不是扩展的页面返回 false
    bool deliverViewMessage(const QString &viewId, const QJsonValue &data);

    // 扩展的设置项现在的值(没改过就是默认值)
    QJsonValue configuration(const QString &extensionId, const QString &key) const;
    bool updateConfiguration(const QString &extensionId, const QString &key, const QJsonValue &value,
                             QString *error = nullptr);

signals:
    void stateChanged(const QString &extensionId);
    // console.log / 异常 / 超时：level 为 Error 的主窗口显示在终端里
    void logMessage(const QString &extensionId, Extension::Host::Level level, const QString &text);
    // 扩展调 velix.views.postMessage：发给这个 ID 的页面(同类型的控件可能有好几个，都发)
    void viewMessage(const QString &viewId, const QJsonValue &data);
    // 扩展更新了 contributes.statusBar 中声明的状态栏项
    void statusBarItemUpdated(const QString &extensionId,
                              const QString &itemId,
                              const QString &text,
                              const QString &tooltip,
                              bool visible);
    void configurationChanged(const QString &extensionId, const QString &key, const QJsonValue &value);

private:
    friend class Runtime;
    void registerContributedCommands(const Manifest &manifest);
    void fail(const QString &id, const QString &error);
    void setState(const QString &id, State state, const QString &error = {});
    bool approved(const Manifest &manifest);

    CommandRegistry *m_commands = nullptr;
    ChannelStore *m_channels = nullptr;
    Services m_services;
    QString m_storageDir;
    QString m_settingsPrefix = QStringLiteral("extensions");
    QList<Manifest> m_extensions;
    QHash<QString, Status> m_status;
    QHash<QString, std::shared_ptr<Runtime>> m_runtimes;
    QHash<QString, bool> m_approvals;  // 这次运行里问过的结果
};

} // namespace Extension
