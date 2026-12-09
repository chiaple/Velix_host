#pragma once

#include <QDateTime>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QNetworkRequest>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

#include "data/remoteconnections.h"

class QFile;
class QIODevice;
class QThread;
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
    // 把本机文件 localFile 上传到在线路径 path(含文件名)；已有同名文件会被覆盖，所在文件夹要已存在
    virtual void upload(const QString &localFile, const QString &path) = 0;
    // 读在线文件的一段(视频在线播放用)：从 offset 起最多 length 字节，结果用 rangeRead 返回，tag 原样带回。
    // 读到文件末尾时 data 比 length 短；total 是文件总大小(不知道是 -1)
    virtual void readRange(const QString &path, qint64 offset, qint64 length, quint64 tag) = 0;
    // 改动在线位置(文件区在线文件夹里的新建、删除、重命名)，结果都用 changed(path, error) 返回：
    // makeDir：建文件夹，上一级要已存在；已经有这个文件夹也算成功
    // remove：删除文件或文件夹(文件夹连里面的一起删)
    // rename：改名或移到别处(newPath 含新名字)，目标已存在时不覆盖、报错
    virtual void makeDir(const QString &path) = 0;
    virtual void remove(const QString &path, bool isDir) = 0;
    virtual void rename(const QString &path, const QString &newPath, bool isDir) = 0;
    virtual void cancel() {}

signals:
    void listed(const QString &path, const QList<RemoteItem> &items, const QString &error);
    void downloadProgress(const QString &path, qint64 received, qint64 total);
    void downloaded(const QString &path, const QString &localFile, const QString &error);
    void uploadProgress(const QString &path, qint64 sent, qint64 total);
    void uploaded(const QString &path, const QString &error);
    void rangeRead(quint64 tag, const QByteArray &data, qint64 total, const QString &error);
    void changed(const QString &path, const QString &error);
    // 云存储刷新了令牌：新的凭据(要存回连接，不然下次用旧的刷新令牌会失败)
    void credentialsChanged(const QString &secret);
};

// WebDAV：坚果云、Nextcloud、群晖等直接支持；百度、阿里等网盘可经 Alist 转成 WebDAV
class WebDavFs : public RemoteFs
{
    Q_OBJECT

public:
    WebDavFs(const QString &baseUrl, const QString &user, const QString &password, QObject *parent = nullptr);

    void list(const QString &path) override;
    void download(const QString &path, const QString &localFile) override;
    void upload(const QString &localFile, const QString &path) override;
    void readRange(const QString &path, qint64 offset, qint64 length, quint64 tag) override;
    void makeDir(const QString &path) override;
    void remove(const QString &path, bool isDir) override;
    void rename(const QString &path, const QString &newPath, bool isDir) override;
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

// 阻塞式的在线位置访问(SFTP、FTP：底层的库 / 协议都是一问一答地等)。只在 ThreadedRemoteFs 的后台线程里用，
// 同一个对象的函数不会同时被调用；连接可以留着给下一次用，断了下次再连
class BlockingRemote
{
public:
    virtual ~BlockingRemote() = default;
    virtual bool list(const QString &path, QList<RemoteItem> *items, QString *error) = 0;
    // 写到 out；progress 返回 false 表示取消
    virtual bool download(const QString &path, QIODevice *out,
                          const std::function<bool(qint64 received, qint64 total)> &progress, QString *error) = 0;
    // 从 in 读 size 字节写到在线路径 path(覆盖)；失败重试前会把 in 移回开头
    virtual bool upload(const QString &path, QIODevice *in, qint64 size,
                        const std::function<bool(qint64 sent, qint64 total)> &progress, QString *error) = 0;
    // 读一段(见 RemoteFs::readRange)。连续往后读时实现可以接着上次的传输读，不用每次重新打开
    virtual bool read(const QString &path, qint64 offset, qint64 length, QByteArray *data, qint64 *total,
                      QString *error) = 0;
    // 见 RemoteFs::makeDir / remove / rename
    virtual bool makeDir(const QString &path, QString *error) = 0;
    virtual bool remove(const QString &path, bool isDir, QString *error) = 0;
    virtual bool rename(const QString &path, const QString &newPath, QString *error) = 0;
};

class ThreadedRemoteWorker;

// 把 BlockingRemote 放到单独的线程里跑，对外跟 WebDavFs 一样是异步信号。
// 操作按顺序一个个做；销毁时不等正在做的那一步(连不上最多要等超时)，线程做完自己收尾
class ThreadedRemoteFs : public RemoteFs
{
    Q_OBJECT

public:
    // factory 在后台线程里调用，造出 BlockingRemote
    explicit ThreadedRemoteFs(std::function<std::unique_ptr<BlockingRemote>()> factory, QObject *parent = nullptr);
    ~ThreadedRemoteFs() override;

    void list(const QString &path) override;
    void download(const QString &path, const QString &localFile) override;
    void upload(const QString &localFile, const QString &path) override;
    void readRange(const QString &path, qint64 offset, qint64 length, quint64 tag) override;
    void makeDir(const QString &path) override;
    void remove(const QString &path, bool isDir) override;
    void rename(const QString &path, const QString &newPath, bool isDir) override;
    void cancel() override;

private:
    QThread *m_thread;
    ThreadedRemoteWorker *m_worker;
    std::shared_ptr<std::atomic_bool> m_cancel;
};

// HTTP 按段读(WebDAV、云存储共用)：带 Range 头发请求，跟着重定向走(跟过去不带 Authorization)。
// 服务器不认 Range 回了整个文件时，自己跳过前面的、够了就停。done 在 context 的线程里调用；
// status 是最后一个回复的 HTTP 状态码，出错时 body 是回复内容(给各家解析错误说明)
struct RemoteRangeResult
{
    QByteArray data;
    qint64 total = -1;
    int status = 0;
    QByteArray errorBody;
    QString networkError;  // 连不上之类(status 为 0)
    QUrl finalUrl;         // 跟过重定向后的最终地址(没重定向时为空)
    bool ok() const { return networkError.isEmpty() && (status == 200 || status == 206 || status == 416); }
};
void remoteHttpRange(QNetworkAccessManager *net, QNetworkRequest request, const QByteArray &verb, qint64 offset,
                     qint64 length, QObject *context, const std::function<void(const RemoteRangeResult &)> &done);

// 在线路径统一成 "/a/b"：开头一个 "/"，结尾不带 "/"(根目录就是 "/")
QString remoteNormalizePath(const QString &path);
// 服务器上的完整路径：basePath(连接地址里的路径部分，比如 /home/pi) + 在线路径
QString remoteJoinPath(const QString &basePath, const QString &path);
// 文件夹在前，然后按名字(本地化排序)
void remoteSortItems(QList<RemoteItem> *items);
