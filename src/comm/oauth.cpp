#include "comm/oauth.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("OAuthLogin", text);
}

QString base64Url(const QByteArray &data)
{
    return QString::fromLatin1(data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray formBody(const QList<QPair<QString, QString>> &fields)
{
    QByteArray body;
    for (const auto &field : fields) {
        if (!body.isEmpty())
            body += '&';
        body += QUrl::toPercentEncoding(field.first) + '=' + QUrl::toPercentEncoding(field.second);
    }
    return body;
}

}  // namespace

bool OAuthProvider::isOAuthKind(const QString &kind)
{
    return kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint") || kind == QLatin1String("googledrive")
           || kind == QLatin1String("dropbox") || kind == QLatin1String("box");
}

OAuthProvider OAuthProvider::forKind(const QString &kind)
{
    OAuthProvider p;
    p.kind = kind;
    if (kind == QLatin1String("onedrive") || kind == QLatin1String("sharepoint")) {
        p.authUrl = QUrl(QStringLiteral("https://login.microsoftonline.com/common/oauth2/v2.0/authorize"));
        p.tokenUrl = QUrl(QStringLiteral("https://login.microsoftonline.com/common/oauth2/v2.0/token"));
        p.scope = kind == QLatin1String("sharepoint") ? QStringLiteral("offline_access Files.ReadWrite.All Sites.ReadWrite.All")
                                                      : QStringLiteral("offline_access Files.ReadWrite.All");
        p.apiBase = QUrl(QStringLiteral("https://graph.microsoft.com/v1.0"));
        p.contentBase = p.apiBase;
    } else if (kind == QLatin1String("googledrive")) {
        p.authUrl = QUrl(QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth"));
        p.tokenUrl = QUrl(QStringLiteral("https://oauth2.googleapis.com/token"));
        p.scope = QStringLiteral("https://www.googleapis.com/auth/drive");
        p.extraAuthParams = {{QStringLiteral("access_type"), QStringLiteral("offline")},
                             {QStringLiteral("prompt"), QStringLiteral("consent")}};
        p.secretRequired = true;
        p.apiBase = QUrl(QStringLiteral("https://www.googleapis.com/drive/v3"));
        p.contentBase = QUrl(QStringLiteral("https://www.googleapis.com/upload/drive/v3"));
    } else if (kind == QLatin1String("dropbox")) {
        p.authUrl = QUrl(QStringLiteral("https://www.dropbox.com/oauth2/authorize"));
        p.tokenUrl = QUrl(QStringLiteral("https://api.dropboxapi.com/oauth2/token"));
        p.extraAuthParams = {{QStringLiteral("token_access_type"), QStringLiteral("offline")}};
        p.apiBase = QUrl(QStringLiteral("https://api.dropboxapi.com/2"));
        p.contentBase = QUrl(QStringLiteral("https://content.dropboxapi.com/2"));
    } else if (kind == QLatin1String("box")) {
        p.authUrl = QUrl(QStringLiteral("https://account.box.com/api/oauth2/authorize"));
        p.tokenUrl = QUrl(QStringLiteral("https://api.box.com/oauth2/token"));
        p.secretRequired = true;
        p.apiBase = QUrl(QStringLiteral("https://api.box.com/2.0"));
        p.contentBase = QUrl(QStringLiteral("https://upload.box.com/api/2.0"));
    }
    return p;
}

QString OAuthCredentials::toString() const
{
    QJsonObject json{{"client_secret", clientSecret}, {"access_token", accessToken}, {"refresh_token", refreshToken}};
    if (expires.isValid())
        json.insert("expires", expires.toUTC().toString(Qt::ISODate));
    return QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
}

OAuthCredentials OAuthCredentials::fromString(const QString &text)
{
    const QJsonObject json = QJsonDocument::fromJson(text.toUtf8()).object();
    OAuthCredentials c;
    c.clientSecret = json.value("client_secret").toString();
    c.accessToken = json.value("access_token").toString();
    c.refreshToken = json.value("refresh_token").toString();
    c.expires = QDateTime::fromString(json.value("expires").toString(), Qt::ISODate);
    return c;
}

bool OAuthCredentials::applyTokenReply(const QByteArray &body, QString *error)
{
    const QJsonObject json = QJsonDocument::fromJson(body).object();
    if (json.contains("error") || json.value("access_token").toString().isEmpty()) {
        const QString detail = json.value("error_description").toString(json.value("error").toString());
        *error = detail.isEmpty() ? tr("登录服务未返回访问令牌") : detail;
        return false;
    }
    accessToken = json.value("access_token").toString();
    if (json.contains("refresh_token"))
        refreshToken = json.value("refresh_token").toString();
    const int seconds = json.value("expires_in").toInt(3600);
    expires = QDateTime::currentDateTimeUtc().addSecs(seconds);
    return true;
}

// ───────────────────────── 登录 ─────────────────────────

OAuthLogin::OAuthLogin(const OAuthProvider &provider, const QString &clientId, const QString &clientSecret,
                       QObject *parent)
    : QObject(parent)
    , m_provider(provider)
    , m_clientId(clientId)
    , m_clientSecret(clientSecret)
    , m_net(new QNetworkAccessManager(this))
{
    qRegisterMetaType<OAuthCredentials>();
}

OAuthLogin::~OAuthLogin()
{
    cancel();
}

QString OAuthLogin::makeVerifier()
{
    QByteArray random(32, Qt::Uninitialized);
    for (char &c : random)
        c = char(QRandomGenerator::system()->bounded(256));
    return base64Url(random);
}

QString OAuthLogin::challengeFor(const QString &verifier)
{
    return base64Url(QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256));
}

bool OAuthLogin::start(QUrl *url, QString *error)
{
    if (m_clientId.trimmed().isEmpty()) {
        *error = tr("请填写应用 ID(Client ID)");
        return false;
    }
    if (m_provider.secretRequired && m_clientSecret.trimmed().isEmpty()) {
        *error = tr("请填写应用密钥(Client Secret)");
        return false;
    }
    cancel();
    m_done = false;
    m_boundPort = m_redirectPort;
    // localhost 可能解析成 127.0.0.1，也可能是 ::1：两个都听
    for (const QHostAddress &address : {QHostAddress(QHostAddress::LocalHost), QHostAddress(QHostAddress::LocalHostIPv6)}) {
        auto *server = new QTcpServer(this);
        if (server->listen(address, m_boundPort)) {
            if (m_boundPort == 0)
                m_boundPort = server->serverPort();
            connect(server, &QTcpServer::newConnection, this, [this, server] {
                while (QTcpSocket *socket = server->nextPendingConnection())
                    handleConnection(socket);
            });
            m_servers.append(server);
        } else {
            delete server;
        }
    }
    if (m_servers.isEmpty()) {
        *error = tr("本机端口 %1 已被占用，无法接收登录结果").arg(m_redirectPort);
        return false;
    }
    m_verifier = makeVerifier();
    m_state = makeVerifier().left(16);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    query.addQueryItem(QStringLiteral("client_id"), m_clientId.trimmed());
    query.addQueryItem(QStringLiteral("redirect_uri"), activeRedirectUri());
    if (!m_provider.scope.isEmpty())
        query.addQueryItem(QStringLiteral("scope"), m_provider.scope);
    query.addQueryItem(QStringLiteral("state"), m_state);
    query.addQueryItem(QStringLiteral("code_challenge"), challengeFor(m_verifier));
    query.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    for (const auto &param : m_provider.extraAuthParams)
        query.addQueryItem(param.first, param.second);
    QUrl result = m_provider.authUrl;
    result.setQuery(query);
    *url = result;
    return true;
}

void OAuthLogin::cancel()
{
    for (QTcpServer *server : std::as_const(m_servers)) {
        server->close();
        server->deleteLater();
    }
    m_servers.clear();
}

void OAuthLogin::handleConnection(QTcpSocket *socket)
{
    // 连接默认挂在服务器下面：收到授权码就关掉服务器，回给浏览器的页面还没发完，挂到自己下面
    socket->setParent(this);
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        const QByteArray head = socket->peek(8192);
        if (!head.contains("\r\n"))
            return;
        const QByteArray line = head.left(head.indexOf("\r\n"));
        socket->readAll();
        const QList<QByteArray> parts = line.split(' ');
        const QUrl target(QString::fromLatin1(parts.value(1)));
        const QUrlQuery query(target);
        const bool isCallback = parts.value(0) == "GET" && target.path() == QLatin1String("/")
                                && (query.hasQueryItem(QStringLiteral("code")) || query.hasQueryItem(QStringLiteral("error")));
        auto respond = [socket](const QString &title, const QString &text) {
            const QByteArray html = QStringLiteral(
                "<!doctype html><meta charset=\"utf-8\"><title>%1</title>"
                "<body style=\"font-family:-apple-system,'Segoe UI',sans-serif;background:#16181c;color:#e6e8eb;"
                "display:flex;align-items:center;justify-content:center;height:100vh;margin:0\">"
                "<div style=\"text-align:center\"><h2 style=\"font-weight:600\">%1</h2><p style=\"color:#9aa0a8\">%2</p></div>")
                                        .arg(title.toHtmlEscaped(), text.toHtmlEscaped()).toUtf8();
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: "
                          + QByteArray::number(html.size()) + "\r\n\r\n" + html);
            socket->disconnectFromHost();
        };
        if (!isCallback) {
            socket->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->disconnectFromHost();
            return;
        }
        if (m_done) {
            respond(tr("登录已处理"), tr("可以关闭此页面"));
            return;
        }
        if (query.queryItemValue(QStringLiteral("state")) != m_state) {
            respond(tr("登录失败"), tr("登录请求不匹配，请回到 Velix 重新登录"));
            return;
        }
        const QString error = query.queryItemValue(QStringLiteral("error"), QUrl::FullyDecoded);
        if (!error.isEmpty()) {
            respond(tr("登录失败"), tr("已取消授权或授权失败，可以关闭此页面"));
            const QString detail = query.queryItemValue(QStringLiteral("error_description"), QUrl::FullyDecoded);
            finish({}, tr("登录失败：%1").arg(detail.isEmpty() ? error : detail));
            return;
        }
        respond(tr("登录成功"), tr("可以关闭此页面，返回 Velix"));
        exchange(query.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded));
    });
}

void OAuthLogin::exchange(const QString &code)
{
    m_done = true;
    cancel();
    QNetworkRequest request(m_provider.tokenUrl);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    QList<QPair<QString, QString>> fields{{QStringLiteral("grant_type"), QStringLiteral("authorization_code")},
                                          {QStringLiteral("code"), code},
                                          {QStringLiteral("redirect_uri"), activeRedirectUri()},
                                          {QStringLiteral("client_id"), m_clientId.trimmed()},
                                          {QStringLiteral("code_verifier"), m_verifier}};
    if (!m_clientSecret.isEmpty())
        fields.append({QStringLiteral("client_secret"), m_clientSecret.trimmed()});
    QNetworkReply *reply = m_net->post(request, formBody(fields));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        OAuthCredentials credentials;
        credentials.clientSecret = m_clientSecret.trimmed();
        QString error;
        const QByteArray body = reply->readAll();
        if (!credentials.applyTokenReply(body, &error) && reply->error() != QNetworkReply::NoError && body.isEmpty())
            error = reply->errorString();
        finish(error.isEmpty() ? credentials : OAuthCredentials{}, error);
    });
}

void OAuthLogin::finish(const OAuthCredentials &credentials, const QString &error)
{
    m_done = true;
    cancel();
    emit finished(credentials, error);
}

void oauthRefresh(QNetworkAccessManager *net, const OAuthProvider &provider, const QString &clientId,
                  OAuthCredentials credentials, QObject *context,
                  const std::function<void(const OAuthCredentials &, const QString &)> &done)
{
    if (credentials.refreshToken.isEmpty()) {
        done(credentials, tr("登录已过期，请在「编辑连接」中重新登录"));
        return;
    }
    QNetworkRequest request(provider.tokenUrl);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    QList<QPair<QString, QString>> fields{{QStringLiteral("grant_type"), QStringLiteral("refresh_token")},
                                          {QStringLiteral("refresh_token"), credentials.refreshToken},
                                          {QStringLiteral("client_id"), clientId}};
    if (!credentials.clientSecret.isEmpty())
        fields.append({QStringLiteral("client_secret"), credentials.clientSecret});
    QNetworkReply *reply = net->post(request, formBody(fields));
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, credentials, done]() mutable {
        reply->deleteLater();
        QString error;
        if (!credentials.applyTokenReply(reply->readAll(), &error))
            error = tr("登录已过期，请在「编辑连接」中重新登录(%1)").arg(error);
        done(credentials, error);
    });
}
