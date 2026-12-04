#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QPointer>
#include <QVector>

#include <functional>

#include "data/tileextension.h"
#include "ui/tile.h"

namespace Automation { class AutomationStore; }
class ChannelStore;
class ConsolePanel;
class FileStore;
class FrameLog;
class QLabel;
class QStackedLayout;
class QTimer;
class QVBoxLayout;
class TimeWindow;
class WebViewHost;

// 用户自定义工作台控件（custom:<id>）：
// 将 TileExtension 托管在原生 WebViewHost 内，通过 window.velix JS SDK v2 双向通信：
// - 顶部预留 24px 给标题与关闭按钮，底部预留 14px 给缩放把手，四周留 4px 边缘拖拽区，
//   保证原生 WKWebView 绝不遮挡工作台交互角标；
// - 支持实时通道推送、区间降采样查询、终端/协议帧流、时间窗与连接状态联动、不可见页自动休眠、
//   以及 velix-tile:// 多文件 ES Module 加载与运行时错误捕获。
class CustomTile : public Tile
{
    Q_OBJECT

public:
    struct HostContext
    {
        QPointer<TimeWindow> timeWindow;
        QPointer<FrameLog> frameLog;
        QPointer<FileStore> files;
        QPointer<ConsolePanel> console;
        std::function<QJsonObject()> connectionState;
        std::function<QJsonArray(int)> recentTerminalLines;
    };

    CustomTile(const QString &title,
               const QString &extensionId,
               TileExtensionStore *extensions,
               ChannelStore *store,
               Automation::AutomationStore *automation = nullptr,
               QWidget *parent = nullptr);
    ~CustomTile() override;

    static QString typePrefix() { return QStringLiteral("custom:"); }

    QString typeName() const override { return typePrefix() + m_extensionId; }
    QString extensionId() const { return m_extensionId; }
    QSize defaultGridSize() const override;
    QSize minimumGridSize() const override;
    void setHostContext(const HostContext &ctx);

    // 供 CustomTile、AppPluginHostWidget 与「自定义控件开发工作室」实时预览复用的桥接脚本工具
    static QJsonArray snapshotChannels(const ChannelStore *store);
    static QJsonObject snapshotChannelStats(const ChannelStore *store);
    static QJsonArray snapshotChannelHistory(const ChannelStore *store, const QJsonValue &nameOrIndex, int maxPoints, int *resolvedIndex = nullptr, QString *resolvedName = nullptr, QString *resolvedUnit = nullptr);
    static QJsonObject snapshotTimeWindow(const TimeWindow *window);
    static QJsonArray snapshotFrames(const FrameLog *log, qint64 sinceSeq, int maxCount, qint64 *outLastSeq = nullptr);
    static QJsonArray snapshotFiles(const FileStore *files, const QString &hostId);
    static bool applyTimeWindowCommand(const QString &type, const QJsonObject &message, TimeWindow *window);
    static QJsonObject snapshotThemeColors();
    static QString buildCssVarsScript(const QJsonObject &themeColors, bool isDark);
    static QString buildDispatchScript(const QString &type, const QJsonValue &payload);
    static QString buildResolveScript(const QString &reqId, const QJsonValue &result, const QString &error = QString());
    static QString buildBootstrapScript(const TileExtension &ext,
                                        const QJsonObject &themeColors,
                                        bool isDark,
                                        const QJsonObject &settings,
                                        const QJsonArray &channels,
                                        const QJsonObject &connectionState = QJsonObject(),
                                        const QJsonObject &timeWindowState = QJsonObject(),
                                        const QJsonObject &channelStats = QJsonObject(),
                                        const QJsonArray &files = QJsonArray());

public slots:
    void reloadContent();
    void onConnectionStateChanged(const QJsonObject &state);
    void onTerminalLineAdded(const QJsonObject &entry);

signals:
    void editExtensionRequested(const QString &extensionId);
    void flowRequested(const QString &flowId);
    void runtimeLogReceived(const QString &level, const QString &message);

protected:
    ChromeMode defaultTitleMode() const override { return ChromeMode::Hover; }
    bool setNativeChromeOpacity(QWidget *widget, double opacity) override;
    QPoint titlePosition(const QSize &titleSize) const override { Q_UNUSED(titleSize); return {8, 4}; }
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void fillContextMenu(QMenu *menu) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    bool hasPermission(const QString &perm) const;
    void syncHoverChrome(bool immediateCollapse = false);
    void syncFrameLogAcquire();
    void pushTick();
    void pushChannelsIfChanged(bool force = false);
    void pushTopologyChanged();
    void pushTimeWindowIfDirty(bool force = false);
    void pushFramesSinceLast();
    void pushFiles();
    void flushTerminalLines();
    void pushTheme();
    void setRuntimeError(const QString &message);
    void onBridgeMessage(const QJsonObject &message);

    QString m_extensionId;
    TileExtensionStore *m_extensions = nullptr;
    ChannelStore *m_store = nullptr;
    Automation::AutomationStore *m_automation = nullptr;
    HostContext m_host;
    QMetaObject::Connection m_timeWindowConn;
    QMetaObject::Connection m_filesConn;
    TileExtension m_ext;
    bool m_hasExtension = false;
    bool m_pageLoaded = false;
    bool m_frameLogAcquired = false;
    bool m_timeWindowDirty = false;
    bool m_chromeExpanded = false;
    bool m_leavePending = false;
    QElapsedTimer m_leaveTimer;
    qint64 m_lastFrameSeq = 0;

    QJsonObject m_settings;
    QJsonArray m_pendingTerminalLines;
    QVector<double> m_lastValues;
    int m_lastChannelCount = -1;
    QHash<QString, QString> m_pickedFiles;
    int m_nextPickToken = 1;

    QStackedLayout *m_stack = nullptr;
    QVBoxLayout *m_wrapLayout = nullptr;
    QLabel *m_missingLabel = nullptr;
    QWidget *m_errorBar = nullptr;
    QLabel *m_errorLabel = nullptr;
    WebViewHost *m_web = nullptr;
    QTimer *m_timer = nullptr;
};
