#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

// 文件区的在线位置(#10)：网盘、WebDAV、SFTP、FTP、SMB……一个连接 = 种类 + 地址 + 账号。
// 连接跟文件区一样属于这台电脑，不随方案或配置导出。密码 / 令牌不进 JSON：
// Windows 存凭据管理器，其他系统存本机设置文件(跟 AI 的 API Key 一样)
struct RemoteConnection
{
    QString id;
    QString kind;  // 见 kinds()：webdav、sftp、ftp、smb、onedrive……
    QString name;  // 列表里显示的名字，比如"坚果云"
    QString url;   // 服务器地址，比如 https://dav.jianguoyun.com/dav/
    QString user;
    QString clientId;  // 云存储：注册的应用 ID(Client ID)

    // 已经能用的种类(界面上其余的显示为暂不支持)
    static QStringList supportedKinds();
    bool isSupported() const { return supportedKinds().contains(kind); }

    QJsonObject toJson() const;
    static RemoteConnection fromJson(const QJsonObject &json);
};

// 在线文件在文件区里的来源：连接编号 + 在线路径，存成 "<连接编号>:<路径>"
struct RemoteRef
{
    QString connectionId;
    QString path;
    bool isValid() const { return !connectionId.isEmpty() && path.startsWith(QLatin1Char('/')); }
    QString toString() const { return isValid() ? connectionId + QLatin1Char(':') + path : QString(); }
    static RemoteRef parse(const QString &text);
};

// 所有在线位置连接。存在 QSettings 的 remote/connections(JSON)；settingsFile 非空时存在那个文件里(测试用)
class RemoteConnectionStore : public QObject
{
    Q_OBJECT

public:
    explicit RemoteConnectionStore(const QString &settingsFile = QString(), QObject *parent = nullptr);

    const QList<RemoteConnection> &connections() const { return m_connections; }
    std::optional<RemoteConnection> find(const QString &id) const;

    // 新增(没有编号就分配)或按编号更新。password 为空且 keepPassword 为 true 时保留原来的密码
    QString save(RemoteConnection connection, const QString &password, bool keepPassword = false);
    void remove(const QString &id);  // 连同密码一起删
    QString password(const QString &id) const;
    // 只换密码 / 凭据，不改连接、不发 changed(云存储刷新令牌后存回)
    void updatePassword(const QString &id, const QString &password);

    // 在线文件缓存到本机的位置：缓存目录/<连接编号>/<在线路径>
    static QString cacheRoot();
    static QString cachePath(const RemoteRef &ref, const QString &root = cacheRoot());

signals:
    void changed();

private:
    QString m_settingsFile;
    QList<RemoteConnection> m_connections;

    void load();
    void persist() const;
    QString secretName(const QString &id) const;
    void writePassword(const QString &id, const QString &password);
};
