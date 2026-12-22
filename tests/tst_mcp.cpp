#include <QDir>
#include <cmath>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QSettings>
#include <QScopeGuard>
#include <QUuid>
#include <QTest>
#include <QTimer>
#ifdef VELIX_HAS_WEBSOCKETS
#include <QWebSocket>
#include "comm/relaychannel.h"
#include <QtEndian>
#endif

#include "ai/mcpbridge.h"
#include "comm/remotevelixsource.h"
#include "comm/remoteaccess.h"
#include "comm/serverbridge.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "data/commandstore.h"
#include "data/timewindow.h"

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
    void lanHostSelection();
    void rotateSharedKey();
    void sharedKeyMigration();
    void handshakeHealthAndReadOnlyList();
    void readAndWriteToolExecution();
    void bearerAuthAndErrorHandling();
    void webConsoleAndRemoteApi();
    void remoteVelixClientEndToEnd();
    void mirrorKeepsSessionBetweenDevices();
#ifdef VELIX_HAS_WEBSOCKETS
    void streamBackpressureAndReadOnly();
    void relayEndpoints();
#endif
    void mirrorTransfersContiguousSamples_data();
    void mirrorTransfersContiguousSamples();
    void remoteCommandSyncAndBinaryWrite();
    void serverBridgeStructuredRpc();
};

void TestMcp::sharedKeyMigration()
{
    const auto org = QCoreApplication::organizationName();
    const auto app = QCoreApplication::applicationName();
    QCoreApplication::setOrganizationName("VelixRemoteTest");
    QCoreApplication::setApplicationName(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto cleanup = qScopeGuard([&] {
        QSettings().clear();
        QCoreApplication::setOrganizationName(org);
        QCoreApplication::setApplicationName(app);
    });
    using Config = Ai::McpBridgeServer::Config;
    QSettings settings;
    auto first = Config::load();
    QVERIFY(RemoteAccess::valid(first.accessKey));
    QCOMPARE(first.accessKey, Config::load().accessKey);
    QVERIFY(first.directToken().isEmpty());
    settings.clear();
    settings.setValue("mcp/relaySecret", first.accessKey);
    QCOMPARE(Config::load().accessKey, first.accessKey);
    settings.clear();
    settings.setValue("mcp/authToken", "old-lan-token");
    settings.setValue("mcp/relaySecret", first.accessKey);
    settings.setValue("mcp/relayHostKey", "registration");
    auto merged = Config::load();
    QVERIFY(RemoteAccess::valid(merged.accessKey));
    QVERIFY(merged.accessKey != first.accessKey);
    QVERIFY(!merged.directToken().isEmpty());
    QVERIFY(!settings.contains("mcp/authToken"));
    QVERIFY(!settings.contains("mcp/relaySecret"));
    merged.accessKey = RemoteAccess::generate();
    merged.save();
    QCOMPARE(Config::load().accessKey, merged.accessKey);
    QCOMPARE(Config::load().relayHostKey, "registration");
}

void TestMcp::rotateSharedKey()
{
    Ai::McpBridgeServer server;
    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = cfg.requireLocalKey = cfg.selfHosted = true;
    cfg.port = 0;
    cfg.relayUrl = "https://relay.example.com";
    cfg.accessKey = RemoteAccess::generate();
    const auto old = cfg.accessKey;
    const auto bearer = cfg.directToken();
    const auto link = cfg.shareUrl();
    QVERIFY(old != bearer);
    QVERIFY(!link.contains(old));
    QVERIFY(server.setConfig(cfg));
    QNetworkAccessManager nam;
    auto check = [&](const QString &token) {
        return sendRequest(nam, "GET", QUrl(cfg.webUrl(server.listeningPort()) + "api/snapshot"), {}, token).status;
    };
    QCOMPARE(check(old), 401);
    QCOMPARE(check(bearer), 200);
    RemoteVelixSource viewer;
    QVERIFY(viewer.open(cfg.webUrl(server.listeningPort()), old));
    QTRY_VERIFY(viewer.online());
    cfg.accessKey = RemoteAccess::generate();
    QVERIFY(server.setConfig(cfg));
    QVERIFY(cfg.directToken() != bearer);
    QCOMPARE(check(bearer), 401);
    QCOMPARE(check(cfg.directToken()), 200);
#ifdef VELIX_HAS_WEBSOCKETS
    QVERIFY(cfg.shareUrl() != link);
    QTRY_VERIFY(!viewer.streaming());
    QVERIFY(!viewer.open(link, cfg.accessKey));
    QVERIFY(!viewer.open(cfg.shareUrl(), old));
#endif
    QVERIFY(viewer.open(cfg.webUrl(server.listeningPort()), cfg.accessKey));
    QTRY_VERIFY(viewer.online());
}

void TestMcp::lanHostSelection()
{
    Ai::McpBridgeServer::Config cfg;
    const QStringList ips{QStringLiteral("192.168.1.23"), QStringLiteral("172.18.0.1")};
    QCOMPARE(cfg.preferredHost(ips), QStringLiteral("127.0.0.1"));
    cfg.allowLan = true;
    QCOMPARE(cfg.preferredHost(ips), ips.first());
    cfg.lanIp = ips.last();
    QCOMPARE(cfg.preferredHost(ips), ips.last());
    QCOMPARE(cfg.preferredHost({ips.first()}), ips.first());
    QCOMPARE(cfg.preferredHost({}), QStringLiteral("127.0.0.1"));
    QStringList labels;
    const auto local = Ai::McpBridgeServer::localLanAddresses(&labels);
    QCOMPARE(local.size(), labels.size());
    qInfo() << "LAN order:" << labels << local;
}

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
    cfg.accessKey = RemoteAccess::generate();
    cfg.requireLocalKey = true;
    QVERIFY(server.setConfig(cfg));

    QNetworkAccessManager nam;
    const QUrl mcpUrl(cfg.endpointUrl(server.listeningPort()));

    // 缺少或错误 Token 返回 401
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping"))).status, 401);
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), QStringLiteral("wrong")).status, 401);

    QVERIFY(server.activeClients().isEmpty());
    // 正确 Token 正常响应
    const HttpReply ok = sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), cfg.directToken());
    QCOMPARE(ok.status, 200);
    QVERIFY(QJsonDocument::fromJson(ok.body).object().contains(QStringLiteral("result")));

    // 未知方法返回 -32601
    const HttpReply unknownMethod = sendRequest(nam, "POST", mcpUrl, rpcBody(2, QStringLiteral("no/such")), cfg.directToken());
    QCOMPARE(unknownMethod.status, 200);
    QCOMPARE(QJsonDocument::fromJson(unknownMethod.body).object().value("error").toObject().value("code").toInt(), -32601);

    QCOMPARE(server.activeClients().size(), 1);
    QCOMPARE(server.activeClients().first().address, QStringLiteral("127.0.0.1"));
    QCOMPARE(server.activeClients().first().kind, QStringLiteral("MCP"));
    QCOMPARE(sendRequest(nam, "DELETE", mcpUrl, {}, cfg.directToken()).status, 204);
    QVERIFY(server.activeClients().isEmpty());
    // 未知工具返回 -32602
    const HttpReply unknownTool = sendRequest(
        nam, "POST", mcpUrl,
        rpcBody(3, QStringLiteral("tools/call"), QJsonObject{{QStringLiteral("name"), QStringLiteral("nope")}}),
        cfg.directToken());
    QCOMPARE(unknownTool.status, 200);
    QCOMPARE(QJsonDocument::fromJson(unknownTool.body).object().value("error").toObject().value("code").toInt(), -32602);

    // 无效 JSON 返回 400 / -32700
    const HttpReply badJson = sendRequest(nam, "POST", mcpUrl, "{broken", cfg.directToken());
    QCOMPARE(badJson.status, 400);
    QCOMPARE(QJsonDocument::fromJson(badJson.body).object().value("error").toObject().value("code").toInt(), -32700);
}

void TestMcp::webConsoleAndRemoteApi()
{
    Ai::McpBridgeServer server;

    // 开放局域网但没设令牌应拒绝启动
    Ai::McpBridgeServer::Config badLan;
    badLan.enabled = true;
    badLan.allowLan = true;
    badLan.port = 0;
    QVERIFY(!server.setConfig(badLan));
    QVERIFY(!server.isListening());
    QVERIFY(!server.lastError().isEmpty());

    QString lastSent;
    ChannelStore store;
    store.applyMeta({{QStringLiteral("Speed"), QStringLiteral("rpm")}, {QStringLiteral("Current"), QStringLiteral("A")}});
    for (int f = 0; f < 40; ++f)
        store.appendFrames({{1500.0f + float(f), 2.5f + float(f) * 0.1f}});
    TimeWindow timeWindow(&store);

    server.setHostProvider([&lastSent, &store, &timeWindow] {
        Ai::ToolHost host;
        host.channels = &store;
        host.timeWindow = &timeWindow;
        host.readAppState = [] {
            return QJsonObject{{QStringLiteral("connected"), true}, {QStringLiteral("connectionKind"), QStringLiteral("modbus")}};
        };
        host.readWorkspaceLayout = [] {
            return QJsonObject{
                {QStringLiteral("columns"), 240},
                {QStringLiteral("rowHeightPx"), 5},
                {QStringLiteral("currentPage"), 0},
                {QStringLiteral("pages"), QJsonArray{QJsonObject{
                    {QStringLiteral("index"), 0},
                    {QStringLiteral("name"), QStringLiteral("监控")},
                    {QStringLiteral("tiles"), QJsonArray{QJsonObject{
                        {QStringLiteral("index"), 0},
                        {QStringLiteral("type"), QStringLiteral("waveform")},
                        {QStringLiteral("title"), QStringLiteral("示波器 1")},
                        {QStringLiteral("x"), 0}, {QStringLiteral("y"), 0},
                        {QStringLiteral("w"), 120}, {QStringLiteral("h"), 48},
                    }}},
                }}},
            };
        };
        host.readConfigBundle = [] {
            return QJsonObject{{QStringLiteral("velix"), QStringLiteral("config")}, {QStringLiteral("parts"), QJsonObject{}}};
        };
        host.readRecentTerminal = [](int) {
            return QStringList{QStringLiteral("READY")};
        };
        host.sendToDevice = [&lastSent](const Command &cmd, QString *) {
            lastSent = cmd.content;
            return true;
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.allowLan = true;
    cfg.port = 0;
    cfg.allowWrite = false;
    cfg.accessKey = RemoteAccess::generate();
    QVERIFY(server.setConfig(cfg));
    QVERIFY(server.isListening());

    QNetworkAccessManager nam;
    const quint16 port = server.listeningPort();

    QTemporaryDir missing;
    QVERIFY(missing.isValid());
    server.setWasmDir(missing.path());
    const HttpReply page = sendRequest(nam, "GET", QUrl(cfg.webUrl(port)));
    QCOMPARE(page.status, 503);
    QVERIFY(page.body.contains("VELIX_WASM_DIR"));
    const HttpReply lite = sendRequest(nam, "GET", QUrl(QStringLiteral("http://127.0.0.1:%1/lite").arg(port)));
    QCOMPARE(lite.status, 404);
    QCOMPARE(sendRequest(nam, "GET", QUrl(cfg.webUrl(port)).resolved(QUrl("/lite.html"))).status, 404);

    // GET /api/config-bundle 需鉴权并返回桌面配置快照
    const QUrl cfgUrl(QStringLiteral("http://127.0.0.1:%1/api/config-bundle").arg(port));
    QCOMPARE(sendRequest(nam, "GET", cfgUrl).status, 401);
    const HttpReply cfgReply = sendRequest(nam, "GET", cfgUrl, {}, cfg.directToken());
    QCOMPARE(cfgReply.status, 200);
    QCOMPARE(QJsonDocument::fromJson(cfgReply.body).object().value("velix").toString(), QStringLiteral("config"));

    // 存在 WASM 产物目录时，GET / 返回完整 WASM 壳且安全提供 .wasm/.js 静态资源
    QTemporaryDir fakeWasm;
    QVERIFY(fakeWasm.isValid());
    {
        QFile f1(fakeWasm.filePath(QStringLiteral("Velix.wasm")));
        QVERIFY(f1.open(QIODevice::WriteOnly));
        f1.write("WASM_MAGIC");
        QFile f2(fakeWasm.filePath(QStringLiteral("Velix.js")));
        QVERIFY(f2.open(QIODevice::WriteOnly));
        f2.write("window.Velix_entry = () => {};");
    }
    QFile stale(fakeWasm.filePath(QStringLiteral("lite.html")));
    QVERIFY(stale.open(QIODevice::WriteOnly));
    stale.write("old");
    stale.close();
    server.setWasmDir(fakeWasm.path());
    QCOMPARE(sendRequest(nam, "GET", QUrl(cfg.webUrl(port))).status, 503);
    QFile loader(fakeWasm.filePath(QStringLiteral("qtloader.js")));
    QVERIFY(loader.open(QIODevice::WriteOnly));
    loader.write("// loader");
    loader.close();
    const HttpReply wasmIndex = sendRequest(nam, "GET", QUrl(cfg.webUrl(port)));
    QCOMPARE(wasmIndex.status, 200);
    QCOMPARE(sendRequest(nam, "GET", QUrl(cfg.webUrl(port)).resolved(QUrl("/lite.html"))).status, 404);
    QVERIFY(!wasmIndex.body.contains("/lite"));
    QVERIFY(wasmIndex.body.contains("Velix 远程控制台"));
    QVERIFY(wasmIndex.body.contains("Velix.js"));
    const HttpReply wasmBin = sendRequest(nam, "GET", QUrl(QStringLiteral("http://127.0.0.1:%1/Velix.wasm").arg(port)));
    QCOMPARE(wasmBin.status, 200);
    QCOMPARE(wasmBin.body, QByteArrayLiteral("WASM_MAGIC"));
    // 禁止路径穿越
    QCOMPARE(sendRequest(nam, "GET", QUrl(QStringLiteral("http://127.0.0.1:%1/../CMakeLists.txt").arg(port))).status, 404);
    server.setWasmDir({});

    // GET /api/snapshot 未带令牌被拒，带正确令牌返回实时快照
    const QUrl snapUrl(QStringLiteral("http://127.0.0.1:%1/api/snapshot").arg(port));
    QCOMPARE(sendRequest(nam, "GET", snapUrl).status, 401);
    const HttpReply snap = sendRequest(nam, "GET", snapUrl, {}, cfg.directToken());
    QCOMPARE(snap.status, 200);
    const QJsonObject snapJson = QJsonDocument::fromJson(snap.body).object();
    QCOMPARE(snapJson.value("allowWrite").toBool(), false);
    QCOMPARE(snapJson.value("channels").toArray().size(), 2);
    QCOMPARE(snapJson.value("channels").toArray().first().toObject().value("name").toString(), QStringLiteral("Speed"));
    QVERIFY(!snapJson.value("channels").toArray().first().toObject().value("color").toString().isEmpty());
    QCOMPARE(snapJson.value("terminal").toArray().first().toString(), QStringLiteral("READY"));
    QCOMPARE(snapJson.value("workspace").toObject().value("columns").toInt(), 240);
    QCOMPARE(snapJson.value("workspace").toObject().value("pages").toArray().size(), 1);
    const QJsonObject wf = snapJson.value("waveform").toObject();
    QCOMPARE(wf.value("totalFrames").toInteger(), 40);
    QCOMPARE(wf.value("frames").toArray().size(), 40);
    QCOMPARE(wf.value("series").toObject().value("0").toArray().size(), 40);

    // 支持 span 查询参数控制波形采样窗口
    const QUrl snapSpanUrl(QStringLiteral("http://127.0.0.1:%1/api/snapshot?span=20&points=20").arg(port));
    const HttpReply snapSpan = sendRequest(nam, "GET", snapSpanUrl, {}, cfg.directToken());
    QCOMPARE(snapSpan.status, 200);
    const QJsonObject wfSpan = QJsonDocument::fromJson(snapSpan.body).object().value("waveform").toObject();
    QCOMPARE(wfSpan.value("frames").toArray().size(), 20);
    QCOMPARE(wfSpan.value("firstFrame").toInteger(), 20);

    // POST /api/tool 在只读模式下拒绝写操作(403)，开启写入后正常执行(200)
    const QUrl toolUrl(QStringLiteral("http://127.0.0.1:%1/api/tool").arg(port));
    const QByteArray sendPayload = QJsonDocument(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("send_command")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("data"), QStringLiteral("START")}}},
    }).toJson(QJsonDocument::Compact);
    QCOMPARE(sendRequest(nam, "POST", toolUrl, sendPayload, cfg.directToken()).status, 403);
    QVERIFY(lastSent.isEmpty());

    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));
    const QUrl toolUrl2(QStringLiteral("http://127.0.0.1:%1/api/tool").arg(server.listeningPort()));
    const HttpReply ok = sendRequest(nam, "POST", toolUrl2, sendPayload, cfg.directToken());
    QCOMPARE(ok.status, 200);
    QCOMPARE(QJsonDocument::fromJson(ok.body).object().value("ok").toBool(), true);
    QCOMPARE(lastSent, QStringLiteral("START"));
}

void TestMcp::remoteVelixClientEndToEnd()
{
    QString lastSent;
    Ai::McpBridgeServer server;
    server.setHostProvider([&lastSent] {
        Ai::ToolHost host;
        host.readAppState = [] { return QJsonObject{{QStringLiteral("connected"), true}}; };
        host.readChannels = [] {
            return QList<QPair<QString, double>>{{QStringLiteral("BusV"), 24.5}, {QStringLiteral("Temp"), 36.25}};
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
    cfg.allowWrite = true;
    cfg.accessKey = RemoteAccess::generate();
    cfg.requireLocalKey = true;
    QVERIFY(server.setConfig(cfg));

    const QString url = QStringLiteral("127.0.0.1:%1").arg(server.listeningPort());

    // 错误令牌应触发 errorOccurred 且不打开
    {
        RemoteVelixSource badClient;
        QString errMsg;
        QObject::connect(&badClient, &DataSource::errorOccurred, [&](const QString &e) { errMsg = e; });
        QVERIFY(badClient.open(url, QStringLiteral("wrong-token"), 50));
        QTRY_VERIFY_WITH_TIMEOUT(!errMsg.isEmpty(), 3000);
        QVERIFY(!badClient.isOpen());
    }

    // 正确令牌：拉取通道名与实时帧并送入 StreamDecoder -> ChannelStore，同时转发写指令
    RemoteVelixSource client;
    StreamDecoder decoder;
    ChannelStore store;
    QList<ChannelMeta> decodedMeta;
    QObject::connect(&client, &DataSource::bytesReceived, &decoder, &StreamDecoder::feed);
    QObject::connect(&decoder, &StreamDecoder::channelInfoReceived, &store, [&](const QList<ChannelMeta> &meta) {
        decodedMeta = meta;
    });
    QObject::connect(&decoder, &StreamDecoder::framesDecoded, &store, &ChannelStore::appendFrames);

    QString openErr;
    QVERIFY2(client.open(url, cfg.accessKey, 50, &openErr), qPrintable(openErr));
    QTRY_VERIFY_WITH_TIMEOUT(client.isOpen(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(store.totalFrames() >= 1 && decodedMeta.size() == 2, 3000);
#ifdef VELIX_HAS_WEBSOCKETS
    QVERIFY(client.streaming());
#endif
    QCOMPARE(store.count(), 2);
    QCOMPARE(decodedMeta.at(0).name, QStringLiteral("BusV"));
    QCOMPARE(decodedMeta.at(1).name, QStringLiteral("Temp"));
    QVERIFY(qAbs(store.latestValue(0) - 24.5) < 0.01);
    QVERIFY(qAbs(store.latestValue(1) - 36.25) < 0.01);

    // 写入文本指令转发到远端设备
    QVERIFY(client.write("W 40001 123\r\n") > 0);
    QTRY_COMPARE_WITH_TIMEOUT(lastSent, QStringLiteral("W 40001 123\r\n"), 3000);

    client.close();
    QVERIFY(!client.isOpen());
}

#ifdef VELIX_HAS_WEBSOCKETS
void TestMcp::relayEndpoints()
{
    Ai::McpBridgeServer::Config cfg;
    cfg.selfHosted = true;
    cfg.accessKey = RelayChannel::newSecret();
    QVERIFY(!cfg.publicEnabled && !cfg.relayWrite);
    for (const auto url : {"http://example.com", "https://a:b@example.com", "https://example.com/sub",
                           "https://example.com?password=123", "ws://localhost"}) {
        cfg.relayUrl = url;
        QVERIFY(cfg.shareUrl().isEmpty());
    }
    cfg.relayUrl = "relay.example.com";
    QCOMPARE(cfg.relayBase(), "https://relay.example.com");
    cfg.relayUrl = "https://example.com/";
    const auto link = cfg.shareUrl();
    QVERIFY(link.startsWith("https://example.com/d/"));
    QVERIFY(!link.contains(cfg.accessKey));
    QCOMPARE(RemoteVelixSource::normalizeBaseUrl("relay.example.com").toString(), "https://relay.example.com/");
    QCOMPARE(RemoteVelixSource::normalizeBaseUrl("192.168.1.10").toString(), "http://192.168.1.10:27410/");
    QCOMPARE(RemoteVelixSource::normalizeBaseUrl("localhost:8111").toString(), "http://localhost:8111/");
    QCOMPARE(RemoteVelixSource::normalizeBaseUrl(link + "/").toString(), link);
    QVERIFY(!RemoteVelixSource::normalizeBaseUrl("https://example.com/d/123").isValid());
    RemoteVelixSource viewer;
    QVERIFY(!viewer.open(link, RelayChannel::newSecret()));
    QVERIFY(!viewer.open(link, {}));
    QVERIFY(!viewer.open(link + "?key=demo", cfg.accessKey));
    QVERIFY(!viewer.open("http" + link.mid(5), cfg.accessKey));
}

void TestMcp::streamBackpressureAndReadOnly()
{
    ChannelStore store;
    store.appendFrames({{1.f}});
    Ai::McpBridgeServer server;
    server.setHostProvider([&] {
        Ai::ToolHost host;
        host.channels = &store;
        return host;
    });
    Ai::McpBridgeServer::Config config;
    config.enabled = true;
    config.port = 0;
    config.accessKey = RemoteAccess::generate();
    config.requireLocalKey = true;
    QVERIFY(server.setConfig(config));
    QWebSocket client;
    int packets = 0;
    QJsonObject reply;
    connect(&client, &QWebSocket::textMessageReceived, this, [&](const QString &message) {
        reply = QJsonDocument::fromJson(message.toUtf8()).object();
    });
    connect(&client, &QWebSocket::binaryMessageReceived, this, [&](const QByteArray &packet) {
        QVERIFY(packet.size() >= 4);
        const auto length = qFromLittleEndian<quint32>(packet.constData());
        const auto header = QJsonDocument::fromJson(packet.mid(4, length)).object();
        const auto wf = header.value("waveform").toObject();
        QVERIFY(!wf.contains("samplesF32LE"));
        ++packets;
        if (packets == 1) QVERIFY(header.contains("workspace"));
        else QVERIFY(!header.contains("workspace"));
        if (packets == 7) {
            QCOMPARE(wf.value("firstFrame").toInteger(), 1);
            QCOMPARE(wf.value("count").toInt(), 80);
            QCOMPARE(packet.size() - 4 - length, 80 * 4);
        }
    });
    client.open(QUrl(QStringLiteral("ws://127.0.0.1:%1/api/live").arg(server.listeningPort())));
    QTRY_COMPARE(client.state(), QAbstractSocket::ConnectedState);
    client.sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{
        {"token", config.directToken()}, {"client", "web-tab-1"}, {"kind", "web"}
    }).toJson()));
    QTRY_COMPARE(server.activeClients().size(), 1);
    QTRY_COMPARE(packets, 6);
    for (int i = 0; i < 80; ++i) store.appendFrames({{float(i)}});
    QTest::qWait(120);
    QCOMPARE(packets, 6);
    client.sendTextMessage(R"({"id":1,"name":"send_command","arguments":{"data":"TEST"}})");
    QTRY_COMPARE(reply.value("id").toInt(), 1);
    QCOMPARE(reply.value("ok").toBool(true), false);
    client.sendTextMessage("ack");
    QTRY_COMPARE(packets, 7);
    client.close();
    QTRY_VERIFY(server.activeClients().isEmpty());
}
#endif

void TestMcp::mirrorTransfersContiguousSamples_data()
{
    QTest::addColumn<bool>("webMirror");
    QTest::addColumn<bool>("relay");
    QTest::newRow("desktop") << false << false;
    QTest::newRow("web") << true << false;
#ifdef VELIX_HAS_WEBSOCKETS
    if (qEnvironmentVariableIsSet("VELIX_TEST_RELAY")) {
        QTest::newRow("relay") << false << true;
        QTest::newRow("relayRoot") << true << true;
    }
#endif
}

void TestMcp::mirrorTransfersContiguousSamples()
{
    ChannelStore desktop(5000), browser(5000);
    TimeWindow clock(&desktop), view(&browser);
    clock.setFrameIntervalUs(1000);
    view.setExternalFrameClock(true);
    browser.beginLiveSession({});
    Ai::McpBridgeServer server;
    server.setHostProvider([&] {
        Ai::ToolHost host;
        host.channels = &desktop;
        host.timeWindow = &clock;
        host.readAppState = [] {
            return QJsonObject{{"connection", QJsonObject{{"status", "connected"}, {"session", "1"}}}};
        };
        return host;
    });
    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    QFETCH(bool, relay);
    if (relay) {
#ifdef VELIX_HAS_WEBSOCKETS
        cfg.publicEnabled = cfg.selfHosted = cfg.allowWrite = true;
        cfg.relayUrl = qEnvironmentVariable("VELIX_TEST_RELAY");
        cfg.accessKey = RelayChannel::newSecret();
        cfg.relayHostKey = qEnvironmentVariable("VELIX_HOST_KEY");
        QVERIFY(!cfg.shareUrl().isEmpty());
#endif
    }
    QVERIFY(server.setConfig(cfg));
    RemoteVelixSource mirror;
    QFETCH(bool, webMirror);
    mirror.setMirrorMode(webMirror);
    int batches = 0;
    connect(&mirror, &RemoteVelixSource::mirrorSamples, this,
            [&](qint64 first, const QJsonArray &channels, const QList<float> &samples, double dt) {
        QCOMPARE(dt, 1000.0);
        browser.appendMirrorBatch(first, channels, samples);
        if (!samples.isEmpty()) {
            view.noteLiveFrames();
            ++batches;
        }
    });
    auto append = [&](int n) {
        for (int i = 0; i < n; ++i) {
            const float f = desktop.totalFrames();
            desktop.appendFrames({{f, -f}});
        }
    };
    append(2000);
    if (relay) {
        QVERIFY(mirror.open(webMirror ? cfg.relayBase() : cfg.shareUrl(), cfg.accessKey, 80));
        QTRY_VERIFY(mirror.streaming());
        QVERIFY(!mirror.writable());
    } else {
        QVERIFY(mirror.open(QStringLiteral("127.0.0.1:%1").arg(server.listeningPort()), {}, 80));
    }
    QTRY_COMPARE(browser.totalFrames(), 2000);
#ifdef VELIX_HAS_WEBSOCKETS
    QVERIFY(mirror.streaming());
    QTRY_VERIFY(mirror.roundTripMs() >= 0);
    QVERIFY(mirror.lagMs(1960) >= 40);
#endif
    QTest::qWait(270); // 多次空轮询不能重复追加最新值或因网络间隔补空白
    QCOMPARE(browser.totalFrames(), 2000);
    QCOMPARE(batches, 1);
    append(80);
    QTRY_COMPARE(browser.totalFrames(), 2080);
#ifdef VELIX_HAS_WEBSOCKETS
    // 断开传输层，不断开设备。重连只补上还没收到的 920 帧。
    if (relay) {
        auto *peer = server.findChild<RelayChannel *>();
        QVERIFY(peer);
        peer->abort();
    } else {
        auto *peer = server.findChild<QWebSocket *>();
        QVERIFY(peer);
        peer->abort();
    }
    QTRY_VERIFY(mirror.reconnecting());
#endif
    append(920);
    QTRY_COMPARE(browser.totalFrames(), 3000);
#ifdef VELIX_HAS_WEBSOCKETS
    QVERIFY(mirror.streaming());
    QCOMPARE(batches, 3);
#endif
    for (int i = 0; i < 3000; ++i) {
        QCOMPARE(browser.valueAt(0, i), float(i));
        QCOMPARE(browser.valueAt(1, i), -float(i));
    }
    desktop.appendGap(2);
    append(1);
    QTRY_COMPARE(browser.totalFrames(), 3003);
    QVERIFY(std::isnan(browser.valueAt(0, 3001)));
    QCOMPARE(browser.valueAt(0, 3002), 3002.f);
    desktop.clear();
    append(20);
    QTRY_COMPARE(browser.totalFrames(), 20);
    QCOMPARE(browser.valueAt(0, 19), 19.f);
    mirror.close();
}

void TestMcp::mirrorKeepsSessionBetweenDevices()
{
    QString status = "disconnected";
    int session = 0;
    Ai::McpBridgeServer server;
    server.setHostProvider([&] {
        Ai::ToolHost host;
        host.readAppState = [&] {
            return QJsonObject{{"connection", QJsonObject{{"status", status}, {"session", QString::number(session)}}}};
        };
        host.readChannels = [] { return QList<QPair<QString, double>>{{"last", 1.0}}; };
        host.controlConnection = [&](const QString &action, const QString &kind, const QJsonObject &settings,
                                     const QString &, QString *) {
            if (action == "disconnect") status = "disconnected";
            else if (action == "connect" && kind == "serial" && settings.value("baud") == "115200") {
                status = "connected";
                ++session;
            } else return false;
            return true;
        };
        return host;
    });
    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));
    RemoteVelixSource mirror;
    mirror.setMirrorMode(true);
    int opened = 0, closed = 0, frames = 0, snapshots = 0;
    connect(&mirror, &DataSource::opened, this, [&] { ++opened; });
    connect(&mirror, &DataSource::closed, this, [&] { ++closed; });
    connect(&mirror, &DataSource::bytesReceived, this, [&] { ++frames; });
    connect(&mirror, &RemoteVelixSource::snapshotReceived, this, [&] { ++snapshots; });
    QVERIFY(mirror.open(QStringLiteral("127.0.0.1:%1").arg(server.listeningPort()), {}, 40));
    QTRY_VERIFY(snapshots >= 2);
    QVERIFY(mirror.online() && !mirror.isOpen());
    QCOMPARE(frames, 0);
    auto check = [](bool ok, const QString &message) { QVERIFY2(ok, qPrintable(message)); };
    mirror.callTool("control_connection", {{"action", "connect"}, {"kind", "serial"},
                                            {"settings", QJsonObject{{"baud", "115200"}}}}, check);
    QTRY_COMPARE(opened, 1);
    QVERIFY(frames > 0);
    bool rejected = false;
    mirror.callTool("control_connection", {{"action", "disconnect"}, {"expected", QJsonObject{{"session", "0"}}}},
                    [&](bool ok, const QString &) { rejected = !ok; });
    QTRY_VERIFY(rejected);
    QCOMPARE(status, QString("connected"));
    mirror.callTool("control_connection", {{"action", "disconnect"}, {"expected", QJsonObject{
        {"session", QString::number(session)}, {"status", status}}}}, check);
    QTRY_COMPARE(closed, 1);
    const int previous = frames;
    const int polls = snapshots;
    QTRY_VERIFY(snapshots >= polls + 2);
    QCOMPARE(frames, previous);
    QVERIFY(mirror.online() && !mirror.isOpen());
    QVERIFY(mirror.write("test") < 0);
    status = "connected";
    ++session;
    QTRY_COMPARE(opened, 2);
    ++session; // 两次轮询之间桌面已完成断开和重连
    QTRY_COMPARE(opened, 3);
    QCOMPARE(closed, 2);
    mirror.close();
    QVERIFY(!mirror.online());
}

void TestMcp::serverBridgeStructuredRpc()
{
    QTcpServer relay;
    QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
    QTcpSocket *peer = nullptr;
    QByteArray receivedFromBridge;
    QObject::connect(&relay, &QTcpServer::newConnection, [&] {
        peer = relay.nextPendingConnection();
        QObject::connect(peer, &QTcpSocket::readyRead, [&] {
            receivedFromBridge.append(peer->readAll());
        });
    });

    ChannelStore store;
    ServerBridge bridge(&store);
    QByteArray rawForwarded;
    QString rpcSent;
    QObject::connect(&bridge, &ServerBridge::commandReceived, [&](const QByteArray &data) {
        rawForwarded.append(data);
    });
    bridge.setRpcHandler([&rpcSent](const QString &tool, const QJsonObject &arguments, ServerBridge::RpcDone done) {
        Ai::ToolHost host;
        host.sendToDevice = [&rpcSent](const Command &cmd, QString *) {
            rpcSent = cmd.content;
            return true;
        };
        Ai::executeTool(Ai::ToolCall{QStringLiteral("rpc"), tool, arguments}, host,
                        [done = std::move(done)](Ai::ToolResult res) { done(res.ok, res.output); });
    });

    ServerBridge::Config cfg;
    cfg.enabled = true;
    cfg.kind = ServerBridge::Config::Kind::Tcp;
    cfg.host = QStringLiteral("127.0.0.1");
    cfg.port = relay.serverPort();
    cfg.upload = ServerBridge::Config::Upload::Off;
    cfg.allowCommands = true;
    bridge.setConfig(cfg);

    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr && bridge.state() == ServerBridge::State::Connected, 3000);

    // 1. 普通字节原样转发（向后兼容）
    peer->write("AT\r\n");
    peer->flush();
    QTRY_COMPARE_WITH_TIMEOUT(rawForwarded, QByteArray("AT\r\n"), 3000);
    QVERIFY(rpcSent.isEmpty());

    // 2. 结构化 JSON RPC 执行工具并回传结果
    const QByteArray rpcReq = QJsonDocument(QJsonObject{
        {QStringLiteral("velixRpc"), 1},
        {QStringLiteral("id"), QStringLiteral("r1")},
        {QStringLiteral("tool"), QStringLiteral("send_command")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("data"), QStringLiteral("PING")}}},
    }).toJson(QJsonDocument::Compact);
    peer->write(rpcReq);
    peer->flush();

    QTRY_COMPARE_WITH_TIMEOUT(rpcSent, QStringLiteral("PING"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(receivedFromBridge.contains('\n'), 3000);
    const QJsonObject reply = QJsonDocument::fromJson(receivedFromBridge.trimmed()).object();
    QCOMPARE(reply.value("velixRpcReply").toInt(), 1);
    QCOMPARE(reply.value("id").toString(), QStringLiteral("r1"));
    QCOMPARE(reply.value("tool").toString(), QStringLiteral("send_command"));
    QCOMPARE(reply.value("ok").toBool(), true);
}

void TestMcp::remoteCommandSyncAndBinaryWrite()
{
    CommandStore desktopCommands;
    Command hexCmd;
    hexCmd.id = QStringLiteral("cmd-hex");
    hexCmd.name = QStringLiteral("启动电机");
    hexCmd.content = QStringLiteral("AA 55 80 90");
    hexCmd.format = Command::Format::Hex;
    hexCmd.checksum = Checksum::Type::Crc16Modbus;
    desktopCommands.add(hexCmd);

    Command textCmd;
    textCmd.id = QStringLiteral("cmd-text");
    textCmd.name = QStringLiteral("查询状态");
    textCmd.content = QStringLiteral("STAT");
    textCmd.format = Command::Format::Text;
    textCmd.lineEnding = "\n";
    desktopCommands.add(textCmd);

    QList<QByteArray> sentPayloads;
    Ai::McpBridgeServer server;
    server.setHostProvider([&] {
        Ai::ToolHost host;
        host.commands = &desktopCommands;
        host.readAppState = [] {
            return QJsonObject{{"connection", QJsonObject{{"status", "connected"}, {"session", "1"}}}};
        };
        host.sendToDevice = [&sentPayloads](const Command &cmd, QString *error) {
            bool ok = false;
            const QByteArray bytes = cmd.payload(&ok);
            if (!ok || bytes.isEmpty()) {
                if (error) *error = QStringLiteral("bad payload");
                return false;
            }
            sentPayloads.append(bytes);
            return true;
        };
        return host;
    });

    Ai::McpBridgeServer::Config cfg;
    cfg.enabled = true;
    cfg.port = 0;
    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));

    RemoteVelixSource remote;
    QJsonArray receivedCommands;
    connect(&remote, &RemoteVelixSource::snapshotReceived, this, [&](const QJsonObject &snap) {
        if (snap.contains(QStringLiteral("commands")))
            receivedCommands = snap.value(QStringLiteral("commands")).toArray();
    });

    QVERIFY(remote.open(QStringLiteral("http://127.0.0.1:%1").arg(server.listeningPort()), cfg.accessKey, 50));
    QTRY_VERIFY_WITH_TIMEOUT(remote.isOpen() && remote.writable() && receivedCommands.size() == 2, 3000);

    // 1. 远端收到的指令完整保留 format / lineEnding / checksum，还原后的字节流与桌面端完全一致
    CommandStore clientCommands;
    clientCommands.loadJson(receivedCommands);
    QCOMPARE(clientCommands.count(), 2);
    const int hexIdx = clientCommands.indexOf(QStringLiteral("cmd-hex"));
    QVERIFY(hexIdx >= 0);
    bool desktopOk = false, clientOk = false;
    const QByteArray expectedHex = desktopCommands.at(0).payload(&desktopOk);
    const QByteArray clientHex = clientCommands.at(hexIdx).payload(&clientOk);
    QVERIFY(desktopOk && clientOk);
    QCOMPARE(clientHex, expectedHex);

    const int textIdx = clientCommands.indexOf(QStringLiteral("cmd-text"));
    QVERIFY(textIdx >= 0);
    QCOMPARE(clientCommands.at(textIdx).lineEnding, QByteArray("\n"));

    // 2. 通过 RemoteVelixSource::write 发送含 >=0x80 非 UTF-8 字节的 HEX 指令时，不应被 UTF-8 破坏
    const QByteArray rawHighBytes = QByteArray::fromHex("AA558090");
    QCOMPARE(remote.write(rawHighBytes), rawHighBytes.size());
    QTRY_COMPARE_WITH_TIMEOUT(sentPayloads.size(), 1, 3000);
    QCOMPARE(sentPayloads.last(), rawHighBytes);

    // 发送完整带校验的按钮指令字节流也原样到达桌面端
    QCOMPARE(remote.write(clientHex), clientHex.size());
    QTRY_COMPARE_WITH_TIMEOUT(sentPayloads.size(), 2, 3000);
    QCOMPARE(sentPayloads.last(), expectedHex);

    // 3. 只读模式下 write 返回 -1 并发出明确提示，不假报发送成功
    cfg.allowWrite = false;
    QVERIFY(server.setConfig(cfg));
    QTRY_VERIFY_WITH_TIMEOUT(!remote.writable(), 3000);
    QSignalSpy noticeSpy(&remote, &DataSource::notice);
    QCOMPARE(remote.write("PING\r\n"), qint64(-1));
    QCOMPARE(noticeSpy.count(), 1);
    QVERIFY(noticeSpy.first().first().toString().contains(QStringLiteral("只读")));
}

QTEST_GUILESS_MAIN(TestMcp)
#include "tst_mcp.moc"
