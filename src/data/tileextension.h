#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>

#include <optional>

class ChannelStore;
class QFileSystemWatcher;
class QTimer;

// 用户自定义工作台控件定义（custom:<id>，独立于软件插件系统）。
// 基于 HTML/CSS/JS + manifest.json，属于 velixcore（零 QtWidgets 依赖）。
struct TileExtension
{
    static constexpr int kSdkApiVersion = 2;

    QString id;
    QString name;
    QString version = QStringLiteral("1.0.0");
    int minApiVersion = 1;
    QString author;
    QString category = QStringLiteral("自定义控件");
    QString description;
    QString entry = QStringLiteral("index.html");
    QString html;
    QString dirPath;
    QString sourceDir;  // 非空表示绑定着外部开发目录（热监听模式）；空表示由软件独立托管
    QSize defaultSize{60, 36};
    QSize minSize{24, 16};
    QStringList permissions{QStringLiteral("channels:read"),
                            QStringLiteral("theme:read"),
                            QStringLiteral("storage")};
    QJsonObject defaultSettings;
    QStringList replaces;  // 扩展提供的控件：取代的旧自定义控件 ID(见 Extension::Tile::replaces)

    bool isDevLinked() const { return !sourceDir.isEmpty(); }
    bool isApiCompatible() const { return minApiVersion <= kSdkApiVersion; }

    QJsonObject toManifestJson() const;
    static std::optional<TileExtension> fromManifestJson(const QJsonObject &obj, QString *error = nullptr);

    static bool isValidId(const QString &id);
    static bool isValidRelativePath(const QString &relPath);
    static QStringList allPermissions();
    static QString permissionLabel(const QString &perm);
    static bool isDangerousPermission(const QString &perm);

    // 区间采样查询（支持 C++ 侧 min-max 降采样，供自定义示波/趋势控件高效拉取大数据段）
    static QJsonObject queryChannelRange(const ChannelStore *store,
                                         const QJsonValue &nameOrIndex,
                                         qint64 fromFrame = -1,
                                         qint64 count = 5000,
                                         int targetPoints = 1000);
};

// 管理用户自定义工作台控件（默认托管目录 AppDataLocation/custom-tiles/<id>/）：
// - 外部开发目录热监听（linkDevFolder / createExternalDevProject）：VS Code 等修改保存后自动刷新工作台控件；
// - 独立托管与导入隔离（importPackage / importFromFolder / adoptDevFolder）：导入后拷贝进软件托管目录，
//   完全脱离原文件/原目录影响；
// - 工作台联动打包辅助（exportPackageToJson / importPackageJson / referencedCustomTileIds）。
class TileExtensionStore : public QObject
{
    Q_OBJECT

public:
    explicit TileExtensionStore(const QString &rootDir = QString(), QObject *parent = nullptr);

    QString rootDir() const { return m_rootDir; }
    const QList<TileExtension> &extensions() const { return m_extensions; }
    std::optional<TileExtension> find(const QString &id) const;  // 也找扩展提供的
    bool contains(const QString &id) const;

    // 扩展(#9)提供的控件：只在内存里，不写进控件目录、不进开发工作室，扩展重新加载时整批换掉
    void setProvided(const QList<TileExtension> &tiles);
    const QList<TileExtension> &provided() const { return m_provided; }
    bool isProvided(const QString &id) const;
    // 布局里存的控件 ID → 现在该用的：被扩展控件取代(replaces)且用户没有这个控件时，换成扩展控件的 ID
    QString resolveId(const QString &id) const;
    // 添加控件的列表用：用户自己的控件 + 扩展提供的
    QList<TileExtension> allTiles() const { return m_extensions + m_provided; }

    void reload();
    bool installOrUpdate(const TileExtension &ext,
                         const QMap<QString, QByteArray> &extraFiles = {},
                         QString *error = nullptr);
    bool remove(const QString &id, QString *error = nullptr);

    // 外部开发目录热监听与托管切换
    bool linkDevFolder(const QString &externalDir, QString *linkedId = nullptr, QString *error = nullptr);
    bool createExternalDevProject(const QString &targetDir, const TileExtension &tpl, QString *error = nullptr);
    bool importFromFolder(const QString &externalDir, QString *installedId = nullptr, QString *error = nullptr);
    bool adoptDevFolder(const QString &id, QString *error = nullptr);
    bool unlinkDevFolder(const QString &id, QString *error = nullptr);

    // .velixtile 单文件导入导出与工作台联动 JSON 编解码
    QJsonObject exportPackageToJson(const QString &id, QString *error = nullptr) const;
    bool exportPackage(const QString &id, const QString &filePath, QString *error = nullptr) const;
    static bool parsePackageJson(const QJsonObject &pkg,
                                 TileExtension *out,
                                 QMap<QString, QByteArray> *extraFiles = nullptr,
                                 QString *error = nullptr);
    static bool parsePackage(const QString &filePath,
                             TileExtension *out,
                             QMap<QString, QByteArray> *extraFiles = nullptr,
                             QString *error = nullptr);
    bool importPackageJson(const QJsonObject &pkg, QString *installedId = nullptr, QString *error = nullptr);
    bool importPackage(const QString &filePath, QString *installedId = nullptr, QString *error = nullptr);

    // 扫描工作台保存 JSON 中引用的全部 custom:<id> 去重列表
    static QStringList referencedCustomTileIds(const QJsonObject &workspaceLayout);

    // 内置起始模板："gauge" | "dashboard" | "blank"
    static TileExtension createStarterTemplate(const QString &id, const QString &name, const QString &kind);

    // TypeScript 类型声明文件（velix.d.ts），写入外部开发目录后 VS Code 可获完整 API 智能补全
    static QString sdkTypeDefinitions();
    static bool ensureTypeDefinitionsInDir(const QString &dirPath, QString *error = nullptr);

signals:
    void changed();
    void extensionUpserted(const QString &id);
    void extensionRemoved(const QString &id);

private:
    QString extensionDir(const QString &id) const;
    QString devLinksFilePath() const;
    QMap<QString, QString> loadDevLinks() const;
    bool saveDevLinks(const QMap<QString, QString> &links, QString *error = nullptr) const;
    static std::optional<TileExtension> loadFromDirectory(const QString &dirPath,
                                                          QMap<QString, QByteArray> *allExtraFiles = nullptr,
                                                          QString *error = nullptr);
    void syncWatcher();
    void scheduleWatchReload(const QString &changedPath);
    void processDirtyLinkedExtensions();

    QString m_rootDir;
    QList<TileExtension> m_extensions;
    QList<TileExtension> m_provided;
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer *m_watchDebounce = nullptr;
    QSet<QString> m_dirtyLinkedIds;
    bool m_suppressWatch = false;
};
