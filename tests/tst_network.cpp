// 网络数据源：TCP 客户端、TCP 服务器、UDP。在本机自己连自己(127.0.0.1)，测收发和断开
#include <QNetworkDatagram>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUdpSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <cstring>
#include "comm/appupdater.h"

#include "comm/tcpclientsource.h"
#include "comm/serverbridge.h"
#include "data/channelstore.h"
#include "comm/tcpserversource.h"
#include "comm/udpsource.h"
#include "comm/updatechecker.h"

// 用可控的异步回复覆盖下载成功、损坏和取消，不依赖外网或真实安装包。
class PackageReply : public QNetworkReply
{
public:
    PackageReply(const QNetworkRequest &request, const QByteArray &bytes, QObject *parent)
        : QNetworkReply(parent), m_bytes(bytes)
    {
        setRequest(request);
        setUrl(request.url());
        open(QIODevice::ReadOnly);
        QTimer::singleShot(10, this, [this] {
            if (isFinished()) return;
            emit readyRead();
            if (isFinished()) return;
            setFinished(true);
            emit finished();
        });
    }
    void abort() override
    {
        if (isFinished()) return;
        setError(OperationCanceledError, QStringLiteral("canceled"));
        setFinished(true);
        emit finished();
    }
    qint64 bytesAvailable() const override { return m_bytes.size() - m_offset + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char *data, qint64 max) override
    {
        const qint64 count = qMin(max, qint64(m_bytes.size()) - m_offset);
        if (!count) return -1;
        std::memcpy(data, m_bytes.constData() + m_offset, size_t(count));
        m_offset += count;
        return count;
    }
private:
    QByteArray m_bytes;
    qint64 m_offset = 0;
};
class PackageNetwork : public QNetworkAccessManager
{
public:
    QByteArray bytes = "package";
protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override
    { return new PackageReply(request, bytes, this); }
};

class TestNetwork : public QObject
{
    Q_OBJECT

private slots:
    void tcpClientSendsAndReceives();
    void tcpClientReportsRefused();
    void tcpClientReportsConnecting();
    void tcpServerTalksToClients();
    void udpRepliesToLastSender();
    void serverBridgeUploadsAndForwards();
    void serverBridgeConfigAndValues();
    void updateVersionsAndFormats();
    void updateCheckFallsBack();
    void updatePackagesAndDownload();
};

// 服务器转发(TCP)：设备的字节攒一会儿原样发上去；服务器发来的，允许远程下发时交出来；服务器断了 5 秒后重连
void TestNetwork::serverBridgeUploadsAndForwards()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    ChannelStore store;
    ServerBridge bridge(&store);
    ServerBridge::Config config;
    config.enabled = true;
    config.kind = ServerBridge::Config::Kind::Tcp;
    config.host = QStringLiteral("127.0.0.1");
    config.port = server.serverPort();
    config.upload = ServerBridge::Config::Upload::Raw;
    config.intervalMs = 30;
    config.allowCommands = true;
    QSignalSpy commands(&bridge, &ServerBridge::commandReceived);
    bridge.setConfig(config);
    bridge.deviceBytesReceived("early");  // 还没连上：先攒着
    QTRY_COMPARE(bridge.state(), ServerBridge::State::Connected);
    QTRY_VERIFY(server.hasPendingConnections());
    QTcpSocket *peer = server.nextPendingConnection();
    bridge.deviceBytesReceived("abc");
    bridge.deviceBytesReceived("def");
    QByteArray got;
    QTRY_VERIFY((got += peer->readAll()).contains("abcdef"));
    QVERIFY(got.startsWith("early"));
    QVERIFY(bridge.uploadedBytes() >= 11);

    peer->write("SET 1\n");
    QTRY_COMPARE(commands.count(), 1);
    QCOMPARE(commands.at(0).at(0).toByteArray(), QByteArray("SET 1\n"));

    // 不允许远程下发：服务器发来的不交出来(重连后生效)
    config.allowCommands = false;
    bridge.setConfig(config);
    QTRY_VERIFY(server.hasPendingConnections());
    QTcpSocket *second = server.nextPendingConnection();
    QTRY_COMPARE(bridge.state(), ServerBridge::State::Connected);
    second->write("SET 2\n");
    QTest::qWait(100);
    QCOMPARE(commands.count(), 1);

    // 服务器断了：等着重连
    second->disconnectFromHost();
    QTRY_COMPARE(bridge.state(), ServerBridge::State::Waiting);
    QVERIFY(bridge.stateText().contains(QStringLiteral("重连")));
    config.enabled = false;
    bridge.setConfig(config);
    QCOMPARE(bridge.state(), ServerBridge::State::Off);
}

// 设置存取；「最新值」上传的 JSON 内容；没填地址不连
void TestNetwork::serverBridgeConfigAndValues()
{
    ServerBridge::Config config;
    config.enabled = true;
    config.kind = ServerBridge::Config::Kind::WebSocket;
    config.url = QStringLiteral("ws://example/x");
    config.upload = ServerBridge::Config::Upload::Values;
    config.intervalMs = 5;  // 太小：按 20 ms
    config.commandTopic = QStringLiteral("a/b");
    const ServerBridge::Config loaded = ServerBridge::Config::fromJson(config.toJson());
    QVERIFY(loaded.kind == ServerBridge::Config::Kind::WebSocket);
    QVERIFY(loaded.upload == ServerBridge::Config::Upload::Values);
    QCOMPARE(loaded.intervalMs, 20);
    QCOMPARE(loaded.commandTopic, QStringLiteral("a/b"));
    QCOMPARE(ServerBridge::Config::fromJson(QJsonObject{}).enabled, false);

    ChannelStore store;
    QVERIFY(ServerBridge::valuesPayload(store, QDateTime::currentDateTime()).isEmpty());
    store.applyMeta({{QStringLiteral("Speed"), QStringLiteral("rpm")}, {QStringLiteral("Iq"), QStringLiteral("A")}});
    store.appendFrames({{1500.0f, 2.5f}});
    const QJsonObject json = QJsonDocument::fromJson(
        ServerBridge::valuesPayload(store, QDateTime(QDate(2026, 11, 21), QTime(10, 0)))).object();
    QCOMPARE(json.value("frame").toInt(), 0);
    QCOMPARE(json.value("values").toObject().value("Speed").toDouble(), 1500.0);
    QCOMPARE(json.value("values").toObject().value("Iq").toDouble(), 2.5);
    QVERIFY(json.value("time").toString().startsWith(QStringLiteral("2026-11-21T10:00:00")));

    ServerBridge bridge(&store);
    ServerBridge::Config empty;
    empty.enabled = true;
    empty.kind = ServerBridge::Config::Kind::Tcp;
    bridge.setConfig(empty);
    QCOMPARE(bridge.state(), ServerBridge::State::Waiting);
    QVERIFY(bridge.stateText().contains(QStringLiteral("没填服务器地址")));
}

void TestNetwork::tcpClientSendsAndReceives()
{
    QTcpServer device;  // 假装是设备开的服务器
    QVERIFY(device.listen(QHostAddress::LocalHost));

    TcpClientSource source;
    QSignalSpy opened(&source, &DataSource::opened);
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QSignalSpy closed(&source, &DataSource::closed);
    source.open(QStringLiteral("127.0.0.1"), device.serverPort());
    QVERIFY(opened.wait(3000));
    QVERIFY(source.isOpen());
    QTRY_VERIFY(device.hasPendingConnections());  // 上面等 opened 时连接已经进来了
    QTcpSocket *peer = device.nextPendingConnection();

    peer->write("hello\n");
    QVERIFY(received.wait(3000));
    QCOMPARE(received.first().first().toByteArray(), QByteArray("hello\n"));

    source.write("ping");
    QTRY_COMPARE(peer->bytesAvailable(), qint64(4));
    QCOMPARE(peer->readAll(), QByteArray("ping"));

    peer->disconnectFromHost();  // 设备那边断开：上位机要发 closed
    QVERIFY(closed.wait(3000));
    QVERIFY(!source.isOpen());
}

void TestNetwork::tcpClientReportsRefused()
{
    // 用一个 UDP socket 占住端口号：UDP 不监听 TCP，TCP 连这个端口会稳定被拒绝。
    // 不能像以前那样开 QTcpServer 再 close()：macOS 15 上关闭监听后，端口还会短暂
    // 接受连接，测试偶尔会先 opened 再 closed，被误判成“没连上却发断开”。
    QUdpSocket probe;
    QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
    const quint16 port = probe.localPort();

    TcpClientSource source;
    QSignalSpy opened(&source, &DataSource::opened);
    QSignalSpy error(&source, &DataSource::errorOccurred);
    QSignalSpy closed(&source, &DataSource::closed);
    source.open(QStringLiteral("127.0.0.1"), port);
    // Linux / macOS 上被拒绝马上报错；Windows 被拒绝后还会重试几次，2 秒多才报，留足时间
    QVERIFY(error.wait(10000));
    QVERIFY(!source.isOpen());
    QVERIFY(!source.isConnecting());  // 可以重新点连接
    if (opened.isEmpty()) {
        QCOMPARE(closed.count(), 0);  // 没连上过，不算"断开"
    } else {
        // 端口号可能刚好被别的本机 TCP 服务占用，连接短暂成功后又被关掉；
        // 这种情况 closed 是正确行为，但仍然要求它只能跟着 opened 出现
        QCOMPARE(opened.count(), 1);
        QCOMPARE(closed.count(), 1);
    }
}

// 正在连接：发起连接后马上是「正在连」(界面靠它把按钮换成「取消」、不让再连别的)，连上后就不是了；
// 中途 close 就是取消，回到都不是
void TestNetwork::tcpClientReportsConnecting()
{
    QTcpServer device;
    QVERIFY(device.listen(QHostAddress::LocalHost));

    TcpClientSource source;
    QVERIFY(!source.isConnecting());
    QSignalSpy connecting(&source, &DataSource::connectingChanged);
    QSignalSpy opened(&source, &DataSource::opened);
    source.open(QStringLiteral("127.0.0.1"), device.serverPort());
    QVERIFY(source.isConnecting());
    QVERIFY(!source.isOpen());
    QVERIFY(connecting.size() >= 1);
    QVERIFY(opened.wait(3000));
    QVERIFY(source.isOpen());
    QVERIFY(!source.isConnecting());
    source.close();
    QTRY_VERIFY(!source.isOpen());

    // 连接中途取消
    source.open(QStringLiteral("127.0.0.1"), device.serverPort());
    QVERIFY(source.isConnecting());
    connecting.clear();
    source.close();
    QVERIFY(!source.isConnecting());
    QVERIFY(!source.isOpen());
    QVERIFY(connecting.size() >= 1);  // 取消也要通知界面，按钮才会从「取消」变回「连接」
}

void TestNetwork::tcpServerTalksToClients()
{
    TcpServerSource source;
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QSignalSpy notice(&source, &DataSource::notice);
    QVERIFY(source.open(0));  // 0：让系统随便挑一个空端口
    QVERIFY(source.isOpen());
    QCOMPARE(source.write("nobody"), qint64(-1));  // 还没有设备连上来

    // 两个"设备"连上来
    const quint16 port = quint16(source.description().section(':', 1).section(' ', 0, 0).toInt());
    QVERIFY(port != 0);
    QTcpSocket a, b;
    a.connectToHost(QHostAddress::LocalHost, port);
    b.connectToHost(QHostAddress::LocalHost, port);
    QVERIFY(a.waitForConnected(3000));
    QVERIFY(b.waitForConnected(3000));
    QTRY_COMPARE(source.clientCount(), 2);

    a.write("from a");
    QVERIFY(received.wait(3000));
    QCOMPARE(received.last().first().toByteArray(), QByteArray("from a"));

    source.write("all");  // 发给所有连着的
    QTRY_COMPARE(a.bytesAvailable(), qint64(3));
    QTRY_COMPARE(b.bytesAvailable(), qint64(3));

    b.disconnectFromHost();
    QTRY_COMPARE(source.clientCount(), 1);
    source.close();
    QVERIFY(!source.isOpen());
}

void TestNetwork::udpRepliesToLastSender()
{
    UdpSource source;
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QVERIFY(source.open(0, QString(), 0));  // 不填对方：回给最后发来的
    QVERIFY(source.isOpen());
    const quint16 port = quint16(source.description().section(':', 1).toInt());
    QVERIFY(port != 0);

    QUdpSocket device;
    QVERIFY(device.bind(QHostAddress::LocalHost, 0));
    device.writeDatagram("adc=12\n", QHostAddress::LocalHost, port);
    QVERIFY(received.wait(3000));
    QCOMPARE(received.first().first().toByteArray(), QByteArray("adc=12\n"));

    source.write("ok");
    QTRY_VERIFY(device.hasPendingDatagrams());
    QCOMPARE(device.receiveDatagram().data(), QByteArray("ok"));

    QVERIFY(!source.open(0, QStringLiteral("not-an-ip"), 1));  // 对方地址写错
}

// 检查更新：比版本号、两种格式
void TestNetwork::updateVersionsAndFormats()
{
    QVERIFY(UpdateChecker::compareVersions("v0.10.0", "0.9.3") > 0);  // 按数字比，不是按字符串
    QCOMPARE(UpdateChecker::compareVersions("v0.2", "0.2.0"), 0);      // 缺的段算 0
    QVERIFY(UpdateChecker::compareVersions("v0.2.0", "v0.2.1") < 0);

    // 官网地址：界面左上角的 VELIX 点开用，必须是有效的 https 地址
    QVERIFY(UpdateChecker::website().isValid());
    QCOMPARE(UpdateChecker::website().scheme(), QStringLiteral("https"));

    ReleaseInfo release;
    // JSON 先放进变量：写在 QVERIFY 括号里的话，moc 看不懂 R"(...)" 这种字符串
    const QByteArray latestJson = R"({"version": "v0.3.0", "date": "2026-11-02T08:00:00+00:00", "notes": "## 新功能"})";
    const QByteArray gitHubJson = R"({"tag_name": "v0.3.1", "body": "修复", "html_url": "https://x/r"})";
    QVERIFY(UpdateChecker::parseLatestJson(latestJson, &release));
    QCOMPARE(release.version, QString("v0.3.0"));
    QCOMPARE(release.date, QString("2026-11-02"));
    QCOMPARE(release.notes, QString("## 新功能"));
    QVERIFY(UpdateChecker::parseGitHubJson(gitHubJson, &release));
    QCOMPARE(release.version, QString("v0.3.1"));
    QCOMPARE(release.page, QUrl("https://x/r"));
    QVERIFY(!UpdateChecker::parseLatestJson("<html>出错页面</html>", &release));
}

// 第一个地方连不上，换第二个(GitHub 格式)查到新版本；再查一次，当前已经是最新
void TestNetwork::updateCheckFallsBack()
{
    // 假的更新服务器：不管问什么都回 GitHub 格式的 v0.3.0
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&server] {
        QTcpSocket *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [socket] {
            const QByteArray body = R"({"tag_name": "v0.3.0", "body": "更新说明"})";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                          + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
    });
    // 第一个地址：本机一个没人监听的端口(马上被拒绝)
    QTcpServer closed;
    QVERIFY(closed.listen(QHostAddress::LocalHost));
    const quint16 deadPort = closed.serverPort();
    closed.close();

    UpdateChecker checker;
    checker.setSources({QUrl(QStringLiteral("http://127.0.0.1:%1/latest.json").arg(deadPort)),
                        QUrl(QStringLiteral("http://127.0.0.1:%1/release").arg(server.serverPort()))});
    QSignalSpy found(&checker, &UpdateChecker::newVersion);
    QSignalSpy latest(&checker, &UpdateChecker::upToDate);
    QSignalSpy failed(&checker, &UpdateChecker::failed);
    checker.check("0.2.0");
    QTRY_COMPARE_WITH_TIMEOUT(found.size(), 1, 15000);  // Windows 上连接被拒绝要 2 秒多才报错
    QCOMPARE(found.at(0).at(0).value<ReleaseInfo>().version, QString("v0.3.0"));

    checker.check("0.3.0");
    QTRY_COMPARE_WITH_TIMEOUT(latest.size(), 1, 15000);
    QCOMPARE(failed.size(), 0);
}

QTEST_GUILESS_MAIN(TestNetwork)
#include "tst_network.moc"

void TestNetwork::updatePackagesAndDownload()
{
    PackageNetwork network;
    const auto digest = QCryptographicHash::hash(network.bytes, QCryptographicHash::Sha256).toHex();
    const QJsonObject json{{"version", "v0.9.0"}, {"path", "v0.9.0/"},
        {"files", QJsonArray{QJsonObject{{"name", "Velix-0.9.0-macOS.dmg"},
            {"size", network.bytes.size()}, {"sha256", QString::fromLatin1(digest)}}}}};
    ReleaseInfo release;
    QVERIFY(UpdateChecker::parseLatestJson(QJsonDocument(json).toJson(), &release));
    auto asset = UpdateChecker::packageFor(release, "macos");
    QVERIFY(!asset.url.isEmpty());
    QVERIFY(UpdateChecker::packageFor(release, "windows").url.isEmpty());
    QVERIFY(UpdateChecker::packageFor(release, "linux").url.isEmpty());
    AppUpdater updater(nullptr, &network);
    QSignalSpy ready(&updater, &AppUpdater::ready);
    QSignalSpy failed(&updater, &AppUpdater::failed);
    updater.download(asset);
    QTRY_COMPARE(ready.count(), 1);
    QCOMPARE(failed.count(), 0);
    network.bytes = "damaged"; // 同样大小，哈希不同
    updater.download(asset);
    QTRY_COMPARE(failed.count(), 1);
    QCOMPARE(ready.count(), 1);
    network.bytes = "too large a package";
    updater.download(asset);
    QTRY_COMPARE(failed.count(), 2);
    network.bytes = "short";
    updater.download(asset);
    QTRY_COMPARE(failed.count(), 3);
    updater.download(asset);
    updater.cancel();
    QTest::qWait(30);
    QCOMPARE(failed.count(), 3);
    QCOMPARE(ready.count(), 1);
    asset.url = QUrl("http://example.com/unsafe.dmg");
    updater.download(asset);
    QCOMPARE(failed.count(), 4);
    release.assets[0].sha256.clear();
    QVERIFY(UpdateChecker::packageFor(release, "macos").url.isEmpty());
    const QJsonObject github{{"tag_name", "v0.9.0"}, {"assets", QJsonArray{QJsonObject{
        {"name", "Velix-0.9.0-Windows.zip"}, {"browser_download_url", "https://example.com/package.zip"},
        {"size", 7}, {"digest", "sha256:" + QString::fromLatin1(digest)}}}}};
    QVERIFY(UpdateChecker::parseGitHubJson(QJsonDocument(github).toJson(), &release));
    QVERIFY(!UpdateChecker::packageFor(release, "windows").url.isEmpty());
}
