#pragma once

#include "ai/mcpbridge.h"
#include "comm/serverbridge.h"

#include <QDialog>
#include <QJsonArray>

#include <functional>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QListWidget;
class QStackedWidget;
class AppearanceDialog;
class ShortcutDialog;
class CustomProtocolDialog;

struct SettingsActions
{
    std::function<QJsonArray()> loadProtocols;
    std::function<bool(const QJsonArray &, QString *)> saveProtocols;
    std::function<void()> checkUpdates;
    std::function<void()> exportCsv;
    std::function<void()> editChannelProfiles;  // 「通道方案(设备代号)…」
    std::function<qsizetype()> bufferFrames;         // 现在缓冲区存多少帧
    std::function<void(qsizetype)> setBufferFrames;  // 改缓冲区大小(马上生效，数据留着)
    std::function<ServerBridge::Config()> serverConfig;            // 服务器转发的设置
    std::function<void(const ServerBridge::Config &)> setServerConfig;  // 保存并按新设置重连
    std::function<QString()> serverState;                           // 「已连接 …」「5 秒后重连(…)」
    std::function<Ai::McpBridgeServer::Config()> mcpConfig;         // 本地 MCP 服务设置
    std::function<void(const Ai::McpBridgeServer::Config &)> setMcpConfig;
    std::function<QString()> mcpState;
    std::function<bool()> mcpListening;
    std::function<QList<Ai::McpBridgeServer::ClientInfo>()> mcpClients;
    std::function<QStringList()> pluginsLoaded;    // 加载了的插件(一行一个)
    std::function<QStringList()> pluginErrors;     // 加载不了的插件和原因
    std::function<int()> functionMaxDelay;            // function 最长延时(毫秒，0 = 当场算)
    std::function<void(int)> setFunctionMaxDelay;     // 改了马上生效
    // 设置用户目录并迁移已有数据与缓存：返回 false 表示失败（error 写原因）；成功但有部分文件跳过时写 warning
    std::function<bool(const QString &newPath, QString *warning, QString *error)> setUserDirectory;
    std::function<void()> exportConfig;
    std::function<bool()> importConfig;
    std::function<bool()> restoreImport;
    bool restoreImportAvailable = false;
};

// 统一设置窗口的第一步：左侧分类 + 右侧入口页。
// 外观 / 快捷键 / 协议 / 配置暂时仍然打开原来的对话框，后续再逐页嵌进来。
class SettingsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SettingsDialog(const SettingsActions &actions, QWidget *parent = nullptr);
    void selectAiPage();

private:
    QWidget *makeIntroPage(const QString &title, const QString &description,
                           const QString &buttonText, const std::function<void()> &action);
    QWidget *makeDataPage(const SettingsActions &actions);
    QWidget *makeUpdatePage(const SettingsActions &actions);
    QWidget *makeConfigPage(const SettingsActions &actions);
    QWidget *makeGeneralPage();
    QWidget *makeAboutPage();
    QWidget *makeLogPage();
    QWidget *makeServerPage(const SettingsActions &actions);
    QWidget *makeAiPage();
    QWidget *makeRemotePage(const SettingsActions &actions);
    QWidget *makeDeveloperModeCard(QWidget *parent);
    QWidget *makePluginPage(const SettingsActions &actions);
    std::function<void()> m_applyServer;  // 「应用」「确定」时把服务器页的设置存下来
    std::function<void()> m_applyAi;
    std::function<void()> m_applyRemote;
    std::function<void()> m_applyDeveloper;  // 「应用」「确定」时保存开发者模式
    std::function<bool()> m_applyAll;        // 「应用」做的事：开发者模式的「重新启动」先调它      // 「应用」「确定」时把 AI 助手设置存下来
    int m_aiPageRow = -1;

    QListWidget *m_categories = nullptr;
    QStackedWidget *m_pages = nullptr;
    AppearanceDialog *m_appearance = nullptr;
    ShortcutDialog *m_shortcuts = nullptr;
    CustomProtocolDialog *m_protocols = nullptr;
    QCheckBox *m_timelineSmooth = nullptr;  // 「常规」：时间轴平滑
    QCheckBox *m_axisSmooth = nullptr;      // 「常规」：纵轴平滑
    QComboBox *m_waveformFps = nullptr;     // 「常规」：波形最高刷新率
    QComboBox *m_language = nullptr;        // 「常规」：界面语言
    QLineEdit *m_userDir = nullptr;         // 「常规」：用户目录（本机数据与缓存根目录）
    QLineEdit *m_logFolder = nullptr;       // 「日志」：日志文件夹
    QString m_initialLogFolder;
    bool m_logFolderWasCustom = false;
    QCheckBox *m_saveTraffic = nullptr;     // 「日志」：收发记录存成文件
    QCheckBox *m_saveReports = nullptr;     // 「日志」：流程报告
    SettingsActions m_actions;
};
