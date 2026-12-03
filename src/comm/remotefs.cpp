#include "comm/remotefs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>
#include <memory>

namespace {

// 在线路径统一成 "/a/b" 的样子：开头一个 "/"，结尾不带 "/"(根目录就是 "/")
QString normalizePath(const QString &path)
{
    QString p = QLatin1Char('/') + path.split(QLatin1Char('/'), Qt::SkipEmptyParts).join(QLatin1Char('/'));
    return p;
}

QString lastSegment(const QString &path)
{
    const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    return parts.isEmpty() ? QString() : parts.last();
}

}  // namespace

RemoteFs *RemoteFs::create(const RemoteConnection &connection, const QString &password, QObject *parent)
{
    if (connection.kind == QLatin1String("webdav"))
        return new WebDavFs(connection.url, connection.user, password, parent);
    return nullptr;
}

WebDavFs::WebDavFs(const QString &baseUrl, const QString &user, const QString &password, QObject *parent)
    : RemoteFs(parent)
    , m_net(new QNetworkAccessManager(this))
{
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
    std::stable_sort(items.begin(), items.end(), [](const RemoteItem &a, const RemoteItem &b) {
        if (a.isDir != b.isDir)
            return a.isDir;
        return a.name.localeAwareCompare(b.name) < 0;
    });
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

void WebDavFs::cancel()
{
    const auto replies = m_replies;
    for (const QPointer<QNetworkReply> &reply : replies)
        if (reply)
            reply->abort();
}
