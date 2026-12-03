#pragma once

#include <QDialog>
#include <QList>

#include "data/appplugin.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

// VS Code 风格的独立「插件市场与扩展管理」窗口：
// 展示内置精选推荐（网易云音乐、QQ、迷你浏览器、B站、番茄钟、极客速记、通道监控等）、
// 远程 registry.json 插件源以及本机已安装的 .vxext 应用扩展；
// 安装时检查高权限申请并独立隔离沙盒。
class PluginMarketplaceDialog : public QDialog
{
    Q_OBJECT

public:
    explicit PluginMarketplaceDialog(AppPluginStore *store, QWidget *parent = nullptr);

signals:
    void openPluginInSidebarRequested(const QString &pluginId);

private:
    struct Entry
    {
        AppPlugin plugin;
        bool installed = false;
        bool enabled = true;
    };

    void rebuildCatalog();
    void refreshList(const QString &selectId = QString());
    void updateDetail();
    const Entry *currentEntry() const;
    bool confirmPermissions(const AppPlugin &plugin);

    void installSelected();
    void toggleEnabledSelected();
    void openInSidebarSelected();
    void exportSelected();
    void uninstallSelected();
    void importPackageFile();
    void createWebPlugin();
    void refreshRemoteCatalog();

    AppPluginStore *m_store = nullptr;
    QList<AppPlugin> m_remoteCatalog;
    QList<Entry> m_entries;

    QLineEdit *m_search = nullptr;
    QComboBox *m_categoryBox = nullptr;
    QComboBox *m_scopeBox = nullptr;
    QListWidget *m_list = nullptr;

    QLabel *m_titleLabel = nullptr;
    QLabel *m_metaLabel = nullptr;
    QLabel *m_descLabel = nullptr;
    QLabel *m_sandboxLabel = nullptr;
    QLabel *m_permsLabel = nullptr;

    QPushButton *m_installBtn = nullptr;
    QPushButton *m_toggleBtn = nullptr;
    QPushButton *m_openBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_uninstallBtn = nullptr;

    QLineEdit *m_registryEdit = nullptr;
    QLabel *m_statusLabel = nullptr;
    bool m_suppressSelect = false;
};
