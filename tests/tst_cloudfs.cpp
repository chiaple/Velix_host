// 云存储(#10)：各家列目录回复的解析、OAuth 登录(本机回调 + PKCE)、令牌刷新、按路径找编号、下载跟重定向。
// 用一个假的 HTTP 服务器当登录服务和接口
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#include <functional>

#include "comm/cloudfs.h"
#include "comm/oauth.h"

namespace {

struct Request
{
    QByteArray method;
    QString target;  // 路径 + 查询
    QByteArray head;
    QByteArray body;
    QByteArray header(const QByteArray &name) const
    {
        for (const QByteArray &line : head.split('\n')) {
            const int colon = line.indexOf(':');
            if (colon > 0 && line.left(colon).trimmed().toLower() == name.toLower())
                return line.mid(colon + 1).trimmed();
        }
        return {};
    }
};

struct Response
{
    int status = 200;
    QByteArray body;
    QByteArray extraHeaders;
};

class FakeHttp : public QObject
{
public:
    QTcpServer server;
    std::function<Response(const Request &)> handler;
    QList<Request> requests;

    FakeHttp()
    {
        server.listen(QHostAddress::LocalHost);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = server.nextPendingConnection();
            auto *buf = new QByteArray;
            connect(s, &QTcpSocket::readyRead, s, [this, s, buf] {
                buf->append(s->readAll());
                const int end = buf->indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                Request r;
                r.head = buf->left(end);
                const int len = r.header("content-length").toInt();
                if (buf->size() < end + 4 + len)
                    return;
                const QList<QByteArray> first = r.head.left(r.head.indexOf('\r')).split(' ');
                r.method = first.value(0);
                r.target = QString::fromLatin1(first.value(1));
                r.body = buf->mid(end + 4, len);
                buf->clear();
                requests.append(r);
                const Response resp = handler(r);
                s->write("HTTP/1.1 " + QByteArray::number(resp.status) + " X\r\nContent-Length: "
                         + QByteArray::number(resp.body.size()) + "\r\n" + resp.extraHeaders + "Connection: close\r\n\r\n"
                         + resp.body);
                s->disconnectFromHost();
            });
            connect(s, &QTcpSocket::disconnected, s, [s, buf] { delete buf; s->deleteLater(); });
        });
    }
    QString base() const { return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()); }
};

QByteArray json(const QJsonObject &o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

OAuthProvider fakeProvider(const QString &kind, const FakeHttp &http)
{
    OAuthProvider p = OAuthProvider::forKind(kind);
    p.authUrl = QUrl(http.base() + "/authorize");
    p.tokenUrl = QUrl(http.base() + "/token");
    p.apiBase = QUrl(http.base() + "/api");
    p.contentBase = QUrl(http.base() + "/content");
    return p;
}

}  // namespace

class TestCloudFs : public QObject
{
    Q_OBJECT
private slots:
    void parsers();
    void loginWithPkce();
    void loginRejectsWrongState();
    void refreshAndListGraph();
    void boxResolvesPathByListing();
    void dropboxDownloadUsesArgHeader();
    void readRangeFollowsRedirect();
    void uploadGraph();
    void changesGraphAndDropbox();
    void uploadDropbox();
    void uploadGoogle();
    void uploadBox();
    void cleanup() { CloudFs::setUploadLimitsForTesting(0, 0); }
};

void TestCloudFs::parsers()
{
    QString next;
    auto graph = CloudFs::parseGraph(QJsonDocument::fromJson(R"({"value":[
        {"name":"固件","folder":{"childCount":2},"lastModifiedDateTime":"2026-12-01T08:00:00Z"},
        {"name":"a.bin","size":42,"file":{}}],"@odata.nextLink":"https://next"})").object(), "/x", &next);
    QCOMPARE(graph.size(), 2);
    QVERIFY(graph.at(0).isDir);
    QCOMPARE(graph.at(0).path, QStringLiteral("/x/固件"));
    QCOMPARE(graph.at(1).size, 42);
    QCOMPARE(next, QStringLiteral("https://next"));

    QHash<QString, QString> ids;
    auto google = CloudFs::parseGoogle(QJsonDocument::fromJson(R"({"files":[
        {"id":"F1","name":"docs","mimeType":"application/vnd.google-apps.folder"},
        {"id":"D1","name":"表格","mimeType":"application/vnd.google-apps.spreadsheet"},
        {"id":"B1","name":"b.bin","mimeType":"application/octet-stream","size":"7"}],"nextPageToken":"t2"})").object(),
        "/", &ids, &next);
    QCOMPARE(google.size(), 2);  // Google 表格不列
    QCOMPARE(ids.value("/docs"), QStringLiteral("F1"));
    QCOMPARE(google.at(1).size, 7);
    QCOMPARE(next, QStringLiteral("t2"));

    QString cursor;
    bool more = false;
    auto dropbox = CloudFs::parseDropbox(QJsonDocument::fromJson(R"({"entries":[
        {".tag":"folder","name":"Fw","path_display":"/Apps/Fw"},
        {".tag":"file","name":"c.bin","path_display":"/Apps/c.bin","size":9,"server_modified":"2026-12-01T08:00:00Z"},
        {".tag":"deleted","name":"gone","path_display":"/Apps/gone"}],"cursor":"cur","has_more":true})").object(),
        &cursor, &more);
    QCOMPARE(dropbox.size(), 2);
    QCOMPARE(dropbox.at(1).path, QStringLiteral("/Apps/c.bin"));
    QVERIFY(more);
    QCOMPARE(cursor, QStringLiteral("cur"));

    int total = 0;
    auto box = CloudFs::parseBox(QJsonDocument::fromJson(R"({"total_count":3,"entries":[
        {"type":"folder","id":"11","name":"Sub"},{"type":"file","id":"12","name":"d.bin","size":3},
        {"type":"web_link","id":"13","name":"link"}]})").object(), "/p", &ids, &total);
    QCOMPARE(box.size(), 2);
    QCOMPARE(ids.value("/p/Sub"), QStringLiteral("11"));
    QCOMPARE(total, 3);

    QCOMPARE(CloudFs::errorMessage(409, R"({"error_summary":"path/not_found/.."})"), QStringLiteral("在线位置中不存在该路径"));
    QVERIFY(CloudFs::errorMessage(403, R"({"error":{"message":"denied"}})").contains("denied"));
    // 不用原始字符串：编译器会把原始字符串里的 \u 写法也换成汉字
    QCOMPARE(CloudFs::dropboxArg({{"path", "/固"}}), QByteArray("{\"path\":\"/\\u56fa\"}"));
}

void TestCloudFs::loginWithPkce()
{
    FakeHttp http;
    QByteArray tokenBody;
    http.handler = [&](const Request &r) -> Response {
        if (r.target == "/token") {
            tokenBody = r.body;
            return {200, json({{"access_token", "AT"}, {"refresh_token", "RT"}, {"expires_in", 3600}}), {}};
        }
        return {404, {}, {}};
    };
    OAuthLogin login(fakeProvider("googledrive", http), "cid", "secret");
    login.setRedirectPortForTesting(0);
    QUrl url;
    QString error;
    QVERIFY2(login.start(&url, &error), qPrintable(error));
    QVERIFY(login.boundPort() != 0);
    const QUrlQuery query(url);
    QCOMPARE(query.queryItemValue("client_id"), QStringLiteral("cid"));
    QCOMPARE(query.queryItemValue("redirect_uri", QUrl::FullyDecoded), login.activeRedirectUri());
    QCOMPARE(query.queryItemValue("code_challenge_method"), QStringLiteral("S256"));
    QCOMPARE(query.queryItemValue("access_type"), QStringLiteral("offline"));
    const QString state = query.queryItemValue("state");

    // 浏览器登录完跳回本机
    QSignalSpy finished(&login, &OAuthLogin::finished);
    QNetworkAccessManager browser;
    QNetworkReply *page = browser.get(QNetworkRequest(QUrl(QStringLiteral("http://127.0.0.1:%1/?code=CODE1&state=%2")
                                                                .arg(login.boundPort()).arg(state))));
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(1).toString(), QString());
    const auto credentials = finished.at(0).at(0).value<OAuthCredentials>();
    QCOMPARE(credentials.accessToken, QStringLiteral("AT"));
    QCOMPARE(credentials.refreshToken, QStringLiteral("RT"));
    QCOMPARE(credentials.clientSecret, QStringLiteral("secret"));
    QVERIFY(credentials.accessValid());
    const QUrlQuery sent(QString::fromUtf8(tokenBody));
    QCOMPARE(sent.queryItemValue("code"), QStringLiteral("CODE1"));
    QCOMPARE(sent.queryItemValue("client_secret"), QStringLiteral("secret"));
    // 换令牌时带的 verifier 跟登录页上的 challenge 对得上
    QCOMPARE(OAuthLogin::challengeFor(sent.queryItemValue("code_verifier")), query.queryItemValue("code_challenge"));
    QTRY_VERIFY(page->isFinished());
    const QByteArray html = page->readAll();
    QVERIFY2(html.contains("登录成功"), html.constData());
    delete page;

    // 存成字符串再读回来
    const auto again = OAuthCredentials::fromString(credentials.toString());
    QCOMPARE(again.refreshToken, QStringLiteral("RT"));
    QVERIFY(again.accessValid());
}

void TestCloudFs::loginRejectsWrongState()
{
    FakeHttp http;
    http.handler = [](const Request &) -> Response { return {200, json({{"access_token", "AT"}}), {}}; };
    OAuthLogin login(fakeProvider("dropbox", http), "cid", QString());
    login.setRedirectPortForTesting(0);
    QUrl url;
    QString error;
    QVERIFY(login.start(&url, &error));
    QSignalSpy finished(&login, &OAuthLogin::finished);
    QNetworkAccessManager browser;
    QNetworkReply *page = browser.get(QNetworkRequest(QUrl(QStringLiteral("http://127.0.0.1:%1/?code=X&state=forged")
                                                                .arg(login.boundPort()))));
    QTRY_VERIFY(page->isFinished());
    QVERIFY(page->readAll().contains("登录失败"));
    delete page;
    QTest::qWait(100);
    QCOMPARE(finished.size(), 0);
    QVERIFY(http.requests.isEmpty());  // 没有去换令牌

    // Google 必须有应用密钥
    OAuthLogin google(OAuthProvider::forKind("googledrive"), "cid", QString());
    QVERIFY(!google.start(&url, &error));
    QVERIFY(error.contains("Client Secret"));
}

void TestCloudFs::refreshAndListGraph()
{
    FakeHttp http;
    http.handler = [&](const Request &r) -> Response {
        if (r.target == "/token")
            return {200, json({{"access_token", "NEW"}, {"refresh_token", "RT2"}, {"expires_in", 3600}}), {}};
        if (r.header("authorization") != "Bearer NEW" && r.target.startsWith("/api"))
            return {401, {}, {}};
        if (r.target.startsWith("/api/me/drive/root:/%E5%9B%BA%E4%BB%B6:/children"))
            return {200, R"({"value":[{"name":"app.bin","size":4,"file":{}}]})", {}};
        if (r.target == "/api/me/drive/root:/%E5%9B%BA%E4%BB%B6/app.bin:/content")
            return {302, {}, "Location: " + http.base().toUtf8() + "/signed/app.bin\r\n"};
        if (r.target == "/signed/app.bin")
            return r.header("authorization").isEmpty() ? Response{200, "DATA", {}} : Response{400, {}, {}};
        return {404, R"({"error":{"message":"nope"}})", {}};
    };
    OAuthCredentials expired;
    expired.accessToken = "OLD";
    expired.refreshToken = "RT1";
    expired.expires = QDateTime::currentDateTimeUtc().addSecs(-10);
    CloudFs fs(fakeProvider("onedrive", http), "cid", expired.toString());
    QSignalSpy changed(&fs, &RemoteFs::credentialsChanged);
    QSignalSpy listed(&fs, &RemoteFs::listed);
    fs.list("/固件");
    QTRY_COMPARE(listed.size(), 1);
    QCOMPARE(listed.at(0).at(2).toString(), QString());
    const auto items = listed.at(0).at(1).value<QList<RemoteItem>>();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).path, QStringLiteral("/固件/app.bin"));
    QCOMPARE(changed.size(), 1);
    QCOMPARE(OAuthCredentials::fromString(changed.at(0).at(0).toString()).refreshToken, QStringLiteral("RT2"));
    QVERIFY(QUrlQuery(QString::fromUtf8(http.requests.first().body)).queryItemValue("refresh_token") == "RT1");

    QTemporaryDir dir;
    QSignalSpy downloaded(&fs, &RemoteFs::downloaded);
    fs.download("/固件/app.bin", dir.filePath("a.bin"));
    QTRY_COMPARE(downloaded.size(), 1);
    QVERIFY2(downloaded.at(0).at(2).toString().isEmpty(), qPrintable(downloaded.at(0).at(2).toString()));
    QFile file(dir.filePath("a.bin"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("DATA"));

    fs.list("/没有");
    QTRY_COMPARE(listed.size(), 2);
    QCOMPARE(listed.at(1).at(2).toString(), QStringLiteral("在线位置中不存在该路径"));
}

void TestCloudFs::boxResolvesPathByListing()
{
    FakeHttp http;
    http.handler = [&](const Request &r) -> Response {
        if (r.target.startsWith("/api/folders/0/items"))
            return {200, R"({"total_count":1,"entries":[{"type":"folder","id":"55","name":"固件"}]})", {}};
        if (r.target.startsWith("/api/folders/55/items"))
            return {200, R"({"total_count":1,"entries":[{"type":"file","id":"77","name":"b.bin","size":2}]})", {}};
        if (r.target == "/api/files/77/content")
            return {200, "OK", {}};
        return {404, {}, {}};
    };
    OAuthCredentials valid;
    valid.accessToken = "T";
    valid.expires = QDateTime::currentDateTimeUtc().addSecs(3600);
    CloudFs fs(fakeProvider("box", http), "cid", valid.toString());
    QSignalSpy listed(&fs, &RemoteFs::listed);
    fs.list("/固件");  // 不知道「固件」的编号：先列根目录
    QTRY_COMPARE(listed.size(), 1);
    QCOMPARE(listed.at(0).at(1).value<QList<RemoteItem>>().value(0).name, QStringLiteral("b.bin"));
    QTemporaryDir dir;
    QSignalSpy downloaded(&fs, &RemoteFs::downloaded);
    fs.download("/固件/b.bin", dir.filePath("b.bin"));
    QTRY_COMPARE(downloaded.size(), 1);
    QCOMPARE(downloaded.at(0).at(2).toString(), QString());
    fs.download("/固件/没有.bin", dir.filePath("n.bin"));
    QTRY_COMPARE(downloaded.size(), 2);
    QVERIFY(!downloaded.at(1).at(2).toString().isEmpty());
}

void TestCloudFs::dropboxDownloadUsesArgHeader()
{
    FakeHttp http;
    http.handler = [&](const Request &r) -> Response {
        if (r.target == "/content/files/download" && r.header("dropbox-api-arg") == QByteArray("{\"path\":\"/\\u56fa/a.bin\"}"))
            return {200, "DB", {}};
        if (r.target == "/api/files/list_folder")
            return {200, R"({"entries":[{".tag":"file","name":"a.bin","path_display":"/固/a.bin","size":2}],"cursor":"c1","has_more":true})", {}};
        if (r.target == "/api/files/list_folder/continue")
            return {200, R"({"entries":[{".tag":"file","name":"b.bin","path_display":"/固/b.bin","size":2}],"has_more":false})", {}};
        return {409, R"({"error_summary":"path/not_found/"})", {}};
    };
    OAuthCredentials valid;
    valid.accessToken = "T";
    valid.expires = QDateTime::currentDateTimeUtc().addSecs(3600);
    CloudFs fs(fakeProvider("dropbox", http), "cid", valid.toString());
    QSignalSpy listed(&fs, &RemoteFs::listed);
    fs.list("/固");
    QTRY_COMPARE(listed.size(), 1);
    QCOMPARE(listed.at(0).at(1).value<QList<RemoteItem>>().size(), 2);  // 两页
    QCOMPARE(QJsonDocument::fromJson(http.requests.first().body).object().value("path").toString(), QStringLiteral("/固"));
    QTemporaryDir dir;
    QSignalSpy downloaded(&fs, &RemoteFs::downloaded);
    fs.download("/固/a.bin", dir.filePath("a.bin"));
    QTRY_COMPARE(downloaded.size(), 1);
    QCOMPARE(downloaded.at(0).at(2).toString(), QString());
}

namespace {

OAuthCredentials validToken()
{
    OAuthCredentials valid;
    valid.accessToken = "T";
    valid.expires = QDateTime::currentDateTimeUtc().addSecs(3600);
    return valid;
}

QString writeFile(const QTemporaryDir &dir, const QByteArray &data)
{
    QFile f(dir.filePath("up.bin"));
    if (!f.open(QIODevice::WriteOnly))
        return {};
    f.write(data);
    return f.fileName();
}

// 上传一次，返回 uploaded 的出错信息
QString runUpload(CloudFs &fs, const QString &local, const QString &remote)
{
    QSignalSpy uploaded(&fs, &RemoteFs::uploaded);
    fs.upload(local, remote);
    if (!uploaded.wait(5000) && uploaded.isEmpty())
        return QStringLiteral("timeout");
    return uploaded.at(0).at(1).toString();
}

}  // namespace

void TestCloudFs::readRangeFollowsRedirect()
{
    FakeHttp http;
    int redirectHits = 0;
    bool expireSigned = false;
    http.handler = [&](const Request &r) -> Response {
        if (r.target == "/api/me/drive/root:/v.mp4:/content" && r.header("authorization") == "Bearer T") {
            ++redirectHits;
            return {302, {}, "Location: " + http.base().toUtf8() + "/signed/v.mp4\r\n"};
        }
        if (r.target == "/signed/v.mp4" && r.header("authorization").isEmpty()) {
            if (expireSigned) {
                expireSigned = false;
                return {403, "expired", {}};
            }
            if (r.header("range") == "bytes=2-5")
                return {206, "2345", "Content-Range: bytes 2-5/10\r\n"};
            if (r.header("range") == "bytes=6-9")
                return {206, "6789", "Content-Range: bytes 6-9/10\r\n"};
        }
        return {404, {}, {}};
    };
    CloudFs fs(fakeProvider("onedrive", http), "cid", validToken().toString());
    QSignalSpy ranges(&fs, &RemoteFs::rangeRead);
    fs.readRange("/v.mp4", 2, 4, 7);
    QTRY_COMPARE(ranges.size(), 1);
    QCOMPARE(ranges.at(0).at(3).toString(), QString());
    QCOMPARE(ranges.at(0).at(1).toByteArray(), QByteArray("2345"));
    QCOMPARE(ranges.at(0).at(2).toLongLong(), qint64(10));
    QCOMPARE(redirectHits, 1);

    // 紧接着读下一段：复用缓存的签名地址，不再多打一次 /content
    fs.readRange("/v.mp4", 6, 4, 9);
    QTRY_COMPARE(ranges.size(), 2);
    QCOMPARE(ranges.at(1).at(3).toString(), QString());
    QCOMPARE(ranges.at(1).at(1).toByteArray(), QByteArray("6789"));
    QCOMPARE(redirectHits, 1);

    // 签名链接过期返回 403：自动清缓存并重新向 /content 拿新地址
    expireSigned = true;
    fs.readRange("/v.mp4", 2, 4, 10);
    QTRY_COMPARE(ranges.size(), 3);
    QCOMPARE(ranges.at(2).at(3).toString(), QString());
    QCOMPARE(ranges.at(2).at(1).toByteArray(), QByteArray("2345"));
    QCOMPARE(redirectHits, 2);

    fs.readRange("/没有.mp4", 0, 4, 8);
    QTRY_COMPARE(ranges.size(), 4);
    QCOMPARE(ranges.at(3).at(3).toString(), QStringLiteral("在线位置中不存在该路径"));
}

void TestCloudFs::uploadGraph()
{
    FakeHttp http;
    QByteArray simple;
    QByteArray assembled;
    QList<QByteArray> ranges;
    http.handler = [&](const Request &r) -> Response {
        if (r.method == "PUT" && r.target == "/api/me/drive/root:/%E5%9B%BA/a.bin:/content") {
            simple = r.body;
            return {201, "{}", {}};
        }
        if (r.method == "POST" && r.target == "/api/me/drive/root:/%E5%9B%BA/big.bin:/createUploadSession")
            return {200, json({{"uploadUrl", http.base() + "/session"}}), {}};
        if (r.method == "PUT" && r.target == "/session" && r.header("authorization").isEmpty()) {
            ranges.append(r.header("content-range"));
            assembled += r.body;
            return {assembled.size() < 10 ? 202 : 201, "{}", {}};
        }
        return {404, {}, {}};
    };
    QTemporaryDir dir;
    const QString local = writeFile(dir, "0123456789");
    CloudFs fs(fakeProvider("onedrive", http), "cid", validToken().toString());
    QCOMPARE(runUpload(fs, local, "/固/a.bin"), QString());
    QCOMPARE(simple, QByteArray("0123456789"));

    CloudFs::setUploadLimitsForTesting(4, 4);  // 大于 4 字节就分块，每块 4 字节
    QSignalSpy progress(&fs, &RemoteFs::uploadProgress);
    QCOMPARE(runUpload(fs, local, "/固/big.bin"), QString());
    QCOMPARE(assembled, QByteArray("0123456789"));
    QCOMPARE(ranges, (QList<QByteArray>{"bytes 0-3/10", "bytes 4-7/10", "bytes 8-9/10"}));
    QVERIFY(!progress.isEmpty());
}

// 新建、删除、重命名(文件区在线文件夹里的操作)
void TestCloudFs::changesGraphAndDropbox()
{
    FakeHttp http;
    http.handler = [&](const Request &r) -> Response {
        if (r.method == "POST" && r.target == "/api/me/drive/root:/%E5%9B%BA:/children")
            return {QJsonDocument::fromJson(r.body).object().value("name").toString() == "已有" ? 409 : 201, "{}", {}};
        if (r.method == "PATCH" && r.target == "/api/me/drive/root:/%E5%9B%BA/a.bin:")
            return {200, "{}", {}};
        if (r.method == "DELETE" && r.target == "/api/me/drive/root:/%E5%9B%BA/a.bin:")
            return {204, {}, {}};
        if (r.target == "/api/files/create_folder_v2")
            return {409, json({{"error_summary", "path/conflict/folder/.."}}), {}};
        if (r.target == "/api/files/move_v2")
            return {409, json({{"error_summary", "to/conflict/file/.."}}), {}};
        if (r.target == "/api/files/delete_v2")
            return {409, json({{"error_summary", "path_lookup/not_found/.."}}), {}};
        return {500, {}, {}};
    };
    auto run = [](RemoteFs &fs, const std::function<void()> &op) {
        QSignalSpy changed(&fs, &RemoteFs::changed);
        op();
        if (!changed.wait(5000))
            return QStringLiteral("timeout");
        return changed.at(0).at(1).toString();
    };
    CloudFs graph(fakeProvider("onedrive", http), "cid", validToken().toString());
    QCOMPARE(run(graph, [&] { graph.makeDir("/固/新"); }), QString());
    QCOMPARE(run(graph, [&] { graph.makeDir("/固/已有"); }), QString());
    QCOMPARE(run(graph, [&] { graph.rename("/固/a.bin", "/固/b.bin", false); }), QString());
    QCOMPARE(QJsonDocument::fromJson(http.requests.last().body).object().value("name").toString(), QStringLiteral("b.bin"));
    QVERIFY(!QJsonDocument::fromJson(http.requests.last().body).object().contains("parentReference"));
    QCOMPARE(run(graph, [&] { graph.remove("/固/a.bin", false); }), QString());

    CloudFs dropbox(fakeProvider("dropbox", http), "cid", validToken().toString());
    QCOMPARE(run(dropbox, [&] { dropbox.makeDir("/固"); }), QString());  // 已经有了
    QCOMPARE(run(dropbox, [&] { dropbox.rename("/a", "/b", false); }), QStringLiteral("在线位置中已有同名的文件或文件夹"));
    QCOMPARE(run(dropbox, [&] { dropbox.remove("/a", false); }), QString());  // 已经没有了
}

void TestCloudFs::uploadDropbox()
{
    FakeHttp http;
    QList<QJsonObject> args;
    QByteArray assembled;
    http.handler = [&](const Request &r) -> Response {
        const QJsonObject arg = QJsonDocument::fromJson(r.header("dropbox-api-arg")).object();
        args.append(arg);
        if (r.target == "/content/files/upload") {
            assembled = r.body;
            return {200, "{}", {}};
        }
        if (r.target == "/content/files/upload_session/start")
            return {200, json({{"session_id", "S1"}}), {}};
        if (r.target == "/content/files/upload_session/append_v2") {
            if (arg.value("cursor").toObject().value("offset").toInt() != assembled.size())
                return {409, {}, {}};
            assembled += r.body;
            return {200, "null", {}};
        }
        if (r.target == "/content/files/upload_session/finish")
            return {200, "{}", {}};
        return {404, {}, {}};
    };
    QTemporaryDir dir;
    const QString local = writeFile(dir, "0123456789");
    CloudFs fs(fakeProvider("dropbox", http), "cid", validToken().toString());
    QCOMPARE(runUpload(fs, local, "/固/a.bin"), QString());
    QCOMPARE(assembled, QByteArray("0123456789"));
    QCOMPARE(args.last().value("path").toString(), QStringLiteral("/固/a.bin"));
    QCOMPARE(args.last().value("mode").toString(), QStringLiteral("overwrite"));

    assembled.clear();
    args.clear();
    CloudFs::setUploadLimitsForTesting(4, 4);
    QCOMPARE(runUpload(fs, local, "/固/a.bin"), QString());
    QCOMPARE(assembled, QByteArray("0123456789"));
    QCOMPARE(args.size(), 5);  // start、3 次 append、finish
    const QJsonObject finish = args.last();
    QCOMPARE(finish.value("cursor").toObject().value("offset").toInt(), 10);
    QCOMPARE(finish.value("commit").toObject().value("path").toString(), QStringLiteral("/固/a.bin"));
}

void TestCloudFs::uploadGoogle()
{
    FakeHttp http;
    QList<Request> sessions;
    QByteArray stored;
    http.handler = [&](const Request &r) -> Response {
        if (r.method == "GET" && r.target.startsWith("/api/files?"))
            return {200, R"({"files":[{"id":"G1","name":"a.bin","mimeType":"application/octet-stream","size":"1"}]})", {}};
        if (r.target.startsWith("/content/files")) {
            sessions.append(r);
            return {200, {}, "Location: " + http.base().toUtf8() + "/gsession\r\n"};
        }
        if (r.method == "PUT" && r.target == "/gsession") {
            stored = r.body;
            return {200, R"({"id":"G2"})", {}};
        }
        return {404, {}, {}};
    };
    QTemporaryDir dir;
    const QString local = writeFile(dir, "DATA");
    CloudFs fs(fakeProvider("googledrive", http), "cid", validToken().toString());
    // 已有同名文件：传新版本
    QCOMPARE(runUpload(fs, local, "/a.bin"), QString());
    QCOMPARE(sessions.last().method, QByteArray("PATCH"));
    QVERIFY(sessions.last().target.startsWith("/content/files/G1?uploadType=resumable"));
    QCOMPARE(stored, QByteArray("DATA"));
    // 新文件：放在父文件夹下
    QCOMPARE(runUpload(fs, local, "/新.bin"), QString());
    QCOMPARE(sessions.last().method, QByteArray("POST"));
    const QJsonObject meta = QJsonDocument::fromJson(sessions.last().body).object();
    QCOMPARE(meta.value("name").toString(), QStringLiteral("新.bin"));
    QCOMPARE(meta.value("parents").toArray().first().toString(), QStringLiteral("root"));
    QCOMPARE(sessions.last().header("x-upload-content-length"), QByteArray("4"));
}

void TestCloudFs::uploadBox()
{
    FakeHttp http;
    QByteArray multipart;
    QByteArray assembled;
    QList<QByteArray> digests;
    QJsonObject committed;
    int commits = 0;
    http.handler = [&](const Request &r) -> Response {
        if (r.target.startsWith("/api/folders/0/items"))
            return {200, R"({"total_count":1,"entries":[{"type":"folder","id":"9","name":"Sub"}]})", {}};
        if (r.method == "POST" && r.target == "/content/files/content") {
            multipart = r.body;
            return {201, R"({"entries":[{"id":"100"}]})", {}};
        }
        if (r.method == "POST" && r.target == "/content/files/upload_sessions")
            return {201, json({{"id", "U1"}, {"part_size", 4},
                               {"session_endpoints", QJsonObject{{"upload_part", http.base() + "/bpart"},
                                                                 {"commit", http.base() + "/bcommit"}}}}), {}};
        if (r.method == "PUT" && r.target == "/bpart") {
            assembled += r.body;
            digests.append(r.header("digest"));
            return {200, json({{"part", QJsonObject{{"offset", assembled.size() - r.body.size()}}}}), {}};
        }
        if (r.method == "POST" && r.target == "/bcommit") {
            committed = QJsonDocument::fromJson(r.body).object();
            if (++commits == 1)
                return {202, {}, "Retry-After: 1\r\n"};
            return {201, R"({"entries":[{"id":"101"}]})", {}};
        }
        return {404, {}, {}};
    };
    QTemporaryDir dir;
    const QString local = writeFile(dir, "0123456789");
    CloudFs fs(fakeProvider("box", http), "cid", validToken().toString());
    QCOMPARE(runUpload(fs, local, "/a.bin"), QString());
    QVERIFY(multipart.contains("0123456789"));
    QVERIFY(multipart.contains("\"parent\":{\"id\":\"0\"}"));
    QCOMPARE(runUpload(fs, local, "/Sub"), QStringLiteral("在线位置中已有同名文件夹"));

    CloudFs::setUploadLimitsForTesting(4, 4);
    QSignalSpy uploaded(&fs, &RemoteFs::uploaded);
    fs.upload(local, "/big.bin");
    QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 1, 5000);
    QCOMPARE(uploaded.at(0).at(1).toString(), QString());
    QCOMPARE(assembled, QByteArray("0123456789"));
    QCOMPARE(digests.first(), "sha=" + QCryptographicHash::hash("0123", QCryptographicHash::Sha1).toBase64());
    QCOMPARE(committed.value("parts").toArray().size(), 3);
    QCOMPARE(commits, 2);
}

QTEST_MAIN(TestCloudFs)
#include "tst_cloudfs.moc"
