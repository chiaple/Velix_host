#pragma once

#include <QDateTime>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QString>

#include "data/remoteconnections.h"

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// 在线位置里的一项(文件或文件夹)
struct RemoteItem
{
    QString name;
    QString path;  // 在线路径，从 "/" 开始；文件夹不带末尾的 "/"
    bool isDir = false;
    qint64 size = -1;  // 不知道是 -1
    QDateTime modified;
};
Q_DECLARE_METATYPE(RemoteItem)

// 访问一个在线位置：列出文件夹、下载文件。都是异步的，结果用信号返回。
// 每种协议一个子类；create 按连接的种类造对应的，暂不支持的种类返回 nullptr
class RemoteFs : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;
    static RemoteFs *create(const RemoteConnection &connection, const QString &password, QObject *parent = nullptr);

    virtual void list(const QString &path) = 0;
    // 下载到 localFile(先写到 .part 再改名，下载失败不会留下半个文件)；目录不存在会先建
    virtual void download(const QString &path, const QString &localFile) = 0;
    virtual void cancel() {}

signals:
    void listed(const QString &path, const QList<RemoteItem> &items, const QString &error);
    void downloadProgress(const QString &path, qint64 received, qint64 total);
    void downloaded(const QString &path, const QString &localFile, const QString &error);
};

// WebDAV：坚果云、Nextcloud、群晖等直接支持；百度、阿里等网盘可经 Alist 转成 WebDAV
class WebDavFs : public RemoteFs
{
    Q_OBJECT

public:
    WebDavFs(const QString &baseUrl, const QString &user, const QString &password, QObject *parent = nullptr);

    void list(const QString &path) override;
    void download(const QString &path, const QString &localFile) override;
    void cancel() override;

    // 解析 PROPFIND 的回复(multistatus XML)。basePath 是服务器地址里的路径部分(比如 /dav)，
    // 用它把 href 换成在线路径；requestedPath 那一项(文件夹自己)不算在结果里
    static QList<RemoteItem> parseMultiStatus(const QByteArray &xml, const QString &basePath,
                                              const QString &requestedPath, QString *error = nullptr);

private:
    QNetworkAccessManager *m_net;
    QString m_base;  // 不带末尾 "/"
    QString m_basePath;
    QByteArray m_auth;
    QList<QPointer<QNetworkReply>> m_replies;

    QUrl urlFor(const QString &path, bool dir) const;
    static QString replyError(QNetworkReply *reply);
};
