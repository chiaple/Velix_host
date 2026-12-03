#pragma once

#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>

#include "data/tileextension.h"
#include "ui/customtile.h"

namespace Automation { class AutomationStore; }
class ChannelStore;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;
class WebViewHost;

// 内置「自定义控件开发工作室」：
// 1. 左侧列表区分「[开发热监听]」与「[软件托管]」，支持新建内置模板或外部 VS Code 热监听项目；
// 2. 支持绑定外部开发目录热重载、从外部目录/安装包导入为软件独立托管副本（不受原文件影响）；
// 3. 右侧提供实时 WebView 预览，连接真实通道数据、历史采样与主题配色，保存即热更新工作台控件。
class CustomTileStudioDialog : public QDialog
{
    Q_OBJECT

public:
    CustomTileStudioDialog(TileExtensionStore *store,
                           ChannelStore *channels,
                           Automation::AutomationStore *automation = nullptr,
                           const CustomTile::HostContext &hostCtx = {},
                           const QString &initialId = QString(),
                           QWidget *parent = nullptr);
    ~CustomTileStudioDialog() override;

    static QString importWithConfirmation(TileExtensionStore *store, QWidget *parent);

public slots:
    void onConnectionStateChanged(const QJsonObject &state);
    void onTerminalLineAdded(const QJsonObject &entry);

signals:
    void addToWorkspaceRequested(const QString &tileType);

private:
    void refreshList(const QString &selectId = QString());
    void loadExtensionIntoEditor(const TileExtension &ext, bool isNew = false);
    TileExtension gatherFromEditor() const;
    bool saveCurrent(bool showFeedback = true);
    void refreshPreview();
    void syncPreviewFrameLogAcquire();
    void pushPreviewTick();
    void pushPreviewChannels(bool force = false);
    void pushPreviewTopology();
    void pushPreviewTimeWindow(bool force = false);
    void pushPreviewFrames();
    void flushPreviewTerminal();
    void pushPreviewTheme();
    void appendConsoleLog(const QString &level, const QString &message);
    void onPreviewBridgeMessage(const QJsonObject &message);
    void createTemplateExtension(const QString &kind, bool externalProject);
    void linkExternalFolder();
    void importExternalFolderManaged();
    void adoptCurrentExtension();
    void generateTypeDefinitions();
    void openCurrentFolder();
    void importExtensionFile();
    void exportCurrentExtension();
    void removeCurrentExtension();
    void showApiReference();
    QString suggestUniqueId(const QString &base) const;

    TileExtensionStore *m_store = nullptr;
    ChannelStore *m_channels = nullptr;
    Automation::AutomationStore *m_automation = nullptr;
    CustomTile::HostContext m_host;

    bool m_isNewDraft = false;
    bool m_suppressListSync = false;
    bool m_previewLoaded = false;
    bool m_currentDevLinked = false;
    bool m_previewFrameLogAcquired = false;
    bool m_previewTimeWindowDirty = false;
    qint64 m_previewLastFrameSeq = 0;
    QString m_currentId;
    QString m_currentSourceDir;
    QJsonObject m_previewSettings;
    QJsonArray m_previewPendingTerminalLines;
    QVector<double> m_lastPreviewValues;
    int m_lastPreviewChannels = -1;

    QListWidget *m_list = nullptr;
    QLineEdit *m_idEdit = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QLineEdit *m_categoryEdit = nullptr;
    QLineEdit *m_versionEdit = nullptr;
    QLineEdit *m_authorEdit = nullptr;
    QLineEdit *m_descEdit = nullptr;
    QSpinBox *m_widthSpin = nullptr;
    QSpinBox *m_heightSpin = nullptr;
    QLabel *m_modeBanner = nullptr;
    QHash<QString, QCheckBox *> m_permChecks;
    QPlainTextEdit *m_codeEdit = nullptr;
    WebViewHost *m_preview = nullptr;
    QPlainTextEdit *m_consoleLog = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_saveBtn = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_removeBtn = nullptr;
    QTimer *m_previewTimer = nullptr;
};
