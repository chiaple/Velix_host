#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

// 侧边栏应用级插件模型（.vxext）：
// 独立于工作台自定义控件（custom-tiles），专用于软件级扩展（如资料查询网页、校验计算、进制换算等调试工具）。
// 属于 velixcore（零 QtWidgets 依赖）。
struct AppPlugin
{
    QString id;
    QString name;
    QString shortTitle;  // 侧边栏标签页显示名（简短）
    QString version = QStringLiteral("1.0.0");
    QString author;
    QString category = QStringLiteral("实用工具");
    QString description;
    QString iconGlyph = QStringLiteral("🧩");
    QString iconPath;  // 若声明了 SVG/PNG 相对图标路径则优先用真实图标
    QString kind = QStringLiteral("web_app");  // "web_app" | "local_app"
    QString url;
    QString entry = QStringLiteral("index.html");
    QString html;
    QString userAgent = QStringLiteral("mobile");  // "mobile" | "desktop" | 自定义 UA
    QString homepage;
    QString dirPath;

    bool showNavBar = true;
    bool persistentSession = true;
    bool enabled = true;

    QStringList allowedDomains;
    QStringList permissions{QStringLiteral("network"), QStringLiteral("session:persist")};

    // 插件市场元数据（不写入本地核心运行逻辑）
    QString downloadUrl;
    QString sha256;
    bool builtInCatalog = false;

    bool isWebApp() const { return kind != QLatin1String("local_app"); }
    QString tabTitle() const;

    QJsonObject toManifestJson() const;
    static std::optional<AppPlugin> fromManifestJson(const QJsonObject &obj, QString *error = nullptr);

    static bool isValidId(const QString &id);
    static bool isValidRelativePath(const QString &relPath);
    static QStringList allPermissions();
    static QString permissionLabel(const QString &perm);
    static bool isDangerousPermission(const QString &perm);
    static bool isHostAllowed(const QString &host, const QStringList &allowedDomains);
};

// 侧边栏应用插件仓库与在线市场客户端（默认目录：AppDataLocation/app-plugins/<id>/）：
// - 管理内置推荐市场列表 + 远程 registry.json 拉取与 SHA-256 校验安装；
// - 支持 .vxext 单文件导出 / 导入、启用/停用、卸载，以及插件独立状态持久化；
// - 与工作台用户自定义控件完全隔离，采用独立沙盒与最小权限授权。
class AppPluginStore : public QObject
{
    Q_OBJECT

public:
    explicit AppPluginStore(const QString &rootDir = QString(), QObject *parent = nullptr);

    QString rootDir() const { return m_rootDir; }
    const QList<AppPlugin> &installed() const { return m_installed; }
    std::optional<AppPlugin> findInstalled(const QString &id) const;
    bool isInstalled(const QString &id) const;

    // 扩展(#9)提供的侧边栏面板：只在内存里，不写进插件目录、不在插件市场里列出，扩展重新加载时整批换掉
    void setProvided(const QList<AppPlugin> &plugins);
    const QList<AppPlugin> &provided() const { return m_provided; }
    // 先找装上的插件，再找扩展提供的面板
    std::optional<AppPlugin> find(const QString &id) const;

    void reload();
    bool installOrUpdate(const AppPlugin &plugin,
                         const QMap<QString, QByteArray> &extraFiles = {},
                         QString *error = nullptr);
    bool setEnabled(const QString &id, bool enabled, QString *error = nullptr);
    bool uninstall(const QString &id, QString *error = nullptr);
    // 以前内置推荐、后来撤下的插件(QQ、网易云音乐、B 站、番茄钟)：升级后卸掉已装的，只做一次
    // (记在设置里，之后用户自己导入同名插件不会再被删)。返回卸掉的插件名称
    QStringList removeRetiredBuiltIns();
    static QStringList retiredBuiltInIds();

    // 内置精选市场条目（可一键安装）
    static QList<AppPlugin> builtInCatalog();

    // .vxext 单文件打包导出 / 解析 / 导入
    QJsonObject exportPackageToJson(const QString &id, QString *error = nullptr) const;
    bool exportPackage(const QString &id, const QString &filePath, QString *error = nullptr) const;
    static bool parsePackageJson(const QJsonObject &pkg,
                                 AppPlugin *out,
                                 QMap<QString, QByteArray> *extraFiles = nullptr,
                                 QString *error = nullptr);
    static bool parsePackage(const QString &filePath,
                             AppPlugin *out,
                             QMap<QString, QByteArray> *extraFiles = nullptr,
                             QString *error = nullptr);
    bool importPackage(const QString &filePath, QString *installedId = nullptr, QString *error = nullptr);

    // 远程在线插件市场源（registry.json）
    QString registryUrl() const;
    void setRegistryUrl(const QString &url);
    bool fetchRemoteCatalog(const QString &url, QList<AppPlugin> *out, QString *error = nullptr, int timeoutMs = 10000);
    bool installFromRemote(const AppPlugin &entry, QString *error = nullptr, int timeoutMs = 20000);

    // 插件独立轻量状态存储（<rootDir>/<id>/state.json）
    QJsonObject loadPluginState(const QString &id) const;
    bool savePluginState(const QString &id, const QJsonObject &state, QString *error = nullptr) const;

signals:
    void changed();
    void pluginChanged(const QString &id);
    void pluginRemoved(const QString &id);

private:
    QString pluginDir(const QString &id) const;
    QString statePath(const QString &id) const;  // 无效 ID 返回空
    static std::optional<AppPlugin> loadFromDir(const QString &dirPath, QString *error = nullptr);

    QString m_rootDir;
    QList<AppPlugin> m_installed;
    QList<AppPlugin> m_provided;
};
