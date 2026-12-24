#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QMetaType>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QUrlQuery>

#include <functional>

class QNetworkAccessManager;
class QTcpServer;
class QTcpSocket;

// 云存储登录(#10)：OAuth 2.0 授权码 + PKCE，回调到本机 http://localhost:53682/。
// 各平台都要先注册一个应用拿到应用 ID(Client ID)，回调地址登记成上面这个；
// Google、Box 还要应用密钥(Client Secret)，Microsoft、Dropbox 不用
struct OAuthProvider
{
    QString kind;      // onedrive、sharepoint、googledrive、dropbox、box
    QUrl authUrl;      // 浏览器打开的登录页
    QUrl tokenUrl;     // 用授权码 / 刷新令牌换访问令牌
    QString scope;
    QList<QPair<QString, QString>> extraAuthParams;  // 比如 Google 的 access_type=offline
    bool secretRequired = false;
    QUrl apiBase;      // 列目录等接口的地址(测试时换成假服务器)
    QUrl contentBase;  // 下载、上传接口的地址(Dropbox 跟 apiBase 不同)

    static bool isOAuthKind(const QString &kind);
    static OAuthProvider forKind(const QString &kind);
};

// 存进凭据库的那一串(JSON)：应用密钥 + 令牌
struct OAuthCredentials
{
    QString clientSecret;
    QString accessToken;
    QString refreshToken;
    QDateTime expires;

    bool hasToken() const { return !refreshToken.isEmpty() || !accessToken.isEmpty(); }
    bool accessValid() const { return !accessToken.isEmpty() && expires.isValid() && QDateTime::currentDateTimeUtc().addSecs(60) < expires; }
    QString toString() const;
    static OAuthCredentials fromString(const QString &text);
    // 令牌接口回复的 JSON 填进来(没给新的刷新令牌就留着旧的)；出错返回 false
    bool applyTokenReply(const QByteArray &body, QString *error);
};
Q_DECLARE_METATYPE(OAuthCredentials)

// 一次登录：开本机回调服务、生成登录网址(由界面用浏览器打开)、收到授权码后换令牌
class OAuthLogin : public QObject
{
    Q_OBJECT

public:
    static constexpr quint16 kRedirectPort = 53682;
    static QString redirectUri() { return QStringLiteral("http://localhost:%1/").arg(kRedirectPort); }
    void setRedirectPortForTesting(quint16 port) { m_redirectPort = port; }
    quint16 boundPort() const { return m_boundPort; }
    QString activeRedirectUri() const { return QStringLiteral("http://localhost:%1/").arg(m_boundPort); }

    OAuthLogin(const OAuthProvider &provider, const QString &clientId, const QString &clientSecret,
               QObject *parent = nullptr);
    ~OAuthLogin() override;

    // 开始：成功时 url 是要在浏览器里打开的登录页
    bool start(QUrl *url, QString *error);
    void cancel();

    // PKCE：随机 verifier 和它的 S256 challenge(测试用)
    static QString makeVerifier();
    static QString challengeFor(const QString &verifier);

signals:
    void finished(const OAuthCredentials &credentials, const QString &error);

private:
    OAuthProvider m_provider;
    QString m_clientId;
    QString m_clientSecret;
    QString m_verifier;
    QString m_state;
    QList<QTcpServer *> m_servers;
    QNetworkAccessManager *m_net;
    bool m_done = false;
    quint16 m_redirectPort = kRedirectPort;
    quint16 m_boundPort = kRedirectPort;

    void handleConnection(QTcpSocket *socket);
    void exchange(const QString &code);
    void finish(const OAuthCredentials &credentials, const QString &error);
};

// 用刷新令牌换新的访问令牌
void oauthRefresh(QNetworkAccessManager *net, const OAuthProvider &provider, const QString &clientId,
                  OAuthCredentials credentials, QObject *context,
                  const std::function<void(const OAuthCredentials &, const QString &error)> &done);
