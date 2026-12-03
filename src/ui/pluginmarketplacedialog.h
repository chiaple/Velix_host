#pragma once

#include <QByteArray>
#include <QDialog>
#include <QList>
#include <QMap>

#include <functional>

#include "data/appplugin.h"
#include "data/extension.h"

namespace Extension { class Host; }

class QComboBox;
class QFormLayout;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

struct ExtensionManagerContext
{
    Extension::Host *host = nullptr;
    QString extensionsDir;
    std::function<QList<Extension::Manifest>()> loadedExtensions;
    std::function<QList<Extension::Catalog::Problem>()> loadProblems;
    std::function<void()> reloadExtensions;
};

// 统一的 Velix 扩展管理与市场（#9）：
// 合并展示内置扩展（如 NMEA 0183 定位）、用户已安装的扩展（命令/协议/步骤/Function/控件/侧边栏面板）、
// 推荐市场工具以及远程源与 .vxext（兼容 v1/v2）导入导出。
class PluginMarketplaceDialog : public QDialog
{
    Q_OBJECT

public:
    explicit PluginMarketplaceDialog(AppPluginStore *store,
                                     const ExtensionManagerContext &context = {},
                                     QWidget *parent = nullptr);

signals:
    void openPluginInSidebarRequested(const QString &pluginId);

private:
    struct Entry
    {
        Extension::Manifest manifest;
        QMap<QString, QByteArray> files;
        QString category;
        QString downloadUrl;
        QString sha256;
        bool installed = false;
        bool builtIn = false;
        bool disabled = false;
        bool hasLoadError = false;
        QString loadErrorText;
    };

    QString extensionsDir() const;
    void reloadHostAndList(const QString &selectId = QString());
    void rebuildCatalog();
    void refreshList(const QString &selectId = QString());
    void updateDetail();
    void rebuildConfigForm(const Entry *e);
    const Entry *currentEntry() const;
    bool confirmPermissions(const Extension::Manifest &manifest);

    void installSelected();
    void toggleEnabledSelected();
    void openInSidebarSelected();
    void exportSelected();
    void openFolderSelected();
    void uninstallSelected();
    void importPackageFile();
    void installFromLocalFolder();
    void createStarterExtensionProject();
    void generateHostTypeDefinitions();
    void createWebExtension();
    void refreshRemoteCatalog();

    AppPluginStore *m_store = nullptr;
    ExtensionManagerContext m_context;
    QList<Extension::CatalogItem> m_remoteCatalog;
    QList<Entry> m_entries;

    QLineEdit *m_search = nullptr;
    QComboBox *m_categoryBox = nullptr;
    QComboBox *m_scopeBox = nullptr;
    QListWidget *m_list = nullptr;

    QLabel *m_titleLabel = nullptr;
    QLabel *m_metaLabel = nullptr;
    QLabel *m_descLabel = nullptr;
    QLabel *m_contributesLabel = nullptr;
    QFrame *m_configBox = nullptr;
    QFormLayout *m_configForm = nullptr;
    QLabel *m_sandboxLabel = nullptr;
    QLabel *m_permsLabel = nullptr;

    QPushButton *m_installBtn = nullptr;
    QPushButton *m_toggleBtn = nullptr;
    QPushButton *m_openBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_openDirBtn = nullptr;
    QPushButton *m_uninstallBtn = nullptr;

    QLineEdit *m_registryEdit = nullptr;
    QLabel *m_statusLabel = nullptr;
    bool m_suppressSelect = false;
};
