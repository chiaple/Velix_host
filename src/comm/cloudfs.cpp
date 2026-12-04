#include "comm/cloudfs.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QUrlQuery>

#include <memory>

namespace {

QString parentPath(const QString &path)
{
    const QString p = remoteNormalizePath(path);
    const int slash = p.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : p.left(slash);
}

QString encodedPath(const QString &path)
{
    QString out;
    for (const QString &part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        out += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(part));
    return out;
}

QUrl join(const QUrl &base, const QString &suffix)
{
    return QUrl(base.toString() + suffix, QUrl::TolerantMode);
}

}  // namespace

CloudFs::CloudFs(const OAuthProvider &provider, const QString &clientId, const QString &credentials,
                 const QString &siteUrl, QObject *parent)
    : RemoteFs(parent)
    , m_provider(provider)
    , m_clientId(clientId)
    , m_credentials(OAuthCredentials::fromString(credentials))
    , m_siteUrl(siteUrl)
    , m_net(new QNetworkAccessManager(this))
{
    qRegisterMetaType<RemoteItem>();
    qRegisterMetaType<QList<RemoteItem>>();
    m_ids.insert(QStringLiteral("/"), provider.kind == QLatin1String("box") ? QStringLiteral("0") : QStringLiteral("root"));
}

// ───────────────────────── 令牌、请求 ─────────────────────────

void CloudFs::withToken(const Done &done)
{
    if (m_credentials.accessValid()) {
        done(QString());
        return;
    }
    m_waitingToken.append(done);
    if (m_refreshing)
        return;
    m_refreshing = true;
    oauthRefresh(m_net, m_provider, m_clientId, m_credentials, this, [this](const OAuthCredentials &fresh, const QString &error) {
        m_refreshing = false;
        if (error.isEmpty()) {
            m_credentials = fresh;
            emit credentialsChanged(m_credentials.toString());
        }
        const QList<Done> waiting = std::exchange(m_waitingToken, {});
        for (const Done &d : waiting)
            d(error);
    });
}

QNetworkRequest CloudFs::request(const QUrl &url, bool auth) const
{
    QNetworkRequest r(url);
    if (auth)
        r.setRawHeader("Authorization", "Bearer " + m_credentials.accessToken.toUtf8());
    // 下载地址常重定向到别的服务器：自己跟，跟过去不带令牌
    r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    return r;
}

void CloudFs::track(QNetworkReply *reply)
{
    m_replies.append(reply);
    connect(reply, &QObject::destroyed, this, [this] { m_replies.removeAll(nullptr); });
}

void CloudFs::send(const std::function<QNetworkReply *()> &make, const std::function<void(QNetworkReply *)> &done,
                   bool retried)
{
    withToken([this, make, done, retried](const QString &error) {
        if (!error.isEmpty()) {
            done(nullptr);
            return;
        }
        QNetworkReply *reply = make();
        track(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, make, done, retried] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 401 && !retried) {
                m_credentials.expires = QDateTime();  // 令牌被拒：刷新后重发一次
                send(make, done, true);
                return;
            }
            done(reply);
        });
    });
}

QString CloudFs::errorMessage(int status, const QByteArray &body)
{
    const QJsonObject json = QJsonDocument::fromJson(body).object();
    QString detail;
    if (json.value("error").isObject())  // Graph、Google
        detail = json.value("error").toObject().value("message").toString();
    else if (json.contains("error_summary"))  // Dropbox
        detail = json.value("error_summary").toString();
    else if (json.contains("message"))  // Box
        detail = json.value("message").toString();
    if (status == 404 || detail.contains(QLatin1String("not_found")))
        return tr("在线位置中不存在该路径");
    if (status == 401)
        return tr("登录已过期，请在「编辑连接」中重新登录");
    if (status == 403)
        return detail.isEmpty() ? tr("没有访问权限") : tr("没有访问权限：%1").arg(detail);
    if (!detail.isEmpty())
        return detail;
    return status ? tr("服务器返回 HTTP %1").arg(status) : tr("无法连接服务器");
}

QByteArray CloudFs::dropboxArg(const QJsonObject &json)
{
    const QString text = QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
    QByteArray out;
    for (const QChar c : text) {
        if (c.unicode() < 0x80)
            out += char(c.unicode());
        else
            out += QStringLiteral("\\u%1").arg(uint(c.unicode()), 4, 16, QLatin1Char('0')).toLatin1();
    }
    return out;
}

// ───────────────────────── 解析 ─────────────────────────

QList<RemoteItem> CloudFs::parseGraph(const QJsonObject &json, const QString &basePath, QString *nextLink)
{
    QList<RemoteItem> items;
    for (const QJsonValue &value : json.value("value").toArray()) {
        const QJsonObject o = value.toObject();
        RemoteItem item;
        item.name = o.value("name").toString();
        item.path = remoteJoinPath(basePath, item.name);
        item.isDir = o.contains("folder") || o.contains("package");
        item.size = item.isDir ? -1 : qint64(o.value("size").toDouble(-1));
        item.modified = QDateTime::fromString(o.value("lastModifiedDateTime").toString(), Qt::ISODate);
        if (!item.name.isEmpty())
            items.append(item);
    }
    if (nextLink)
        *nextLink = json.value("@odata.nextLink").toString();
    return items;
}

QList<RemoteItem> CloudFs::parseGoogle(const QJsonObject &json, const QString &basePath, QHash<QString, QString> *ids,
                                       QString *nextPageToken)
{
    QList<RemoteItem> items;
    for (const QJsonValue &value : json.value("files").toArray()) {
        const QJsonObject o = value.toObject();
        const QString mime = o.value("mimeType").toString();
        const bool folder = mime == QLatin1String("application/vnd.google-apps.folder");
        // Google 文档、表格这类在线文件没有文件内容可下载：不列
        if (!folder && mime.startsWith(QLatin1String("application/vnd.google-apps.")))
            continue;
        RemoteItem item;
        item.name = o.value("name").toString();
        item.path = remoteJoinPath(basePath, item.name);
        item.isDir = folder;
        item.size = folder ? -1 : o.value("size").toString().toLongLong();
        item.modified = QDateTime::fromString(o.value("modifiedTime").toString(), Qt::ISODate);
        if (item.name.isEmpty())
            continue;
        if (ids)
            ids->insert(item.path, o.value("id").toString());
        items.append(item);
    }
    if (nextPageToken)
        *nextPageToken = json.value("nextPageToken").toString();
    return items;
}

QList<RemoteItem> CloudFs::parseDropbox(const QJsonObject &json, QString *cursor, bool *hasMore)
{
    QList<RemoteItem> items;
    for (const QJsonValue &value : json.value("entries").toArray()) {
        const QJsonObject o = value.toObject();
        const QString tag = o.value(".tag").toString();
        if (tag != QLatin1String("file") && tag != QLatin1String("folder"))
            continue;
        RemoteItem item;
        item.name = o.value("name").toString();
        item.path = remoteNormalizePath(o.value("path_display").toString());
        item.isDir = tag == QLatin1String("folder");
        item.size = item.isDir ? -1 : qint64(o.value("size").toDouble(-1));
        item.modified = QDateTime::fromString(o.value("server_modified").toString(), Qt::ISODate);
        items.append(item);
    }
    if (cursor)
        *cursor = json.value("cursor").toString();
    if (hasMore)
        *hasMore = json.value("has_more").toBool();
    return items;
}

QList<RemoteItem> CloudFs::parseBox(const QJsonObject &json, const QString &basePath, QHash<QString, QString> *ids,
                                    int *totalCount)
{
    QList<RemoteItem> items;
    for (const QJsonValue &value : json.value("entries").toArray()) {
        const QJsonObject o = value.toObject();
        const QString type = o.value("type").toString();
        if (type != QLatin1String("file") && type != QLatin1String("folder"))
            continue;  // web_link 等
        RemoteItem item;
        item.name = o.value("name").toString();
        item.path = remoteJoinPath(basePath, item.name);
        item.isDir = type == QLatin1String("folder");
        item.size = item.isDir ? -1 : qint64(o.value("size").toDouble(-1));
        item.modified = QDateTime::fromString(o.value("modified_at").toString(), Qt::ISODate);
        if (ids)
            ids->insert(item.path, o.value("id").toString());
        items.append(item);
    }
    if (totalCount)
        *totalCount = json.value("total_count").toInt();
    return items;
}

// ───────────────────────── 列目录 ─────────────────────────

void CloudFs::graphPrefix(const std::function<void(const QString &, const QString &)> &done)
{
    if (!m_drivePrefix.isEmpty()) {
        done(m_drivePrefix, QString());
        return;
    }
    if (m_provider.kind != QLatin1String("sharepoint")) {
        m_drivePrefix = m_provider.apiBase.toString() + QStringLiteral("/me/drive");
        done(m_drivePrefix, QString());
        return;
    }
    // SharePoint：站点地址 → 站点编号 → 它的默认文档库
    const QUrl site(m_siteUrl.trimmed());
    if (site.host().isEmpty()) {
        done({}, tr("请填写 SharePoint 站点地址"));
        return;
    }
    QString sitePath = site.path(QUrl::FullyEncoded);
    while (sitePath.endsWith(QLatin1Char('/')))
        sitePath.chop(1);
    const QUrl url = join(m_provider.apiBase, QStringLiteral("/sites/%1%2").arg(site.host(), sitePath.isEmpty() ? QString() : QLatin1Char(':') + sitePath));
    send([this, url] { return m_net->get(request(url)); }, [this, done](QNetworkReply *reply) {
        if (!reply) {
            done({}, tr("登录已过期，请在「编辑连接」中重新登录"));
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString id = QJsonDocument::fromJson(body).object().value("id").toString();
        if (status != 200 || id.isEmpty()) {
            done({}, errorMessage(status, body));
            return;
        }
        m_drivePrefix = m_provider.apiBase.toString() + QStringLiteral("/sites/") + id + QStringLiteral("/drive");
        done(m_drivePrefix, QString());
    });
}

QUrl CloudFs::graphItemUrl(const QString &prefix, const QString &path, const QString &suffix) const
{
    // /root/children、/root:/a/b:/children
    const QString p = remoteNormalizePath(path);
    if (p == QLatin1String("/"))
        return QUrl(prefix + QStringLiteral("/root") + (suffix.isEmpty() ? QString() : QLatin1Char('/') + suffix), QUrl::TolerantMode);
    return QUrl(prefix + QStringLiteral("/root:") + encodedPath(p) + (suffix.isEmpty() ? QStringLiteral(":") : QStringLiteral(":/") + suffix),
                QUrl::TolerantMode);
}

void CloudFs::resolveId(const QString &path, const std::function<void(const QString &, const QString &)> &done)
{
    const QString p = remoteNormalizePath(path);
    if (m_ids.contains(p)) {
        done(m_ids.value(p), QString());
        return;
    }
    // 不知道编号：把上一级列一遍(列的时候会记下编号)
    listFolder(parentPath(p), [this, p, done](const QList<RemoteItem> &, const QString &error) {
        if (!error.isEmpty())
            done({}, error);
        else if (m_ids.contains(p))
            done(m_ids.value(p), QString());
        else
            done({}, tr("在线位置中不存在该路径"));
    });
}

void CloudFs::listFolder(const QString &path, const ItemsDone &done)
{
    const QString base = remoteNormalizePath(path);
    auto items = std::make_shared<QList<RemoteItem>>();
    const QString kind = m_provider.kind;
    auto fail = [done](QNetworkReply *reply) {
        if (!reply) {
            done({}, tr("登录已过期，请在「编辑连接」中重新登录"));
            return true;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300)
            return false;
        done({}, reply->error() != QNetworkReply::NoError && status == 0 ? reply->errorString()
                                                                        : errorMessage(status, reply->readAll()));
        return true;
    };

    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=, this](const QString &prefix, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(QUrl)>>();
            *page = [=, this](const QUrl &url) {
                send([this, url] { return m_net->get(request(url)); }, [=](QNetworkReply *reply) {
                    if (fail(reply))
                        return;
                    QString next;
                    items->append(parseGraph(QJsonDocument::fromJson(reply->readAll()).object(), base, &next));
                    if (next.isEmpty())
                        done(*items, QString());
                    else
                        (*page)(QUrl(next));
                });
            };
            QUrl first = graphItemUrl(prefix, base, QStringLiteral("children"));
            QUrlQuery query;
            query.addQueryItem(QStringLiteral("$top"), QStringLiteral("1000"));
            first.setQuery(query);
            (*page)(first);
        });
    } else if (kind == QLatin1String("googledrive")) {
        resolveId(base, [=, this](const QString &id, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(QString)>>();
            *page = [=, this](const QString &token) {
                QUrl url = join(m_provider.apiBase, QStringLiteral("/files"));
                QUrlQuery query;
                query.addQueryItem(QStringLiteral("q"), QStringLiteral("'%1' in parents and trashed=false").arg(id));
                query.addQueryItem(QStringLiteral("fields"), QStringLiteral("nextPageToken,files(id,name,mimeType,size,modifiedTime)"));
                query.addQueryItem(QStringLiteral("pageSize"), QStringLiteral("1000"));
                query.addQueryItem(QStringLiteral("supportsAllDrives"), QStringLiteral("true"));
                query.addQueryItem(QStringLiteral("includeItemsFromAllDrives"), QStringLiteral("true"));
                if (!token.isEmpty())
                    query.addQueryItem(QStringLiteral("pageToken"), token);
                url.setQuery(query);
                send([this, url] { return m_net->get(request(url)); }, [=, this](QNetworkReply *reply) {
                    if (fail(reply))
                        return;
                    QString next;
                    items->append(parseGoogle(QJsonDocument::fromJson(reply->readAll()).object(), base, &m_ids, &next));
                    if (next.isEmpty())
                        done(*items, QString());
                    else
                        (*page)(next);
                });
            };
            (*page)(QString());
        });
    } else if (kind == QLatin1String("dropbox")) {
        auto page = std::make_shared<std::function<void(QString)>>();
        *page = [=, this](const QString &cursor) {
            const QUrl url = join(m_provider.apiBase, cursor.isEmpty() ? QStringLiteral("/files/list_folder")
                                                                       : QStringLiteral("/files/list_folder/continue"));
            const QJsonObject arg = cursor.isEmpty()
                                        ? QJsonObject{{"path", base == QLatin1String("/") ? QString() : base}, {"limit", 2000}}
                                        : QJsonObject{{"cursor", cursor}};
            const QByteArray body = QJsonDocument(arg).toJson(QJsonDocument::Compact);
            send([this, url, body] {
                QNetworkRequest r = request(url);
                r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
                return m_net->post(r, body);
            }, [=](QNetworkReply *reply) {
                if (fail(reply))
                    return;
                QString next;
                bool more = false;
                items->append(parseDropbox(QJsonDocument::fromJson(reply->readAll()).object(), &next, &more));
                if (more && !next.isEmpty())
                    (*page)(next);
                else
                    done(*items, QString());
            });
        };
        (*page)(QString());
    } else if (kind == QLatin1String("box")) {
        resolveId(base, [=, this](const QString &id, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(int)>>();
            *page = [=, this](int offset) {
                QUrl url = join(m_provider.apiBase, QStringLiteral("/folders/%1/items").arg(id));
                QUrlQuery query;
                query.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,type,name,size,modified_at"));
                query.addQueryItem(QStringLiteral("limit"), QStringLiteral("1000"));
                query.addQueryItem(QStringLiteral("offset"), QString::number(offset));
                url.setQuery(query);
                send([this, url] { return m_net->get(request(url)); }, [=, this](QNetworkReply *reply) {
                    if (fail(reply))
                        return;
                    int total = 0;
                    const QList<RemoteItem> got = parseBox(QJsonDocument::fromJson(reply->readAll()).object(), base, &m_ids, &total);
                    items->append(got);
                    const int nextOffset = offset + 1000;
                    if (!got.isEmpty() && nextOffset < total)
                        (*page)(nextOffset);
                    else
                        done(*items, QString());
                });
            };
            (*page)(0);
        });
    } else {
        done({}, tr("暂不支持此类型的连接"));
    }
}

void CloudFs::list(const QString &path)
{
    const QString requested = remoteNormalizePath(path);
    listFolder(requested, [this, requested](const QList<RemoteItem> &items, const QString &error) {
        QList<RemoteItem> sorted = items;
        remoteSortItems(&sorted);
        emit listed(requested, error.isEmpty() ? sorted : QList<RemoteItem>{}, error);
    });
}

// ───────────────────────── 下载 ─────────────────────────

void CloudFs::download(const QString &path, const QString &localFile)
{
    const QString remote = remoteNormalizePath(path);
    const QString kind = m_provider.kind;
    auto failed = [this, remote, localFile](const QString &error) { emit downloaded(remote, localFile, error); };

    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=, this](const QString &prefix, const QString &error) {
            if (!error.isEmpty())
                return failed(error);
            withToken([=, this](const QString &tokenError) {
                if (!tokenError.isEmpty())
                    return failed(tokenError);
                downloadTo(remote, localFile, request(graphItemUrl(prefix, remote, QStringLiteral("content"))), "GET", {});
            });
        });
    } else if (kind == QLatin1String("googledrive") || kind == QLatin1String("box")) {
        resolveId(remote, [=, this](const QString &id, const QString &error) {
            if (!error.isEmpty())
                return failed(error);
            withToken([=, this](const QString &tokenError) {
                if (!tokenError.isEmpty())
                    return failed(tokenError);
                QUrl url;
                if (kind == QLatin1String("googledrive")) {
                    url = join(m_provider.apiBase, QStringLiteral("/files/%1").arg(id));
                    url.setQuery(QStringLiteral("alt=media&supportsAllDrives=true"));
                } else {
                    url = join(m_provider.apiBase, QStringLiteral("/files/%1/content").arg(id));
                }
                downloadTo(remote, localFile, request(url), "GET", {});
            });
        });
    } else if (kind == QLatin1String("dropbox")) {
        withToken([=, this](const QString &tokenError) {
            if (!tokenError.isEmpty())
                return failed(tokenError);
            QNetworkRequest r = request(join(m_provider.contentBase, QStringLiteral("/files/download")));
            r.setRawHeader("Dropbox-API-Arg", dropboxArg({{"path", remote}}));
            r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain; charset=dropbox-cors-hack"));
            downloadTo(remote, localFile, r, "POST", {});
        });
    } else {
        failed(tr("暂不支持此类型的连接"));
    }
}

void CloudFs::downloadTo(const QString &path, const QString &localFile, const QNetworkRequest &req, const QByteArray &verb,
                         const QByteArray &body)
{
    QDir().mkpath(QFileInfo(localFile).absolutePath());
    auto file = std::make_shared<QFile>(localFile + QStringLiteral(".part"));
    if (!file->open(QIODevice::WriteOnly)) {
        emit downloaded(path, localFile, tr("无法写入本机文件：%1").arg(file->errorString()));
        return;
    }
    auto start = std::make_shared<std::function<void(QNetworkRequest, QByteArray, int)>>();
    *start = [=, this](const QNetworkRequest &r, const QByteArray &method, int hops) {
        QNetworkReply *reply = m_net->sendCustomRequest(r, method, body);
        track(reply);
        connect(reply, &QNetworkReply::readyRead, this, [reply, file] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 200 && status < 300)
                file->write(reply->readAll());
        });
        connect(reply, &QNetworkReply::downloadProgress, this, [this, reply, path](qint64 received, qint64 total) {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 200 && status < 300)
                emit downloadProgress(path, received, total);
        });
        connect(reply, &QNetworkReply::finished, this, [=, this] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 300 && status < 400 && hops < 5) {
                // 跟到真正的下载地址，不带令牌(那边是临时签名的地址)
                const QUrl location = reply->url().resolved(reply->header(QNetworkRequest::LocationHeader).toUrl());
                (*start)(request(location, false), "GET", hops + 1);
                return;
            }
            QString error;
            if (reply->error() == QNetworkReply::OperationCanceledError)
                error = tr("已取消");
            else if (status < 200 || status >= 300)
                error = status == 0 ? reply->errorString() : errorMessage(status, reply->readAll());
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
            emit downloaded(path, localFile, error);
        });
    };
    (*start)(req, verb, 0);
}

void CloudFs::cancel()
{
    const auto replies = m_replies;
    for (const QPointer<QNetworkReply> &reply : replies)
        if (reply)
            reply->abort();
}
