#include "comm/cloudfs.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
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

qint64 g_testSimpleMax = 0;
qint64 g_testChunk = 0;

QByteArray jsonBody(const QJsonObject &json)
{
    return QJsonDocument(json).toJson(QJsonDocument::Compact);
}

QByteArray shaDigest(const QByteArray &sha1)
{
    return "sha=" + sha1.toBase64();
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
    // 30 秒没有收发任何数据就算断了(在线位置关了、网断了)，不然请求一直挂着
    m_net->setTransferTimeout(30000);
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
        graphPrefix([=](const QString &prefix, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(QUrl)>>();
            *page = [=](const QUrl &url) {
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
        resolveId(base, [=](const QString &id, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(QString)>>();
            *page = [=](const QString &token) {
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
                send([this, url] { return m_net->get(request(url)); }, [=](QNetworkReply *reply) {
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
        *page = [=](const QString &cursor) {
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
        resolveId(base, [=](const QString &id, const QString &error) {
            if (!error.isEmpty()) {
                done({}, error);
                return;
            }
            auto page = std::make_shared<std::function<void(int)>>();
            *page = [=](int offset) {
                QUrl url = join(m_provider.apiBase, QStringLiteral("/folders/%1/items").arg(id));
                QUrlQuery query;
                query.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,type,name,size,modified_at"));
                query.addQueryItem(QStringLiteral("limit"), QStringLiteral("1000"));
                query.addQueryItem(QStringLiteral("offset"), QString::number(offset));
                url.setQuery(query);
                send([this, url] { return m_net->get(request(url)); }, [=](QNetworkReply *reply) {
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

void CloudFs::contentRequest(const QString &path, const ContentDone &done)
{
    const QString remote = remoteNormalizePath(path);
    const QString kind = m_provider.kind;
    auto failed = [done](const QString &error) { done(QNetworkRequest(), QByteArray(), error); };

    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=](const QString &prefix, const QString &error) {
            if (!error.isEmpty())
                return failed(error);
            withToken([=](const QString &tokenError) {
                if (!tokenError.isEmpty())
                    return failed(tokenError);
                done(request(graphItemUrl(prefix, remote, QStringLiteral("content"))), "GET", QString());
            });
        });
    } else if (kind == QLatin1String("googledrive") || kind == QLatin1String("box")) {
        resolveId(remote, [=](const QString &id, const QString &error) {
            if (!error.isEmpty())
                return failed(error);
            withToken([=](const QString &tokenError) {
                if (!tokenError.isEmpty())
                    return failed(tokenError);
                QUrl url;
                if (kind == QLatin1String("googledrive")) {
                    url = join(m_provider.apiBase, QStringLiteral("/files/%1").arg(id));
                    url.setQuery(QStringLiteral("alt=media&supportsAllDrives=true"));
                } else {
                    url = join(m_provider.apiBase, QStringLiteral("/files/%1/content").arg(id));
                }
                done(request(url), "GET", QString());
            });
        });
    } else if (kind == QLatin1String("dropbox")) {
        withToken([=](const QString &tokenError) {
            if (!tokenError.isEmpty())
                return failed(tokenError);
            QNetworkRequest r = request(join(m_provider.contentBase, QStringLiteral("/files/download")));
            r.setRawHeader("Dropbox-API-Arg", dropboxArg({{"path", remote}}));
            r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain; charset=dropbox-cors-hack"));
            done(r, "POST", QString());
        });
    } else {
        failed(tr("暂不支持此类型的连接"));
    }
}

void CloudFs::download(const QString &path, const QString &localFile)
{
    const QString remote = remoteNormalizePath(path);
    contentRequest(remote, [=](const QNetworkRequest &r, const QByteArray &verb, const QString &error) {
        if (!error.isEmpty())
            emit downloaded(remote, localFile, error);
        else
            downloadTo(remote, localFile, r, verb, {});
    });
}

void CloudFs::readRange(const QString &path, qint64 offset, qint64 length, quint64 tag)
{
    const QString remote = remoteNormalizePath(path);
    auto attempt = std::make_shared<std::function<void(bool)>>();
    *attempt = [=](bool retried) {
        contentRequest(remote, [=](const QNetworkRequest &r, const QByteArray &verb, const QString &error) {
            if (!error.isEmpty()) {
                auto keep = std::move(*attempt);
                emit rangeRead(tag, {}, -1, error);
                return;
            }
            remoteHttpRange(m_net, r, verb, offset, length, this, [=](const RemoteRangeResult &result) {
                if (result.status == 401 && !retried) {
                    m_credentials.expires = QDateTime();  // 令牌被拒：刷新后再读一次
                    (*attempt)(true);
                    return;
                }
                auto keep = std::move(*attempt);
                if (result.ok() && result.finalUrl.isValid())
                    m_rangeUrls.insert(remote, CachedRangeUrl{result.finalUrl, QDateTime::currentDateTimeUtc().addSecs(180)});
                QString e;
                if (!result.networkError.isEmpty())
                    e = result.networkError;
                else if (!result.ok())
                    e = errorMessage(result.status, result.errorBody);
                emit rangeRead(tag, e.isEmpty() ? result.data : QByteArray(), result.total, e);
            });
        });
    };

    const auto cached = m_rangeUrls.constFind(remote);
    if (cached != m_rangeUrls.constEnd() && cached->expires > QDateTime::currentDateTimeUtc()) {
        remoteHttpRange(m_net, request(cached->url, false), "GET", offset, length, this, [=](const RemoteRangeResult &result) {
            if (result.status == 401 || result.status == 403 || result.status == 404 || result.status == 410) {
                // 临时签名链接过期或失效：清缓存后走原路径重新获取
                m_rangeUrls.remove(remote);
                (*attempt)(false);
                return;
            }
            auto keep = std::move(*attempt);
            if (result.ok() && result.finalUrl.isValid())
                m_rangeUrls.insert(remote, CachedRangeUrl{result.finalUrl, QDateTime::currentDateTimeUtc().addSecs(180)});
            QString e;
            if (!result.networkError.isEmpty())
                e = result.networkError;
            else if (!result.ok())
                e = errorMessage(result.status, result.errorBody);
            emit rangeRead(tag, e.isEmpty() ? result.data : QByteArray(), result.total, e);
        });
        return;
    }
    (*attempt)(false);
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
    *start = [=](const QNetworkRequest &r, const QByteArray &method, int hops) {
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
        connect(reply, &QNetworkReply::finished, this, [=] {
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

// ───────────────────────── 新建、删除、重命名 ─────────────────────────

void CloudFs::forget(const QString &path)
{
    const QString p = remoteNormalizePath(path);
    const QString prefix = p + QLatin1Char('/');
    for (auto it = m_ids.begin(); it != m_ids.end();) {
        if (it.key() == p || it.key().startsWith(prefix))
            it = m_ids.erase(it);
        else
            ++it;
    }
    m_rangeUrls.remove(p);
}

void CloudFs::sendJson(const QUrl &url, const QByteArray &verb, const QJsonObject &body, const QList<int> &accept,
                       const std::function<void(const QString &, const QByteArray &, int)> &done)
{
    const QByteArray data = body.isEmpty() && verb == "DELETE" ? QByteArray() : jsonBody(body);
    send([=] {
        QNetworkRequest r = request(url);
        if (!data.isEmpty())
            r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        return m_net->sendCustomRequest(r, verb, data);
    }, [=](QNetworkReply *reply) {
        const int status = reply ? reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
        if (reply && accept.contains(status)) {
            done(QString(), reply->readAll(), status);
            return;
        }
        QString error = failure(reply);
        if (status == 409 && m_provider.kind != QLatin1String("dropbox"))  // Dropbox 的各种错误都是 409
            error = tr("在线位置中已有同名的文件或文件夹");
        done(error, error.isEmpty() ? reply->readAll() : QByteArray(), status);
    });
}

void CloudFs::makeDir(const QString &path)
{
    const QString remote = remoteNormalizePath(path);
    const QString parent = parentPath(remote);
    const QString name = remote.section(QLatin1Char('/'), -1);
    const Done finish = [this, remote](const QString &error) { emit changed(remote, error); };
    if (remote == QLatin1String("/"))
        return finish(QString());
    const QString kind = m_provider.kind;
    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=](const QString &prefix, const QString &error) {
            if (!error.isEmpty())
                return finish(error);
            // 409：已经有了
            sendJson(graphItemUrl(prefix, parent, QStringLiteral("children")), "POST",
                     {{"name", name}, {"folder", QJsonObject()}, {"@microsoft.graph.conflictBehavior", "fail"}}, {409},
                     [=](const QString &e, const QByteArray &, int) { finish(e); });
        });
    } else if (kind == QLatin1String("dropbox")) {
        sendJson(join(m_provider.apiBase, QStringLiteral("/files/create_folder_v2")), "POST",
                 {{"path", remote}, {"autorename", false}}, {}, [=](const QString &e, const QByteArray &, int) {
            finish(e.contains(QLatin1String("conflict/folder")) ? QString() : e);  // 已经有了
        });
    } else if (kind == QLatin1String("googledrive")) {
        listFolder(parent, [=](const QList<RemoteItem> &items, const QString &error) {
            if (!error.isEmpty())
                return finish(error == tr("在线位置中不存在该路径") ? tr("在线位置中不存在目标文件夹") : error);
            for (const RemoteItem &item : items)
                if (item.path == remote)
                    return finish(item.isDir ? QString() : tr("在线位置中已有同名文件"));
            QUrl url = join(m_provider.apiBase, QStringLiteral("/files"));
            url.setQuery(QStringLiteral("supportsAllDrives=true&fields=id"));
            sendJson(url, "POST",
                     {{"name", name}, {"mimeType", "application/vnd.google-apps.folder"}, {"parents", QJsonArray{m_ids.value(parent)}}},
                     {}, [=](const QString &e, const QByteArray &reply, int) {
                const QString id = QJsonDocument::fromJson(reply).object().value("id").toString();
                if (e.isEmpty() && !id.isEmpty())
                    m_ids.insert(remote, id);
                finish(e);
            });
        });
    } else if (kind == QLatin1String("box")) {
        resolveId(parent, [=](const QString &parentId, const QString &error) {
            if (!error.isEmpty())
                return finish(error == tr("在线位置中不存在该路径") ? tr("在线位置中不存在目标文件夹") : error);
            sendJson(join(m_provider.apiBase, QStringLiteral("/folders")), "POST",
                     {{"name", name}, {"parent", QJsonObject{{"id", parentId}}}}, {409},
                     [=](const QString &e, const QByteArray &reply, int) {
                const QString id = QJsonDocument::fromJson(reply).object().value("id").toString();
                if (e.isEmpty() && !id.isEmpty())
                    m_ids.insert(remote, id);
                finish(e);
            });
        });
    } else {
        finish(tr("暂不支持此类型的连接"));
    }
}

void CloudFs::remove(const QString &path, bool isDir)
{
    const QString remote = remoteNormalizePath(path);
    const Done finish = [this, remote](const QString &error) {
        if (error.isEmpty())
            forget(remote);
        emit changed(remote, error);
    };
    if (remote == QLatin1String("/"))
        return finish(tr("不能删除在线位置的根目录"));
    const QString kind = m_provider.kind;
    const auto byId = [=](const std::function<void(const QString &id)> &next) {
        resolveId(remote, [=](const QString &id, const QString &error) {
            if (error == tr("在线位置中不存在该路径"))
                return finish(QString());  // 在线已经没有了
            if (!error.isEmpty())
                return finish(error);
            next(id);
        });
    };
    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=](const QString &prefix, const QString &error) {
            if (!error.isEmpty())
                return finish(error);
            sendJson(graphItemUrl(prefix, remote, QString()), "DELETE", {}, {404},
                     [=](const QString &e, const QByteArray &, int) { finish(e); });
        });
    } else if (kind == QLatin1String("dropbox")) {
        sendJson(join(m_provider.apiBase, QStringLiteral("/files/delete_v2")), "POST", {{"path", remote}}, {},
                 [=](const QString &e, const QByteArray &, int) {
            finish(e == tr("在线位置中不存在该路径") ? QString() : e);  // 在线已经没有了
        });
    } else if (kind == QLatin1String("googledrive")) {
        // 移到回收站(云端硬盘里还能找回)，不直接删
        byId([=](const QString &id) {
            QUrl url = join(m_provider.apiBase, QStringLiteral("/files/") + id);
            url.setQuery(QStringLiteral("supportsAllDrives=true"));
            sendJson(url, "PATCH", {{"trashed", true}}, {404}, [=](const QString &e, const QByteArray &, int) { finish(e); });
        });
    } else if (kind == QLatin1String("box")) {
        byId([=](const QString &id) {
            QUrl url = join(m_provider.apiBase, (isDir ? QStringLiteral("/folders/") : QStringLiteral("/files/")) + id);
            if (isDir)
                url.setQuery(QStringLiteral("recursive=true"));
            sendJson(url, "DELETE", {}, {404}, [=](const QString &e, const QByteArray &, int) { finish(e); });
        });
    } else {
        finish(tr("暂不支持此类型的连接"));
    }
}

void CloudFs::rename(const QString &path, const QString &newPath, bool isDir)
{
    const QString remote = remoteNormalizePath(path);
    const QString target = remoteNormalizePath(newPath);
    const QString oldParent = parentPath(remote);
    const QString newParent = parentPath(target);
    const QString newName = target.section(QLatin1Char('/'), -1);
    const bool moving = oldParent != newParent;
    const Done finish = [this, remote, target](const QString &error) {
        if (error.isEmpty()) {
            forget(remote);
            forget(target);
        }
        emit changed(remote, error);
    };
    if (remote == QLatin1String("/") || target == QLatin1String("/"))
        return finish(tr("不能重命名在线位置的根目录"));
    const QString exists = tr("在线位置中已有同名的文件或文件夹");
    const QString kind = m_provider.kind;
    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        graphPrefix([=](const QString &prefix, const QString &error) {
            if (!error.isEmpty())
                return finish(error);
            QJsonObject body{{"name", newName}, {"@microsoft.graph.conflictBehavior", "fail"}};
            if (moving)
                body.insert("parentReference",
                            QJsonObject{{"path", newParent == QLatin1String("/") ? QStringLiteral("/drive/root:")
                                                                                 : QStringLiteral("/drive/root:") + newParent}});
            sendJson(graphItemUrl(prefix, remote, QString()), "PATCH", body, {},
                     [=](const QString &e, const QByteArray &, int) { finish(e); });
        });
    } else if (kind == QLatin1String("dropbox")) {
        sendJson(join(m_provider.apiBase, QStringLiteral("/files/move_v2")), "POST",
                 {{"from_path", remote}, {"to_path", target}, {"autorename", false}}, {},
                 [=](const QString &e, const QByteArray &, int status) {
            finish(status == 409 && e.contains(QLatin1String("conflict")) ? exists : e);
        });
    } else if (kind == QLatin1String("googledrive") || kind == QLatin1String("box")) {
        // 按编号访问：先看目标在不在，再找要改的、旧的上一级、新的上一级的编号
        listFolder(newParent, [=](const QList<RemoteItem> &items, const QString &error) {
            if (!error.isEmpty())
                return finish(error == tr("在线位置中不存在该路径") ? tr("在线位置中不存在目标文件夹") : error);
            for (const RemoteItem &item : items)
                if (item.path == target && target.compare(remote, Qt::CaseInsensitive) != 0)
                    return finish(exists);
            const QString newParentId = m_ids.value(newParent);
            resolveId(remote, [=](const QString &id, const QString &error2) {
                if (!error2.isEmpty())
                    return finish(error2);
                resolveId(oldParent, [=](const QString &oldParentId, const QString &error3) {
                    if (!error3.isEmpty())
                        return finish(error3);
                    if (kind == QLatin1String("googledrive")) {
                        QUrl url = join(m_provider.apiBase, QStringLiteral("/files/") + id);
                        QUrlQuery query;
                        query.addQueryItem(QStringLiteral("supportsAllDrives"), QStringLiteral("true"));
                        if (moving) {
                            query.addQueryItem(QStringLiteral("addParents"), newParentId);
                            query.addQueryItem(QStringLiteral("removeParents"), oldParentId);
                        }
                        url.setQuery(query);
                        sendJson(url, "PATCH", {{"name", newName}}, {}, [=](const QString &e, const QByteArray &, int) { finish(e); });
                    } else {
                        QJsonObject body{{"name", newName}};
                        if (moving)
                            body.insert("parent", QJsonObject{{"id", newParentId}});
                        const QUrl url = join(m_provider.apiBase, (isDir ? QStringLiteral("/folders/") : QStringLiteral("/files/")) + id);
                        sendJson(url, "PUT", body, {}, [=](const QString &e, const QByteArray &, int) { finish(e); });
                    }
                });
            });
        });
    } else {
        finish(tr("暂不支持此类型的连接"));
    }
}

void CloudFs::cancel()
{
    const auto replies = m_replies;
    for (const QPointer<QNetworkReply> &reply : replies)
        if (reply)
            reply->abort();
}

// ───────────────────────── 上传 ─────────────────────────

void CloudFs::setUploadLimitsForTesting(qint64 simpleMax, qint64 chunk)
{
    g_testSimpleMax = simpleMax;
    g_testChunk = chunk;
}

QString CloudFs::failure(QNetworkReply *reply) const
{
    if (!reply)
        return tr("登录已过期，请在「编辑连接」中重新登录");
    if (reply->error() == QNetworkReply::OperationCanceledError)
        return tr("已取消");
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 200 && status < 300)
        return {};
    if (status == 0 && reply->error() != QNetworkReply::NoError)
        return reply->errorString();
    return errorMessage(status, reply->readAll());
}

void CloudFs::watchProgress(QNetworkReply *reply, const QString &path, qint64 offset, qint64 total)
{
    connect(reply, &QNetworkReply::uploadProgress, this, [this, path, offset, total](qint64 sent, qint64) {
        emit uploadProgress(path, offset + sent, total);
    });
}

void CloudFs::upload(const QString &localFile, const QString &path)
{
    const QString remote = remoteNormalizePath(path);
    auto file = std::make_shared<QFile>(localFile);
    if (!file->open(QIODevice::ReadOnly)) {
        emit uploaded(remote, tr("无法读取本机文件：%1").arg(file->errorString()));
        return;
    }
    if (remote == QLatin1String("/")) {
        emit uploaded(remote, tr("请指定在线位置中的文件名"));
        return;
    }
    const Done finish = [this, remote, file](const QString &error) {
        file->close();
        emit uploaded(remote, error);
    };
    const QString kind = m_provider.kind;
    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint"))
        uploadGraph(remote, file, finish);
    else if (kind == QLatin1String("dropbox"))
        uploadDropbox(remote, file, finish);
    else if (kind == QLatin1String("googledrive") || kind == QLatin1String("box"))
        uploadById(remote, file, finish);
    else
        finish(tr("暂不支持此类型的连接"));
}

void CloudFs::uploadGraph(const QString &path, const FilePtr &file, const Done &finish)
{
    graphPrefix([=](const QString &prefix, const QString &error) {
        if (!error.isEmpty())
            return finish(error);
        const qint64 size = file->size();
        // 4 MB 以内直接 PUT；更大的要建上传会话分块传(每块须是 320 KB 的整数倍)
        if (size <= (g_testSimpleMax ? g_testSimpleMax : 4 * 1024 * 1024)) {
            file->seek(0);
            const QByteArray body = file->readAll();
            const QUrl url = graphItemUrl(prefix, path, QStringLiteral("content"));
            send([=] {
                QNetworkRequest r = request(url);
                r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
                QNetworkReply *reply = m_net->put(r, body);
                watchProgress(reply, path, 0, size);
                return reply;
            }, [=](QNetworkReply *reply) { finish(failure(reply)); });
            return;
        }
        const QUrl url = graphItemUrl(prefix, path, QStringLiteral("createUploadSession"));
        const QByteArray body = jsonBody({{"item", QJsonObject{{"@microsoft.graph.conflictBehavior", "replace"}}}});
        send([=] {
            QNetworkRequest r = request(url);
            r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
            return m_net->post(r, body);
        }, [=](QNetworkReply *reply) {
            if (const QString e = failure(reply); !e.isEmpty())
                return finish(e);
            const QUrl uploadUrl(QJsonDocument::fromJson(reply->readAll()).object().value("uploadUrl").toString());
            if (uploadUrl.isEmpty())
                return finish(tr("服务器未返回上传地址"));
            const qint64 chunkSize = g_testChunk ? g_testChunk : 320 * 1024 * 32;  // 10 MB
            auto next = std::make_shared<std::function<void(qint64)>>();
            *next = [=](qint64 offset) {
                file->seek(offset);
                const QByteArray chunk = file->read(qMin(chunkSize, size - offset));
                // 上传地址自带授权，不能再带令牌
                QNetworkRequest r = request(uploadUrl, false);
                r.setRawHeader("Content-Range", QStringLiteral("bytes %1-%2/%3")
                                                    .arg(offset).arg(offset + chunk.size() - 1).arg(size).toLatin1());
                QNetworkReply *put = m_net->put(r, chunk);
                track(put);
                watchProgress(put, path, offset, size);
                connect(put, &QNetworkReply::finished, this, [=] {
                    put->deleteLater();
                    if (const QString e = failure(put); !e.isEmpty()) {
                        *next = nullptr;
                        return finish(e);
                    }
                    const int status = put->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if (status == 202 && offset + chunk.size() < size) {
                        (*next)(offset + chunk.size());
                    } else {
                        auto keep = std::move(*next);  // 断开自己引用自己
                        finish(QString());
                    }
                });
            };
            (*next)(0);
        });
    });
}

void CloudFs::uploadDropbox(const QString &path, const FilePtr &file, const Done &finish)
{
    const qint64 size = file->size();
    const QJsonObject commit{{"path", path}, {"mode", "overwrite"}, {"mute", true}};
    auto post = [this](const QString &endpoint, const QJsonObject &arg, const QByteArray &body) {
        QNetworkRequest r = request(join(m_provider.contentBase, endpoint));
        r.setRawHeader("Dropbox-API-Arg", dropboxArg(arg));
        r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
        return m_net->post(r, body);
    };
    // 150 MB 以内一次传完；更大的用上传会话分块
    if (size <= (g_testSimpleMax ? g_testSimpleMax : 150 * 1024 * 1024)) {
        send([=] {
            file->seek(0);
            QNetworkReply *reply = post(QStringLiteral("/files/upload"), commit, file->readAll());
            watchProgress(reply, path, 0, size);
            return reply;
        }, [=](QNetworkReply *reply) { finish(failure(reply)); });
        return;
    }
    const qint64 chunkSize = g_testChunk ? g_testChunk : 16 * 1024 * 1024;
    send([=] { return post(QStringLiteral("/files/upload_session/start"), QJsonObject{{"close", false}}, QByteArray()); },
         [=](QNetworkReply *reply) {
        if (const QString e = failure(reply); !e.isEmpty())
            return finish(e);
        const QString session = QJsonDocument::fromJson(reply->readAll()).object().value("session_id").toString();
        if (session.isEmpty())
            return finish(tr("服务器未返回上传会话"));
        auto next = std::make_shared<std::function<void(qint64)>>();
        *next = [=](qint64 offset) {
            const QJsonObject cursor{{"session_id", session}, {"offset", double(offset)}};
            if (offset >= size) {
                auto keep = std::move(*next);
                send([=] {
                    return post(QStringLiteral("/files/upload_session/finish"),
                                QJsonObject{{"cursor", cursor}, {"commit", commit}}, QByteArray());
                }, [=](QNetworkReply *done) { finish(failure(done)); });
                return;
            }
            file->seek(offset);
            const QByteArray chunk = file->read(qMin(chunkSize, size - offset));
            send([=] {
                QNetworkReply *put = post(QStringLiteral("/files/upload_session/append_v2"),
                                          QJsonObject{{"cursor", cursor}, {"close", false}}, chunk);
                watchProgress(put, path, offset, size);
                return put;
            }, [=](QNetworkReply *put) {
                if (const QString e = failure(put); !e.isEmpty()) {
                    *next = nullptr;
                    return finish(e);
                }
                (*next)(offset + chunk.size());
            });
        };
        (*next)(0);
    });
}

void CloudFs::uploadById(const QString &path, const FilePtr &file, const Done &finish)
{
    // 按编号访问：先把目标文件夹列一遍，拿到文件夹的编号，看有没有同名文件(有就传新版本)
    const QString parent = parentPath(path);
    m_ids.remove(path);
    listFolder(parent, [=](const QList<RemoteItem> &items, const QString &error) {
        if (!error.isEmpty())
            return finish(error == tr("在线位置中不存在该路径") ? tr("在线位置中不存在目标文件夹") : error);
        for (const RemoteItem &item : items)
            if (item.path == path && item.isDir)
                return finish(tr("在线位置中已有同名文件夹"));
        const QString parentId = m_ids.value(parent);
        const QString fileId = m_ids.value(path);
        if (m_provider.kind == QLatin1String("googledrive"))
            uploadGoogle(path, parentId, fileId, file, finish);
        else if (file->size() <= (g_testSimpleMax ? g_testSimpleMax : 50 * 1024 * 1024))
            uploadBox(path, parentId, fileId, file, finish);
        else
            uploadBoxChunked(path, parentId, fileId, file, finish);
    });
}

void CloudFs::uploadGoogle(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                           const Done &finish)
{
    // 可续传上传：先建会话拿到上传地址，再把文件内容一次 PUT 过去
    const qint64 size = file->size();
    QUrl url = join(m_provider.contentBase, fileId.isEmpty() ? QStringLiteral("/files") : QStringLiteral("/files/") + fileId);
    url.setQuery(QStringLiteral("uploadType=resumable&supportsAllDrives=true&fields=id"));
    const QString name = path.section(QLatin1Char('/'), -1);
    const QByteArray meta = fileId.isEmpty() ? jsonBody({{"name", name}, {"parents", QJsonArray{parentId}}})
                                             : jsonBody({});
    const QByteArray verb = fileId.isEmpty() ? "POST" : "PATCH";
    send([=] {
        QNetworkRequest r = request(url);
        r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=UTF-8"));
        r.setRawHeader("X-Upload-Content-Length", QByteArray::number(size));
        return m_net->sendCustomRequest(r, verb, meta);
    }, [=](QNetworkReply *reply) {
        if (const QString e = failure(reply); !e.isEmpty())
            return finish(e);
        const QUrl location(QString::fromUtf8(reply->rawHeader("Location")));
        if (location.isEmpty())
            return finish(tr("服务器未返回上传地址"));
        file->seek(0);
        QNetworkRequest r = request(location, false);
        r.setHeader(QNetworkRequest::ContentLengthHeader, size);
        QNetworkReply *put = m_net->put(r, file.get());
        track(put);
        watchProgress(put, path, 0, size);
        connect(put, &QNetworkReply::finished, this, [=] {
            put->deleteLater();
            const QString e = failure(put);
            if (e.isEmpty()) {
                const QString id = QJsonDocument::fromJson(put->readAll()).object().value("id").toString();
                if (!id.isEmpty())
                    m_ids.insert(path, id);
            }
            finish(e);
        });
    });
}

void CloudFs::uploadBox(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                        const Done &finish)
{
    const qint64 size = file->size();
    const QString name = path.section(QLatin1Char('/'), -1);
    const QUrl url = join(m_provider.contentBase, fileId.isEmpty() ? QStringLiteral("/files/content")
                                                                   : QStringLiteral("/files/%1/content").arg(fileId));
    const QByteArray attributes = fileId.isEmpty() ? jsonBody({{"name", name}, {"parent", QJsonObject{{"id", parentId}}}})
                                                   : jsonBody({{"name", name}});
    send([=] {
        auto *multi = new QHttpMultiPart(QHttpMultiPart::FormDataType);
        QHttpPart attr;
        attr.setHeader(QNetworkRequest::ContentDispositionHeader, QStringLiteral("form-data; name=\"attributes\""));
        attr.setBody(attributes);
        multi->append(attr);
        QHttpPart content;
        content.setHeader(QNetworkRequest::ContentDispositionHeader,
                          QStringLiteral("form-data; name=\"file\"; filename=\"file\""));
        content.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
        file->seek(0);
        content.setBodyDevice(file.get());
        multi->append(content);
        QNetworkReply *reply = m_net->post(request(url), multi);
        multi->setParent(reply);
        watchProgress(reply, path, 0, size);
        return reply;
    }, [=](QNetworkReply *reply) {
        const QString e = failure(reply);
        if (e.isEmpty()) {
            const QJsonArray entries = QJsonDocument::fromJson(reply->readAll()).object().value("entries").toArray();
            if (!entries.isEmpty())
                m_ids.insert(path, entries.first().toObject().value("id").toString());
        }
        finish(e);
    });
}

void CloudFs::uploadBoxChunked(const QString &path, const QString &parentId, const QString &fileId, const FilePtr &file,
                               const Done &finish)
{
    // 大于 50 MB：建上传会话，按服务器给的块大小逐块 PUT(每块带 SHA-1)，最后提交
    const qint64 size = file->size();
    const QString name = path.section(QLatin1Char('/'), -1);
    const QUrl url = join(m_provider.contentBase, fileId.isEmpty() ? QStringLiteral("/files/upload_sessions")
                                                                   : QStringLiteral("/files/%1/upload_sessions").arg(fileId));
    QJsonObject create{{"file_size", double(size)}, {"file_name", name}};
    if (fileId.isEmpty())
        create.insert("folder_id", parentId);
    const QByteArray body = jsonBody(create);
    send([=] {
        QNetworkRequest r = request(url);
        r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        return m_net->post(r, body);
    }, [=](QNetworkReply *reply) {
        if (const QString e = failure(reply); !e.isEmpty())
            return finish(e);
        const QJsonObject session = QJsonDocument::fromJson(reply->readAll()).object();
        const qint64 partSize = qint64(session.value("part_size").toDouble());
        const QJsonObject endpoints = session.value("session_endpoints").toObject();
        const QUrl partUrl(endpoints.value("upload_part").toString());
        const QUrl commitUrl(endpoints.value("commit").toString());
        if (partSize <= 0 || partUrl.isEmpty() || commitUrl.isEmpty())
            return finish(tr("服务器未返回上传会话"));
        auto parts = std::make_shared<QJsonArray>();
        auto whole = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha1);
        auto commit = std::make_shared<std::function<void()>>();
        *commit = [=] {
            const QByteArray commitBody = jsonBody({{"parts", *parts}});
            const QByteArray digest = shaDigest(whole->result());
            send([=] {
                QNetworkRequest r = request(commitUrl);
                r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
                r.setRawHeader("Digest", digest);
                return m_net->post(r, commitBody);
            }, [=](QNetworkReply *done) {
                const int status = done ? done->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() : 0;
                if (status == 202) {  // 服务器还在处理各块：过一会儿再提交
                    const int wait = qBound(1, done->rawHeader("Retry-After").toInt(), 30);
                    QTimer::singleShot(wait * 1000, this, [commit] { (*commit)(); });
                    return;
                }
                const QString e = failure(done);
                if (e.isEmpty()) {
                    const QJsonArray entries = QJsonDocument::fromJson(done->readAll()).object().value("entries").toArray();
                    if (!entries.isEmpty())
                        m_ids.insert(path, entries.first().toObject().value("id").toString());
                }
                auto keep = std::move(*commit);
                finish(e);
            });
        };
        auto next = std::make_shared<std::function<void(qint64)>>();
        *next = [=](qint64 offset) {
            if (offset >= size) {
                auto keep = std::move(*next);
                (*commit)();
                return;
            }
            file->seek(offset);
            const QByteArray chunk = file->read(qMin(partSize, size - offset));
            whole->addData(chunk);
            const QByteArray digest = shaDigest(QCryptographicHash::hash(chunk, QCryptographicHash::Sha1));
            const QByteArray range = QStringLiteral("bytes %1-%2/%3")
                                         .arg(offset).arg(offset + chunk.size() - 1).arg(size).toLatin1();
            send([=] {
                QNetworkRequest r = request(partUrl);
                r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/octet-stream"));
                r.setRawHeader("Content-Range", range);
                r.setRawHeader("Digest", digest);
                QNetworkReply *put = m_net->put(r, chunk);
                watchProgress(put, path, offset, size);
                return put;
            }, [=](QNetworkReply *put) {
                if (const QString e = failure(put); !e.isEmpty()) {
                    *next = nullptr;
                    *commit = nullptr;
                    return finish(e);
                }
                parts->append(QJsonDocument::fromJson(put->readAll()).object().value("part"));
                (*next)(offset + chunk.size());
            });
        };
        (*next)(0);
    });
}
