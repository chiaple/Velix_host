#include "comm/remotefs.h"
#include "comm/cloudfs.h"
#include "comm/ftpremote.h"
#include "comm/smbremote.h"
#ifdef VELIX_HAS_LIBSSH
#include "comm/sftpremote.h"
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>
#include <memory>

namespace {

QString normalizePath(const QString &path)
{
    return remoteNormalizePath(path);
}

QString lastSegment(const QString &path)
{
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    return parts.isEmpty() ? QString() : parts.last();
}

}  // namespace

QString remoteNormalizePath(const QString &path)
{
    return QLatin1Char('/') + path.split(QLatin1Char('/'), Qt::SkipEmptyParts).join(QLatin1Char('/'));
}

QString remoteJoinPath(const QString &basePath, const QString &path)
{
    const QString base = remoteNormalizePath(basePath);
    const QString rel = remoteNormalizePath(path);
    if (base == QLatin1String("/"))
        return rel;
    return rel == QLatin1String("/") ? base : base + rel;
}

void remoteSortItems(QList<RemoteItem> *items)
{
    std::stable_sort(items->begin(), items->end(), [](const RemoteItem &a, const RemoteItem &b) {
        if (a.isDir != b.isDir)
            return a.isDir;
        return a.name.localeAwareCompare(b.name) < 0;
    });
}

RemoteFs *RemoteFs::create(const RemoteConnection &connection, const QString &password, QObject *parent)
{
    if (connection.kind == QLatin1String("webdav"))
        return new WebDavFs(connection.url, connection.user, password, parent);
    if (connection.kind == QLatin1String("ftp")) {
        const RemoteConnection c = connection;
        return new ThreadedRemoteFs([c, password] { return std::unique_ptr<BlockingRemote>(new FtpRemote(c.url, c.user, password)); }, parent);
    }
    if (OAuthProvider::isOAuthKind(connection.kind))
        return new CloudFs(OAuthProvider::forKind(connection.kind), connection.clientId, password, connection.url, parent);
    if (connection.kind == QLatin1String("smb")) {
        const RemoteConnection c = connection;
        return new ThreadedRemoteFs([c, password] { return std::unique_ptr<BlockingRemote>(new SmbRemote(c.url, c.user, password)); }, parent);
    }
#ifdef VELIX_HAS_LIBSSH
    if (connection.kind == QLatin1String("sftp")) {
        const RemoteConnection c = connection;
        return new ThreadedRemoteFs([c, password] { return std::unique_ptr<BlockingRemote>(new SftpRemote(c.url, c.user, password)); }, parent);
    }
#endif
    return nullptr;
}

// ───────────────────────── 后台线程 ─────────────────────────

class ThreadedRemoteWorker : public QObject
{
    Q_OBJECT

public:
    ThreadedRemoteWorker(std::function<std::unique_ptr<BlockingRemote>()> factory, std::shared_ptr<std::atomic_bool> cancel)
        : m_factory(std::move(factory)), m_cancel(std::move(cancel)) {}

public slots:
    void list(const QString &path)
    {
        QList<RemoteItem> items;
        QString error;
        if (!backend(&error) || !m_backend->list(path, &items, &error))
            items.clear();
        if (m_cancel->load())
            error = tr("已取消");
        remoteSortItems(&items);
        emit listed(path, items, error);
    }

    void download(const QString &path, const QString &localFile)
    {
        QString error;
        QDir().mkpath(QFileInfo(localFile).absolutePath());
        QFile file(localFile + QStringLiteral(".part"));
        if (!file.open(QIODevice::WriteOnly)) {
            emit downloaded(path, localFile, tr("无法写入本机文件：%1").arg(file.errorString()));
            return;
        }
        bool ok = backend(&error);
        if (ok) {
            ok = m_backend->download(path, &file, [this, path](qint64 received, qint64 total) {
                emit downloadProgress(path, received, total);
                return !m_cancel->load();
            }, &error);
        }
        if (m_cancel->load()) {
            ok = false;
            error = tr("已取消");
        }
        if (ok && !file.flush()) {
            ok = false;
            error = tr("无法写入本机文件：%1").arg(file.errorString());
        }
        file.close();
        if (ok) {
            QFile::remove(localFile);
            if (!QFile::rename(file.fileName(), localFile)) {
                ok = false;
                error = tr("无法保存到本机：%1").arg(localFile);
            }
        }
        if (!ok) {
            QFile::remove(file.fileName());
            if (error.isEmpty())
                error = tr("下载失败");
        }
        emit downloaded(path, localFile, ok ? QString() : error);
    }

    void upload(const QString &localFile, const QString &path)
    {
        QFile file(localFile);
        if (!file.open(QIODevice::ReadOnly)) {
            emit uploaded(path, tr("无法读取本机文件：%1").arg(file.errorString()));
            return;
        }
        QString error;
        bool ok = backend(&error);
        if (ok) {
            ok = m_backend->upload(path, &file, file.size(), [this, path](qint64 sent, qint64 total) {
                emit uploadProgress(path, sent, total);
                return !m_cancel->load();
            }, &error);
        }
        if (m_cancel->load()) {
            ok = false;
            error = tr("已取消");
        }
        if (!ok && error.isEmpty())
            error = tr("上传失败");
        emit uploaded(path, ok ? QString() : error);
    }

    void readRange(const QString &path, qint64 offset, qint64 length, quint64 tag)
    {
        QByteArray data;
        qint64 total = -1;
        QString error;
        if (!backend(&error) || !m_backend->read(path, offset, length, &data, &total, &error)) {
            if (error.isEmpty())
                error = tr("读取失败");
            data.clear();
        }
        emit rangeRead(tag, data, total, error);
    }

    void makeDir(const QString &path)
    {
        QString error;
        if (backend(&error) && !m_backend->makeDir(path, &error) && error.isEmpty())
            error = tr("无法新建文件夹");
        emit changed(path, error);
    }

    void remove(const QString &path, bool isDir)
    {
        QString error;
        if (backend(&error) && !m_backend->remove(path, isDir, &error) && error.isEmpty())
            error = tr("无法删除");
        emit changed(path, error);
    }

    void rename(const QString &path, const QString &newPath)
    {
        QString error;
        if (backend(&error) && !m_backend->rename(path, newPath, &error) && error.isEmpty())
            error = tr("无法重命名");
        emit changed(path, error);
    }

signals:
    void listed(const QString &path, const QList<RemoteItem> &items, const QString &error);
    void downloadProgress(const QString &path, qint64 received, qint64 total);
    void downloaded(const QString &path, const QString &localFile, const QString &error);
    void uploadProgress(const QString &path, qint64 sent, qint64 total);
    void uploaded(const QString &path, const QString &error);
    void rangeRead(quint64 tag, const QByteArray &data, qint64 total, const QString &error);
    void changed(const QString &path, const QString &error);

private:
    bool backend(QString *error)
    {
        if (!m_backend)
            m_backend = m_factory();
        if (!m_backend && error)
            *error = tr("暂不支持此类型的连接");
        return m_backend != nullptr;
    }

    std::function<std::unique_ptr<BlockingRemote>()> m_factory;
    std::shared_ptr<std::atomic_bool> m_cancel;
    std::unique_ptr<BlockingRemote> m_backend;
};

ThreadedRemoteFs::ThreadedRemoteFs(std::function<std::unique_ptr<BlockingRemote>()> factory, QObject *parent)
    : RemoteFs(parent)
    , m_thread(new QThread)
    , m_cancel(std::make_shared<std::atomic_bool>(false))
{
    qRegisterMetaType<RemoteItem>();
    qRegisterMetaType<QList<RemoteItem>>();
    m_worker = new ThreadedRemoteWorker(std::move(factory), m_cancel);
    m_worker->moveToThread(m_thread);
    connect(m_worker, &ThreadedRemoteWorker::listed, this, &RemoteFs::listed);
    connect(m_worker, &ThreadedRemoteWorker::downloadProgress, this, &RemoteFs::downloadProgress);
    connect(m_worker, &ThreadedRemoteWorker::downloaded, this, &RemoteFs::downloaded);
    connect(m_worker, &ThreadedRemoteWorker::uploadProgress, this, &RemoteFs::uploadProgress);
    connect(m_worker, &ThreadedRemoteWorker::uploaded, this, &RemoteFs::uploaded);
    connect(m_worker, &ThreadedRemoteWorker::rangeRead, this, &RemoteFs::rangeRead);
    connect(m_worker, &ThreadedRemoteWorker::changed, this, &RemoteFs::changed);
    // 线程结束时删掉 worker(在它自己的线程里删，连接也在那里断开)和线程本身
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread->start();
}

ThreadedRemoteFs::~ThreadedRemoteFs()
{
    m_cancel->store(true);
    disconnect(m_worker, nullptr, this, nullptr);
    m_thread->quit();  // 正在做的那一步做完(或超时)线程就退出，不在这里等
}

void ThreadedRemoteFs::list(const QString &path)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "list", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)));
}

void ThreadedRemoteFs::download(const QString &path, const QString &localFile)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "download", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)),
                              Q_ARG(QString, localFile));
}

void ThreadedRemoteFs::upload(const QString &localFile, const QString &path)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "upload", Qt::QueuedConnection, Q_ARG(QString, localFile),
                              Q_ARG(QString, remoteNormalizePath(path)));
}

void ThreadedRemoteFs::readRange(const QString &path, qint64 offset, qint64 length, quint64 tag)
{
    QMetaObject::invokeMethod(m_worker, "readRange", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)),
                              Q_ARG(qint64, offset), Q_ARG(qint64, length), Q_ARG(quint64, tag));
}

void ThreadedRemoteFs::makeDir(const QString &path)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "makeDir", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)));
}

void ThreadedRemoteFs::remove(const QString &path, bool isDir)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "remove", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)),
                              Q_ARG(bool, isDir));
}

void ThreadedRemoteFs::rename(const QString &path, const QString &newPath, bool)
{
    m_cancel->store(false);
    QMetaObject::invokeMethod(m_worker, "rename", Qt::QueuedConnection, Q_ARG(QString, remoteNormalizePath(path)),
                              Q_ARG(QString, remoteNormalizePath(newPath)));
}

void ThreadedRemoteFs::cancel()
{
    m_cancel->store(true);
}

WebDavFs::WebDavFs(const QString &baseUrl, const QString &user, const QString &password, QObject *parent)
    : RemoteFs(parent)
    , m_net(new QNetworkAccessManager(this))
{
    // 30 秒没有收发任何数据就算断了(在线位置关了、网断了)，不然请求一直挂着
    m_net->setTransferTimeout(30000);
    QString base = baseUrl.trimmed();
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    m_base = base;
    const QString path = QUrl(base).path(QUrl::FullyDecoded);
    m_basePath = path == QLatin1String("/") ? QString() : path;
    if (!user.isEmpty() || !password.isEmpty())
        m_auth = "Basic " + (user + QLatin1Char(':') + password).toUtf8().toBase64();
    qRegisterMetaType<RemoteItem>();
    qRegisterMetaType<QList<RemoteItem>>();
}

QUrl WebDavFs::urlFor(const QString &path, bool dir) const
{
    QString encoded;
    for (const QString &part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        encoded += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(part));
    if (dir)
        encoded += QLatin1Char('/');
    if (encoded.isEmpty())
        encoded = QStringLiteral("/");
    return QUrl(m_base + encoded, QUrl::StrictMode);
}

QString WebDavFs::replyError(QNetworkReply *reply)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 401 || status == 403)
        return tr("用户名或密码不正确，或没有访问权限(HTTP %1)").arg(status);
    if (status == 404)
        return tr("在线位置中不存在该路径");
    if (status >= 400)
        return tr("服务器返回 HTTP %1").arg(status);
    if (reply->error() != QNetworkReply::NoError)
        return reply->errorString();
    return {};
}

void WebDavFs::list(const QString &path)
{
    const QString requested = normalizePath(path);
    QNetworkRequest request(urlFor(requested, true));
    request.setRawHeader("Depth", "1");
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/xml; charset=utf-8"));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    static const QByteArray body =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<d:propfind xmlns:d=\"DAV:\"><d:prop><d:resourcetype/><d:getcontentlength/><d:getlastmodified/>"
        "</d:prop></d:propfind>";
    QNetworkReply *reply = m_net->sendCustomRequest(request, "PROPFIND", body);
    m_replies.append(reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, requested] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        QList<RemoteItem> items;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status != 207 && status != 200)
            error = status ? replyError(reply) : reply->errorString();
        else
            items = parseMultiStatus(reply->readAll(), m_basePath, requested, &error);
        emit listed(requested, items, error);
    });
}

QList<RemoteItem> WebDavFs::parseMultiStatus(const QByteArray &xml, const QString &basePath,
                                            const QString &requestedPath, QString *error)
{
    QList<RemoteItem> items;
    QXmlStreamReader reader(xml);
    RemoteItem current;
    QString href;
    bool inResponse = false;
    const QString self = normalizePath(requestedPath);
    while (!reader.atEnd()) {
        reader.readNext();
        const bool dav = reader.namespaceUri() == QLatin1String("DAV:");
        if (reader.isStartElement() && dav) {
            const auto name = reader.name();
            if (name == QLatin1String("response")) {
                inResponse = true;
                current = RemoteItem{};
                href.clear();
            } else if (!inResponse) {
                continue;
            } else if (name == QLatin1String("href")) {
                href = reader.readElementText().trimmed();
            } else if (name == QLatin1String("collection")) {
                current.isDir = true;
            } else if (name == QLatin1String("getcontentlength")) {
                bool ok = false;
                const qint64 size = reader.readElementText().trimmed().toLongLong(&ok);
                if (ok)
                    current.size = size;
            } else if (name == QLatin1String("getlastmodified")) {
                current.modified = QDateTime::fromString(reader.readElementText().trimmed(), Qt::RFC2822Date);
            }
        } else if (reader.isEndElement() && dav && reader.name() == QLatin1String("response")) {
            inResponse = false;
            // href 可能是完整地址，也可能只有路径；都按解码后的路径算，去掉服务器地址里的路径部分
            QString path = QUrl(href).path(QUrl::FullyDecoded);
            if (!basePath.isEmpty() && path.startsWith(basePath))
                path = path.mid(basePath.size());
            path = normalizePath(path);
            if (href.isEmpty() || path == self)
                continue;
            current.path = path;
            current.name = lastSegment(path);
            if (current.isDir)
                current.size = -1;
            items.append(current);
        }
    }
    if (reader.hasError() && error)
        *error = tr("无法解析服务器的回复：%1").arg(reader.errorString());
    remoteSortItems(&items);
    return items;
}

void WebDavFs::download(const QString &path, const QString &localFile)
{
    const QString remote = normalizePath(path);
    QNetworkRequest request(urlFor(remote, false));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    QDir().mkpath(QFileInfo(localFile).absolutePath());
    auto file = std::make_shared<QFile>(localFile + QStringLiteral(".part"));
    if (!file->open(QIODevice::WriteOnly)) {
        emit downloaded(remote, localFile, tr("无法写入本机文件：%1").arg(file->errorString()));
        return;
    }
    QNetworkReply *reply = m_net->get(request);
    m_replies.append(reply);
    connect(reply, &QNetworkReply::readyRead, this, [reply, file] {
        // 只写成功的回复：出错时服务器回的是错误页面，不能当文件内容
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300)
            file->write(reply->readAll());
    });
    connect(reply, &QNetworkReply::downloadProgress, this, [this, remote](qint64 received, qint64 total) {
        emit downloadProgress(remote, received, total);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, remote, localFile] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError)
            error = replyError(reply);
        if (error.isEmpty()) {
            file->write(reply->readAll());
            if (!file->flush())
                error = tr("无法写入本机文件：%1").arg(file->errorString());
        }
        file->close();
        if (error.isEmpty()) {
            QFile::remove(localFile);
            if (!QFile::rename(file->fileName(), localFile))
                error = tr("无法保存到本机：%1").arg(localFile);
        }
        if (!error.isEmpty())
            QFile::remove(file->fileName());
        emit downloaded(remote, localFile, error);
    });
}

void WebDavFs::upload(const QString &localFile, const QString &path)
{
    const QString remote = normalizePath(path);
    auto *file = new QFile(localFile, this);
    if (!file->open(QIODevice::ReadOnly)) {
        emit uploaded(remote, tr("无法读取本机文件：%1").arg(file->errorString()));
        delete file;
        return;
    }
    QNetworkRequest request(urlFor(remote, false));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
    request.setHeader(QNetworkRequest::ContentLengthHeader, file->size());
    QNetworkReply *reply = m_net->put(request, file);
    file->setParent(reply);
    m_replies.append(reply);
    connect(reply, &QNetworkReply::uploadProgress, this, [this, remote](qint64 sent, qint64 total) {
        emit uploadProgress(remote, sent, total);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, remote] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status == 409)
            error = tr("在线位置中不存在目标文件夹");
        else if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError)
            error = replyError(reply);
        emit uploaded(remote, error);
    });
}

void WebDavFs::readRange(const QString &path, qint64 offset, qint64 length, quint64 tag)
{
    QNetworkRequest request(urlFor(normalizePath(path), false));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    remoteHttpRange(m_net, request, "GET", offset, length, this, [this, tag](const RemoteRangeResult &r) {
        QString error;
        if (!r.networkError.isEmpty())
            error = r.networkError;
        else if (r.status == 404)
            error = tr("在线位置中不存在该文件");
        else if (r.status == 401)
            error = tr("用户名或密码不正确");
        else if (!r.ok())
            error = tr("服务器返回 HTTP %1").arg(r.status);
        emit rangeRead(tag, error.isEmpty() ? r.data : QByteArray(), r.total, error);
    });
}

void WebDavFs::makeDir(const QString &path)
{
    const QString remote = normalizePath(path);
    QNetworkRequest request(urlFor(remote, true));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    QNetworkReply *reply = m_net->sendCustomRequest(request, "MKCOL");
    m_replies.append(reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, remote] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status == 405)
            error.clear();  // 已经有了
        else if (status == 409)
            error = tr("在线位置中不存在目标文件夹");
        else if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError)
            error = replyError(reply);
        emit changed(remote, error);
    });
}

void WebDavFs::remove(const QString &path, bool isDir)
{
    const QString remote = normalizePath(path);
    if (remote == QLatin1String("/")) {
        emit changed(remote, tr("不能删除在线位置的根目录"));
        return;
    }
    QNetworkRequest request(urlFor(remote, isDir));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    QNetworkReply *reply = m_net->sendCustomRequest(request, "DELETE");
    m_replies.append(reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, remote] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status == 404)
            error.clear();  // 在线已经没有了
        else if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError)
            error = replyError(reply);
        emit changed(remote, error);
    });
}

void WebDavFs::rename(const QString &path, const QString &newPath, bool isDir)
{
    const QString remote = normalizePath(path);
    QNetworkRequest request(urlFor(remote, isDir));
    if (!m_auth.isEmpty())
        request.setRawHeader("Authorization", m_auth);
    request.setRawHeader("Destination", urlFor(normalizePath(newPath), isDir).toEncoded());
    request.setRawHeader("Overwrite", "F");
    QNetworkReply *reply = m_net->sendCustomRequest(request, "MOVE");
    m_replies.append(reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, remote] {
        reply->deleteLater();
        m_replies.removeAll(reply);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() == QNetworkReply::OperationCanceledError)
            error = tr("已取消");
        else if (status == 412)
            error = tr("在线位置中已有同名的文件或文件夹");
        else if (status == 409)
            error = tr("在线位置中不存在目标文件夹");
        else if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError)
            error = replyError(reply);
        emit changed(remote, error);
    });
}

void WebDavFs::cancel()
{
    const auto replies = m_replies;
    for (const QPointer<QNetworkReply> &reply : replies)
        if (reply)
            reply->abort();
}

void remoteHttpRange(QNetworkAccessManager *net, QNetworkRequest request, const QByteArray &verb, qint64 offset,
                     qint64 length, QObject *context, const std::function<void(const RemoteRangeResult &)> &done)
{
    request.setRawHeader("Range", "bytes=" + QByteArray::number(offset) + '-' + QByteArray::number(offset + length - 1));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    struct State
    {
        RemoteRangeResult result;
        qint64 skip = 0;  // 服务器回了整个文件(200)：还要跳过多少
        bool whole = false;
        bool finished = false;
    };
    auto start = std::make_shared<std::function<void(QNetworkRequest, QByteArray, int)>>();
    *start = [=](const QNetworkRequest &req, const QByteArray &method, int hops) {
        auto state = std::make_shared<State>();
        QNetworkReply *reply = net->sendCustomRequest(req, method);
        auto finish = [=] {
            if (state->finished)
                return;
            state->finished = true;
            auto keep = std::move(*start);  // 断开自己引用自己
            done(state->result);
        };
        QObject::connect(reply, &QNetworkReply::metaDataChanged, context, [=] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            state->result.status = status;
            const QByteArray range = reply->rawHeader("Content-Range");  // bytes 0-99/1234 或 bytes */1234
            const int slash = range.lastIndexOf('/');
            if (slash >= 0 && range.mid(slash + 1) != "*")
                state->result.total = range.mid(slash + 1).toLongLong();
            if (status == 200) {
                state->whole = true;
                state->skip = offset;
                const QVariant len = reply->header(QNetworkRequest::ContentLengthHeader);
                if (len.isValid())
                    state->result.total = len.toLongLong();
            }
        });
        QObject::connect(reply, &QNetworkReply::readyRead, context, [=] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status != 200 && status != 206)
                return;  // 错误页面、重定向：留到 finished 里读
            QByteArray chunk = reply->readAll();
            if (state->whole && state->skip > 0) {
                const qint64 drop = qMin<qint64>(state->skip, chunk.size());
                chunk.remove(0, drop);
                state->skip -= drop;
            }
            if (state->result.data.isEmpty() && length > 0 && length <= 8 * 1024 * 1024)
                state->result.data.reserve(int(length));
            state->result.data += chunk;
            // 仅在服务器忽略 Range 返回整个文件(200)或超出请求长度时才提前中止；
            // 正常的 206 让 reply 自然完成，保留 HTTP Keep-Alive 连接复用，避免每块重新握手 TCP / TLS
            if ((state->whole && state->result.data.size() >= length) || state->result.data.size() > length) {
                state->result.data.truncate(length);
                state->result.status = 206;
                if (hops > 0)
                    state->result.finalUrl = req.url();
                finish();
                reply->abort();  // 够了：不再要剩下的
                reply->deleteLater();
            }
        });
        QObject::connect(reply, &QNetworkReply::finished, context, [=] {
            reply->deleteLater();
            if (state->finished)
                return;
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            state->result.status = status;
            if (status >= 300 && status < 400 && hops < 5) {
                const QUrl target = req.url().resolved(reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl());
                QNetworkRequest next(req);
                next.setUrl(target);
                next.setRawHeader("Authorization", QByteArray());  // 跳到别的服务器：不带令牌
                (*start)(next, method == "POST" ? QByteArray("GET") : method, hops + 1);
                return;
            }
            if (status == 200 || status == 206) {
                QByteArray rest = reply->readAll();
                if (state->whole && state->skip > 0) {
                    const qint64 drop = qMin<qint64>(state->skip, rest.size());
                    rest.remove(0, drop);
                    state->skip -= drop;
                }
                state->result.data += rest;
                state->result.data.truncate(length);
                if (hops > 0)
                    state->result.finalUrl = req.url();
            } else if (status == 416) {
                state->result.data.clear();  // 从文件末尾之后开始读：没有数据
            } else {
                state->result.errorBody = reply->readAll();
                if (status == 0)
                    state->result.networkError = reply->errorString();
            }
            finish();
        });
    };
    (*start)(request, verb, 0);
}

#include "remotefs.moc"
