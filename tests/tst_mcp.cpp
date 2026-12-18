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
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include "ai/mcpbridge.h"
#include "comm/remotevelixsource.h"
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
    void handshakeHealthAndReadOnlyList();
    void readAndWriteToolExecution();
    void bearerAuthAndErrorHandling();
    void webConsoleAndRemoteApi();
    void remoteVelixClientEndToEnd();
    void mirrorKeepsSessionBetweenDevices();
    void mirrorTransfersContiguousSamples_data();
    void mirrorTransfersContiguousSamples();
    void serverBridgeStructuredRpc();
};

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
    cfg.authToken = QStringLiteral("secret-token-123");
    QVERIFY(server.setConfig(cfg));

    QNetworkAccessManager nam;
    const QUrl mcpUrl(cfg.endpointUrl(server.listeningPort()));

    // 缺少或错误 Token 返回 401
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping"))).status, 401);
    QCOMPARE(sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), QStringLiteral("wrong")).status, 401);

    QVERIFY(server.activeClients().isEmpty());
    // 正确 Token 正常响应
    const HttpReply ok = sendRequest(nam, "POST", mcpUrl, rpcBody(1, QStringLiteral("ping")), cfg.authToken);
    QCOMPARE(ok.status, 200);
    QVERIFY(QJsonDocument::fromJson(ok.body).object().contains(QStringLiteral("result")));

    // 未知方法返回 -32601
    const HttpReply unknownMethod = sendRequest(nam, "POST", mcpUrl, rpcBody(2, QStringLiteral("no/such")), cfg.authToken);
    QCOMPARE(unknownMethod.status, 200);
    QCOMPARE(QJsonDocument::fromJson(unknownMethod.body).object().value("error").toObject().value("code").toInt(), -32601);

    QCOMPARE(server.activeClients().size(), 1);
    QCOMPARE(server.activeClients().first().address, QStringLiteral("127.0.0.1"));
    QCOMPARE(server.activeClients().first().kind, QStringLiteral("MCP"));
    QCOMPARE(sendRequest(nam, "DELETE", mcpUrl, {}, cfg.authToken).status, 204);
    QVERIFY(server.activeClients().isEmpty());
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
    cfg.authToken = QStringLiteral("lan-token-xyz");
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
    const HttpReply cfgReply = sendRequest(nam, "GET", cfgUrl, {}, cfg.authToken);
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
    const HttpReply snap = sendRequest(nam, "GET", snapUrl, {}, cfg.authToken);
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
    const HttpReply snapSpan = sendRequest(nam, "GET", snapSpanUrl, {}, cfg.authToken);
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
    QCOMPARE(sendRequest(nam, "POST", toolUrl, sendPayload, cfg.authToken).status, 403);
    QVERIFY(lastSent.isEmpty());

    cfg.allowWrite = true;
    QVERIFY(server.setConfig(cfg));
    const QUrl toolUrl2(QStringLiteral("http://127.0.0.1:%1/api/tool").arg(server.listeningPort()));
    const HttpReply ok = sendRequest(nam, "POST", toolUrl2, sendPayload, cfg.authToken);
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
    cfg.authToken = QStringLiteral("pair-token");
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
    QVERIFY2(client.open(url, cfg.authToken, 50, &openErr), qPrintable(openErr));
    QTRY_VERIFY_WITH_TIMEOUT(client.isOpen(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(store.totalFrames() >= 1 && decodedMeta.size() == 2, 3000);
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

void TestMcp::mirrorTransfersContiguousSamples_data()
{
    QTest::addColumn<bool>("webMirror");
    QTest::newRow("desktop") << false;
    QTest::newRow("web") << true;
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
    QVERIFY(mirror.open(QStringLiteral("127.0.0.1:%1").arg(server.listeningPort()), {}, 80));
    QTRY_COMPARE(browser.totalFrames(), 2000);
    QTest::qWait(270); // 多次空轮询不能重复追加最新值或因网络间隔补空白
    QCOMPARE(browser.totalFrames(), 2000);
    QCOMPARE(batches, 1);
    append(80);
    QTRY_COMPARE(browser.totalFrames(), 2080);
    append(920);
    QTRY_COMPARE(browser.totalFrames(), 3000);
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

QTEST_GUILESS_MAIN(TestMcp)
#include "tst_mcp.moc"
