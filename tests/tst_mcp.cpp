#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTest>
#include <QTimer>

#include "ai/mcpbridge.h"
#include "data/commandstore.h"

namespace {

struct HttpReply
{
    int status = 0;
    QByteArray body;
    QByteArray sessionId;
};

HttpReply sendRequest(QNetworkAccessManager &nam, const QByteArray &method, const QUrl &url,
                      const QByteArray &body = {}, const QString &bearer = {})
{
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!bearer.isEmpty())
        req.setRawHeader("Authorization", "Bearer " + bearer.toUtf8());

    QNetworkReply *reply = nullptr;
    if (method == "GET")
        reply = nam.get(req);
    else if (method == "POST")
        reply = nam.post(req, body);
    else
        reply = nam.sendCustomRequest(req, method, body);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(5000);
    loop.exec();

    HttpReply out;
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.body = reply->readAll();
    out.sessionId = reply->rawHeader("Mcp-Session-Id");
    reply->deleteLater();
    return out;
}

QByteArray rpcBody(const QJsonValue &id, const QString &method, const QJsonObject &params = {})
{
    QJsonObject obj{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("method"), method},
    };
    if (!id.isUndefined())
        obj.insert(QStringLiteral("id"), id);
    if (!params.isEmpty())
        obj.insert(QStringLiteral("params"), params);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

} // namespace

class TestMcp : public QObject
{
    Q_OBJECT

private slots:
    void handshakeHealthAndReadOnlyList();
    void readAndWriteToolExecution();
    void bearerAuthAndErrorHandling();
};

void TestMcp::handshakeHealthAndReadOnlyList()
{
    Ai::McpBridgeServer server;
    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;  // 自动分配空闲端口
    cfg.allowWrite = false;
    QVERIFY(server.setConfig(cfg));
    QVERIFY(server.isListening());
    QVERIFY(server.listeningPort() > 0);

    QNetworkAccessManager nam;
    const QUrl healthUrl(QStringLiteral("http://127.0.0.1:%1/health").arg(server.listeningPort()));
    const HttpReply health = sendRequest(nam, "GET", healthUrl);
    QCOMPARE(health.status, 200);
    QCOMPARE(QJsonDocument::fromJson(health.body).object().value("status").toString(), QStringLiteral("ok"));

    const QUrl mcpUrl(cfg.endpointUrl(server.listeningPort()));
    const HttpReply init = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(1, QStringLiteral("initialize"), QJsonObject{{QStringLiteral("protocolVersion"), QStringLiteral("2025-03-26")}}));
    QCOMPARE(init.status, 200);
    QVERIFY(!init.sessionId.isEmpty());
    const QJsonObject initResult = QJsonDocument::fromJson(init.body).object().value("result").toObject();
    QCOMPARE(initResult.value("protocolVersion").toString(), QStringLiteral("2025-03-26"));
    QCOMPARE(initResult.value("serverInfo").toObject().value("name").toString(), QStringLiteral("velix"));
    QVERIFY(!initResult.value("instructions").toString().isEmpty());

    // 通知应返回 202
    const HttpReply notif = sendRequest(nam, "POST", mcpUrl,
                                        rpcBody(QJsonValue::Undefined, QStringLiteral("notifications/initialized")));
    QCOMPARE(notif.status, 202);

    // 仅只读模式：tools/list 不包含写操作工具
    const HttpReply listRo = sendRequest(nam, "POST", mcpUrl, rpcBody(2, QStringLiteral("tools/list")));
    QCOMPARE(listRo.status, 200);
    const QJsonArray roTools = QJsonDocument::fromJson(listRo.body).object().value("result").toObject().value("tools").toArray();
    QVERIFY(!roTools.isEmpty());
    for (const QJsonValue &v : roTools) {
        const QString name = v.toObject().value("name").toString();
        QVERIFY2(!Ai::toolRequiresApproval(name), qPrintable("只读模式不应暴露写工具: " + name));
    }

    // 开启写入权限后应列出更多工具
    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));
    const QUrl mcpUrl2(cfg.endpointUrl(server.listeningPort()));
    const HttpReply listRw = sendRequest(nam, "POST", mcpUrl2, rpcBody(3, QStringLiteral("tools/list")));
    QCOMPARE(listRw.status, 200);
    const QJsonArray rwTools = QJsonDocument::fromJson(listRw.body).object().value("result").toObject().value("tools").toArray();
    QVERIFY(rwTools.size() > roTools.size());
}

void TestMcp::readAndWriteToolExecution()
{
    QString lastSent;
    Ai::McpBridgeServer server;
    server.setHostProvider([&lastSent] {
        Ai::ToolHost host;
        host.readAppState = [] {
            return QJsonObject{
                {QStringLiteral("connected"), true},
                {QStringLiteral("connectionKind"), QStringLiteral("simulated")},
            };
        };
        host.sendToDevice = [&lastSent](const Command &cmd, QString *) {
            lastSent = cmd.content;
            return true;
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = false;
    QVERIFY(server.setConfig(cfg));

    QNetworkAccessManager nam;
    QUrl mcpUrl(cfg.endpointUrl(server.listeningPort()));

    // 只读工具调用成功并返回实时状态
    const HttpReply roCall = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(10, QStringLiteral("tools/call"),
                QJsonObject{{QStringLiteral("name"), QStringLiteral("get_app_state")},
                            {QStringLiteral("arguments"), QJsonObject{}}}));
    QCOMPARE(roCall.status, 200);
    const QJsonObject roRes = QJsonDocument::fromJson(roCall.body).object().value("result").toObject();
    QCOMPARE(roRes.value("isError").toBool(), false);
    const QString roText = roRes.value("content").toArray().first().toObject().value("text").toString();
    QVERIFY(roText.contains(QStringLiteral("simulated")));

    // 只读模式下直接调用写工具被拒绝
    const HttpReply denied = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(11, QStringLiteral("tools/call"),
                QJsonObject{{QStringLiteral("name"), QStringLiteral("send_command")},
                            {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("data"), QStringLiteral("PING")}}}}));
    QCOMPARE(denied.status, 200);
    const QJsonObject deniedRes = QJsonDocument::fromJson(denied.body).object().value("result").toObject();
    QCOMPARE(deniedRes.value("isError").toBool(), true);
    QVERIFY(lastSent.isEmpty());

    // 开启写入后 send_command 正常下发
    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));
    mcpUrl = QUrl(cfg.endpointUrl(server.listeningPort()));
    const HttpReply allowed = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(12, QStringLiteral("tools/call"),
                QJsonObject{{QStringLiteral("name"), QStringLiteral("send_command")},
                            {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("data"), QStringLiteral("PING")}}}}));
    QCOMPARE(allowed.status, 200);
    const QJsonObject allowedRes = QJsonDocument::fromJson(allowed.body).object().value("result").toObject();
    QCOMPARE(allowedRes.value("isError").toBool(), false);
    QCOMPARE(lastSent, QStringLiteral("PING"));
}

void TestMcp::bearerAuthAndErrorHandling()
{
    Ai::McpBridgeServer server;
    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.authToken = QStringLiteral("secret-token-123");
    QVERIFY(server.setConfig(cfg));

    QNetworkAccessManager nam;
    const QUrl mcpUrl(cfg.endpointUrl(server.listeningPort()));

    // 缺少或错误 Token 返回 401
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping"))).status, 401);
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), QStringLiteral("wrong")).status, 401);

    // 正确 Token 正常响应
    const HttpReply ok = sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), cfg.authToken);
    QCOMPARE(ok.status, 200);
    QVERIFY(QJsonDocument::fromJson(ok.body).object().contains(QStringLiteral("result")));

    // 未知方法返回 -32601
    const HttpReply unknownMethod = sendRequest(nam, "POST", mcpUrl, rpcBody(2, QStringLiteral("no/such")), cfg.authToken);
    QCOMPARE(unknownMethod.status, 200);
    QCOMPARE(QJsonDocument::fromJson(unknownMethod.body).object().value("error").toObject().value("code").toInt(), -32601);

    // 未知工具返回 -32602
    const HttpReply unknownTool = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(3, QStringLiteral("tools/call"), QJsonObject{{QStringLiteral("name"), QStringLiteral("nope")}}),
        cfg.authToken);
    QCOMPARE(unknownTool.status, 200);
    QCOMPARE(QJsonDocument::fromJson(unknownTool.body).object().value("error").toObject().value("code").toInt(), -32602);

    // 无效 JSON 返回 400 / -32700
    const HttpReply badJson = sendRequest(nam, "POST", mcpUrl, "{broken", cfg.authToken);
    QCOMPARE(badJson.status, 400);
    QCOMPARE(QJsonDocument::fromJson(badJson.body).object().value("error").toObject().value("code").toInt(), -32700);
}

QTEST_GUILESS_MAIN(TestMcp)
#include "tst_mcp.moc"
