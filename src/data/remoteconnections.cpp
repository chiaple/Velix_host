#include "data/remoteconnections.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

#include <memory>

#include "ai/secretstore.h"

namespace {

std::unique_ptr<QSettings> openSettings(const QString &file)
{
    if (file.isEmpty())
        return std::make_unique<QSettings>();
    return std::make_unique<QSettings>(file, QSettings::IniFormat);
}

const QString kConnectionsKey = QStringLiteral("remote/connections");

}  // namespace

QStringList RemoteConnection::supportedKinds()
{
    static const QStringList cloud{QStringLiteral("onedrive"), QStringLiteral("sharepoint"), QStringLiteral("googledrive"),
                                   QStringLiteral("dropbox"), QStringLiteral("box")};
#ifdef VELIX_HAS_LIBSSH
    return QStringList{QStringLiteral("webdav"), QStringLiteral("ftp"), QStringLiteral("sftp"), QStringLiteral("smb")} + cloud;
#else
    return QStringList{QStringLiteral("webdav"), QStringLiteral("ftp"), QStringLiteral("smb")} + cloud;
#endif
}

QJsonObject RemoteConnection::toJson() const
{
    QJsonObject json{{"id", id}, {"kind", kind}, {"name", name}, {"url", url}, {"user", user}};
    if (!clientId.isEmpty())
        json.insert("clientId", clientId);
    return json;
}

RemoteConnection RemoteConnection::fromJson(const QJsonObject &json)
{
    RemoteConnection c;
    c.id = json.value("id").toString();
    c.kind = json.value("kind").toString();
    c.name = json.value("name").toString();
    c.url = json.value("url").toString();
    c.user = json.value("user").toString();
    c.clientId = json.value("clientId").toString();
    return c;
}

RemoteRef RemoteRef::parse(const QString &text)
{
    const int colon = text.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return {};
    RemoteRef ref{text.left(colon), text.mid(colon + 1)};
    return ref.isValid() ? ref : RemoteRef{};
}

RemoteConnectionStore::RemoteConnectionStore(const QString &settingsFile, QObject *parent)
    : QObject(parent)
    , m_settingsFile(settingsFile)
{
    load();
}

std::optional<RemoteConnection> RemoteConnectionStore::find(const QString &id) const
{
    for (const RemoteConnection &c : m_connections)
        if (c.id == id)
            return c;
    return std::nullopt;
}

QString RemoteConnectionStore::save(RemoteConnection connection, const QString &password, bool keepPassword)
{
    if (connection.id.isEmpty())
        connection.id = QUuid::createUuid().toString(QUuid::Id128).left(12);
    bool replaced = false;
    for (RemoteConnection &c : m_connections) {
        if (c.id == connection.id) {
            c = connection;
            replaced = true;
        }
    }
    if (!replaced)
        m_connections.append(connection);

    if (!(keepPassword && password.isEmpty()))
        writePassword(connection.id, password);
    persist();
    emit changed();
    return connection.id;
}

void RemoteConnectionStore::updatePassword(const QString &id, const QString &password)
{
    if (find(id))
        writePassword(id, password);
}

void RemoteConnectionStore::writePassword(const QString &id, const QString &password)
{
    // 跟 AI 的 API Key 一样：Windows 存凭据管理器，其他系统存本机设置文件
    auto settings = openSettings(m_settingsFile);
    const QString key = QStringLiteral("remote/secret/") + id;
    if (m_settingsFile.isEmpty() && Ai::SecretStore::preferred()
        && (password.isEmpty() ? Ai::SecretStore::remove(secretName(id)) : Ai::SecretStore::write(secretName(id), password))) {
        settings->remove(key);
    } else if (password.isEmpty()) {
        settings->remove(key);
    } else {
        settings->setValue(key, password);
    }
}

void RemoteConnectionStore::remove(const QString &id)
{
    for (int i = m_connections.size() - 1; i >= 0; --i)
        if (m_connections.at(i).id == id)
            m_connections.removeAt(i);
    auto settings = openSettings(m_settingsFile);
    settings->remove(QStringLiteral("remote/secret/") + id);
    if (m_settingsFile.isEmpty() && Ai::SecretStore::preferred())
        Ai::SecretStore::remove(secretName(id));
    persist();
    emit changed();
}

QString RemoteConnectionStore::password(const QString &id) const
{
    if (m_settingsFile.isEmpty() && Ai::SecretStore::preferred()) {
        QString secret;
        if (Ai::SecretStore::read(secretName(id), &secret))
            return secret;
    }
    auto settings = openSettings(m_settingsFile);
    return settings->value(QStringLiteral("remote/secret/") + id).toString();
}

QString RemoteConnectionStore::cacheRoot()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("remote-cache"));
}

QString RemoteConnectionStore::cachePath(const RemoteRef &ref, const QString &root)
{
    if (!ref.isValid())
        return {};
    // 去掉 ".."：在线路径来自服务器，不能让它写到缓存目录外面
    QStringList parts;
    for (const QString &part : ref.path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        if (part != QLatin1String("..") && part != QLatin1String("."))
            parts.append(part);
    return QDir(root).filePath(ref.connectionId + QLatin1Char('/') + parts.join(QLatin1Char('/')));
}

void RemoteConnectionStore::load()
{
    auto settings = openSettings(m_settingsFile);
    const QJsonArray array = QJsonDocument::fromJson(settings->value(kConnectionsKey).toByteArray()).array();
    m_connections.clear();
    for (const QJsonValue &value : array) {
        const RemoteConnection c = RemoteConnection::fromJson(value.toObject());
        if (!c.id.isEmpty())
            m_connections.append(c);
    }
}

void RemoteConnectionStore::persist() const
{
    QJsonArray array;
    for (const RemoteConnection &c : m_connections)
        array.append(c.toJson());
    auto settings = openSettings(m_settingsFile);
    settings->setValue(kConnectionsKey, QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QString RemoteConnectionStore::secretName(const QString &id) const
{
    return QStringLiteral("Velix/remote/") + id;
}
