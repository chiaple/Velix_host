#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>
#include <QPointer>
#include <QString>

#include <functional>

#include "comm/oauth.h"
#include "comm/remotefs.h"

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// 云存储(#10)：OneDrive / SharePoint(Microsoft Graph)、Google 云端硬盘、Dropbox、Box。
// 登录见 OAuthLogin；这里用访问令牌调各家的接口，令牌快过期时用刷新令牌换新的，并发 credentialsChanged 让界面存回。
// Google、Box 的接口按编号访问，按路径访问时一层层列出来找编号(结果缓存)
class CloudFs : public RemoteFs
{
    Q_OBJECT

public:
    // siteUrl：SharePoint 站点地址(比如 https://contoso.sharepoint.com/sites/team)，其他种类不用
    CloudFs(const OAuthProvider &provider, const QString &clientId, const QString &credentials,
            const QString &siteUrl = QString(), QObject *parent = nullptr);

    void list(const QString &path) override;
    void download(const QString &path, const QString &localFile) override;
    void upload(const QString &localFile, const QString &path) override;
    void readRange(const QString &path, qint64 offset, qint64 length, quint64 tag) override;
    void makeDir(const QString &path) override;
    void remove(const QString &path, bool isDir) override;
    void rename(const QString &path, const QString &newPath, bool isDir) override;
    void cancel() override;

    // 单元测试用：多大以上分块上传、每块多大(0 是各家的默认值)
    static void setUploadLimitsForTesting(qint64 simpleMax, qint64 chunk);

    // 各家列目录回复的解析(单元测试直接调)。basePath：列的是哪个文件夹
    static QList<RemoteItem> parseGraph(const QJsonObject &json, const QString &basePath, QString *nextLink);
    static QList<RemoteItem> parseGoogle(const QJsonObject &json, const QString &basePath,
                                         QHash<QString, QString> *ids, QString *nextPageToken);
    static QList<RemoteItem> parseDropbox(const QJsonObject &json, QString *cursor, bool *hasMore);
    static QList<RemoteItem> parseBox(const QJsonObject &json, const QString &basePath,
                                      QHash<QString, QString> *ids, int *totalCount);
    // 出错时各家回复里的说明
    static QString errorMessage(int status, const QByteArray &body);
    // Dropbox-API-Arg 头只能是 ASCII：非 ASCII 字符写成 \uXXXX
    static QByteArray dropboxArg(const QJsonObject &json);

private:
    using Done = std::function<void(const QString &error)>;
    using ItemsDone = std::function<void(const QList<RemoteItem> &items, const QString &error)>;

    OAuthProvider m_provider;
    QString m_clientId;
    OAuthCredentials m_credentials;
    QString m_siteUrl;
    QString m_drivePrefix;  // Graph：…/me/drive 或 …/sites/<id>/drive
    QNetworkAccessManager *m_net;
    struct CachedRangeUrl
    {
        QUrl url;
        QDateTime expires;
    };
    QHash<QString, QString> m_ids;  // Google、Box：在线路径 → 编号
    QHash<QString, CachedRangeUrl> m_rangeUrls;  // 重定向后的临时下载地址缓存，避免每块都多走一次 API
    QList<QPointer<QNetworkReply>> m_replies;
    QList<Done> m_waitingToken;
    bool m_refreshing = false;

    void withToken(const Done &done);
    QNetworkRequest request(const QUrl &url, bool auth = true) const;
    // 发请求，401 时刷新令牌重发一次。make 每次重新造请求(令牌换了)
    void send(const std::function<QNetworkReply *()> &make, const std::function<void(QNetworkReply *)> &done,
              bool retried = false);
    void track(QNetworkReply *reply);

    void listFolder(const QString &path, const ItemsDone &done);
    void graphPrefix(const std::function<void(const QString &prefix, const QString &error)> &done);
    void resolveId(const QString &path, const std::function<void(const QString &id, const QString &error)> &done);
    // 下载这个文件要发的请求(各家不一样；Google、Box 要先找编号)
    using ContentDone = std::function<void(const QNetworkRequest &request, const QByteArray &verb, const QString &error)>;
    void contentRequest(const QString &path, const ContentDone &done);
    void downloadTo(const QString &path, const QString &localFile, const QNetworkRequest &request,
                    const QByteArray &verb, const QByteArray &body);
    QUrl graphItemUrl(const QString &prefix, const QString &path, const QString &suffix) const;

    // 上传。finish 收尾(发 uploaded)；file 已打开
    using FilePtr = std::shared_ptr<QFile>;
    QString failure(QNetworkReply *reply) const;  // 成功返回空
    void watchProgress(QNetworkReply *reply, const QString &path, qint64 offset, qint64 total);
    void uploadGraph(const QString &path, const FilePtr &file, const Done &finish);
    void uploadDropbox(const QString &path, const FilePtr &file, const Done &finish);
    void uploadById(const QString &path, const FilePtr &file, const Done &finish);  // Google、Box
    void uploadGoogle(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                      const Done &finish);
    void uploadBox(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                   const Done &finish);
    // 改动之后：路径编号缓存里去掉这一项和它下面的
    void forget(const QString &path);
    // 发 JSON 请求(改动在线位置用)，done 拿到 failure(reply) 与回复；accept 里的状态码也算成功
    void sendJson(const QUrl &url, const QByteArray &verb, const QJsonObject &body, const QList<int> &accept,
                  const std::function<void(const QString &error, const QByteArray &reply, int status)> &done);
    void uploadBoxChunked(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                          const Done &finish);
};
