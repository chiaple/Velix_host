#include "ai/mcpbridge.h"
#include "comm/remoteaccess.h"

#include <QCoreApplication>
#include <QTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#if QT_CONFIG(networkinterface)
#include <QNetworkInterface>
#endif
#include <QPointer>
#include <QSettings>
#include <QTcpServer>
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
#include "comm/relaychannel.h"
#include <QWebSocketServer>
#include <QWebSocket>
#include <memory>
#endif
#include <QTcpSocket>
#include <QUrlQuery>
#include <QtEndian>
#include <cstring>
#include <QUuid>

#include <cmath>
#include <QRegularExpression>
#include <algorithm>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "data/channelstore.h"
#include "data/filestore.h"
#include "data/commandstore.h"
#include "data/timewindow.h"

namespace Ai {

namespace {

constexpr qsizetype kMaxHeaderBytes = 32 * 1024;
constexpr qsizetype kMaxBodyBytes = 4 * 1024 * 1024;
constexpr char kDefaultProtocolVersion[] = "2025-03-26";

bool hasToolNamed(const QString &name)
{
    for (const ToolSpec &spec : defaultTools()) {
        if (spec.name == name)
            return true;
    }
    return false;
}

QByteArray wasmShellHtml(const QString &wasmDir)
{
    QByteArray versionTag = QByteArrayLiteral("1");
    if (!wasmDir.isEmpty()) {
        const QFileInfo wasmInfo(QDir(wasmDir).filePath(QStringLiteral("Velix.wasm")));
        const QFileInfo jsInfo(QDir(wasmDir).filePath(QStringLiteral("Velix.js")));
        versionTag = QByteArray::number(wasmInfo.size()) + "-"
                     + QByteArray::number(wasmInfo.lastModified().toMSecsSinceEpoch()) + "-"
                     + QByteArray::number(jsInfo.lastModified().toMSecsSinceEpoch());
    }
    QFile shell(":/remote/index.html");
    if (!shell.open(QIODevice::ReadOnly)) return {};
    QByteArray html = shell.readAll();
    html.replace("__VELIX_WASM_VER__", versionTag);
    return html;
}

QString findSystemCjkFont()
{
    const QString envFont = qEnvironmentVariable("VELIX_WASM_FONT").trimmed();
    if (!envFont.isEmpty() && QFileInfo::exists(envFont))
        return envFont;
    const QStringList candidates = {
#ifdef Q_OS_MACOS
        QStringLiteral("/System/Library/Fonts/Hiragino Sans GB.ttc"),
        QStringLiteral("/System/Library/Fonts/Supplemental/Arial Unicode.ttf"),
        QStringLiteral("/System/Library/Fonts/STHeiti Medium.ttc"),
#elif defined(Q_OS_WIN)
        QStringLiteral("C:/Windows/Fonts/msyh.ttc"),
        QStringLiteral("C:/Windows/Fonts/msyh.ttf"),
        QStringLiteral("C:/Windows/Fonts/simhei.ttf"),
#else
        QStringLiteral("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"),
        QStringLiteral("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"),
        QStringLiteral("/usr/share/fonts/truetype/wqy/wqy-microhei.ttc"),
        QStringLiteral("/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc"),
#endif
    };
    for (const QString &path : candidates) {
        if (QFileInfo::exists(path))
            return path;
    }
    return {};
}

QByteArray mimeTypeForWasmFile(const QString &fileName)
{
    const QString lower = fileName.toLower();
    if (lower.endsWith(QLatin1String(".wasm"))) return "application/wasm";
    if (lower.endsWith(QLatin1String(".js"))) return "application/javascript; charset=utf-8";
    if (lower.endsWith(QLatin1String(".html")) || lower.endsWith(QLatin1String(".htm"))) return "text/html; charset=utf-8";
    if (lower.endsWith(QLatin1String(".css"))) return "text/css; charset=utf-8";
    if (lower.endsWith(QLatin1String(".svg"))) return "image/svg+xml";
    if (lower.endsWith(QLatin1String(".png"))) return "image/png";
    if (lower.endsWith(QLatin1String(".json"))) return "application/json; charset=utf-8";
    return "application/octet-stream";
}

bool isValidWasmDir(const QString &dirPath)
{
    if (dirPath.isEmpty())
        return false;
    const QDir dir(dirPath);
    for (const auto &name : {"Velix.wasm", "Velix.js", "qtloader.js"}) {
        const QFileInfo file(dir.filePath(QString::fromLatin1(name)));
        if (!file.isFile() || !file.isReadable() || file.size() == 0)
            return false;
    }
    return true;
}

} // namespace

McpBridgeServer::Config McpBridgeServer::Config::load()
{
    QSettings s;
    Config c;
    c.enabled = s.value(QStringLiteral("mcp/enabled"), false).toBool();
    const int port = s.value(QStringLiteral("mcp/port"), int(kDefaultPort)).toInt();
    c.port = (port >= 1 && port <= 65535) ? quint16(port) : kDefaultPort;
    c.lanIp = s.value(QStringLiteral("mcp/lanIp")).toString();
    c.allowLan = s.value(QStringLiteral("mcp/allowLan"), false).toBool();
    c.allowWrite = s.value(QStringLiteral("mcp/allowWrite"), false).toBool();
    c.accessKey = s.value("mcp/accessKey").toString();
    c.requireLocalKey = s.value("mcp/requireLocalKey", !s.value("mcp/authToken").toString().isEmpty()).toBool();
    if (!RemoteAccess::valid(c.accessKey)) {
        // 不把已分发的局域网令牌提升为公网凭据。只有旧公网密钥单独存在时才复用。
        const auto previous = s.value("mcp/relaySecret").toString();
        c.accessKey = !c.requireLocalKey && !c.allowLan && RemoteAccess::valid(previous)
                      ? previous : RemoteAccess::generate();
        s.setValue("mcp/accessKey", c.accessKey);
        s.setValue("mcp/requireLocalKey", c.requireLocalKey);
        s.remove("mcp/authToken");
        s.remove("mcp/relaySecret");
    }
    c.relayWrite = s.value("mcp/relayWrite").toBool();
    c.publicEnabled = s.value("mcp/publicEnabled").toBool();
    c.selfHosted = s.value("mcp/selfHosted").toBool();
    c.relayUrl = s.value("mcp/relayUrl").toString();
    c.relayHostKey = s.value("mcp/relayHostKey").toString();
    return c;
}

void McpBridgeServer::Config::save() const
{
    QSettings s;
    s.setValue(QStringLiteral("mcp/enabled"), enabled);
    s.setValue(QStringLiteral("mcp/port"), int(port));
    s.setValue(QStringLiteral("mcp/lanIp"), lanIp);
    s.setValue(QStringLiteral("mcp/allowLan"), allowLan);
    s.setValue(QStringLiteral("mcp/allowWrite"), allowWrite);
    s.setValue("mcp/accessKey", accessKey);
    s.setValue("mcp/requireLocalKey", requireLocalKey);
    s.remove("mcp/authToken");
    s.remove("mcp/relaySecret");
    s.setValue("mcp/relayWrite", relayWrite);
    s.setValue("mcp/publicEnabled", publicEnabled);
    s.setValue("mcp/selfHosted", selfHosted);
    s.setValue("mcp/relayUrl", relayUrl);
    s.setValue("mcp/relayHostKey", relayHostKey);
}

QString McpBridgeServer::Config::directToken() const
{
    return (allowLan || requireLocalKey) ? RemoteAccess::directToken(accessKey) : QString();
}

QString McpBridgeServer::Config::relayBase() const
{
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    QString raw = (selfHosted ? relayUrl : qEnvironmentVariable("VELIX_OFFICIAL_RELAY_URL",
                       QStringLiteral(VELIX_OFFICIAL_RELAY_URL))).trimmed();
    if (!raw.isEmpty() && !raw.contains(QStringLiteral("://")))
        raw.prepend(QStringLiteral("https://"));
    const QUrl url(raw, QUrl::StrictMode);
    if (RelayChannel::validEndpoint(url) && (url.path().isEmpty() || url.path() == "/"))
        return url.toString(QUrl::RemovePath);
#endif
    return {};
}

QString McpBridgeServer::Config::shareUrl() const
{
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    const QString base = relayBase();
    if (!base.isEmpty() && RelayChannel::validSecret(accessKey))
        return base + "/d/" + RelayChannel::deviceId(accessKey);
#endif
    return {};
}

QString McpBridgeServer::Config::endpointUrl(quint16 actualPort, const QString &host) const
{
    const quint16 p = actualPort > 0 ? actualPort : (port > 0 ? port : kDefaultPort);
    return QStringLiteral("http://%1:%2/mcp").arg(host, QString::number(p));
}

QString McpBridgeServer::Config::webUrl(quint16 actualPort, const QString &host) const
{
    const quint16 p = actualPort > 0 ? actualPort : (port > 0 ? port : kDefaultPort);
    return QStringLiteral("http://%1:%2/").arg(host, QString::number(p));
}

QString McpBridgeServer::Config::preferredHost(const QStringList &ips) const
{
    if (!allowLan || ips.isEmpty())
        return QStringLiteral("127.0.0.1");
    return ips.contains(lanIp) ? lanIp : ips.first();
}

QStringList McpBridgeServer::localLanAddresses(QStringList *labels)
{
    struct Entry { int rank; QString ip; QString label; };
    QList<Entry> entries;
#if QT_CONFIG(networkinterface)
    static const QRegularExpression virtualName(
        QStringLiteral("virtual|vmware|vbox|vethernet|hyper-v|sing[-_ ]?box|wintun|wireguard|tailscale|zerotier|vpn|docker|隧道|虚拟|(?:^|[^a-z])(?:tun|tap|wg|utun|veth|vmnet)(?:[^a-z]|$)"),
        QRegularExpression::CaseInsensitiveOption);
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)
            || (flags & QNetworkInterface::IsLoopBack))
            continue;
        const auto type = iface.type();
        const auto name = iface.humanReadableName();
        const bool tunnel = type == QNetworkInterface::Virtual || (flags & QNetworkInterface::IsPointToPoint)
            || virtualName.match(name + QLatin1Char(' ') + iface.name()).hasMatch();
        const bool physical = type == QNetworkInterface::Wifi || type == QNetworkInterface::Ethernet;
        for (const auto &entry : iface.addressEntries()) {
            const auto addr = entry.ip();
            if (addr.protocol() != QAbstractSocket::IPv4Protocol || addr.isLoopback()
                || addr.isLinkLocal() || addr == QHostAddress::AnyIPv4)
                continue;
            const int rank = (tunnel ? 4 : physical ? 0 : 2) + (addr.isPrivateUse() ? 0 : 1);
            entries.append(Entry{rank, addr.toString(), name});
        }
    }
#endif
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.rank < b.rank;
    });
    QStringList ips;
    if (labels)
        labels->clear();
    for (const auto &entry : entries) {
        if (ips.contains(entry.ip))
            continue;
        ips.append(entry.ip);
        if (labels)
            labels->append(entry.label);
    }
    return ips;
}

QString McpBridgeServer::findWasmDir()
{
    const QString envDir = qEnvironmentVariable("VELIX_WASM_DIR").trimmed();
    if (isValidWasmDir(envDir))
        return QDir(envDir).canonicalPath();

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList directCandidates = {
        appDir + QStringLiteral("/wasm"),
        appDir + QStringLiteral("/../Resources/wasm"),
        QDir::currentPath() + QStringLiteral("/build-wasm"),
    };
    for (const QString &cand : directCandidates) {
        if (isValidWasmDir(cand))
            return QDir(cand).canonicalPath();
    }

    QDir probe(appDir);
    for (int depth = 0; depth < 5; ++depth) {
        const QString cand = probe.filePath(QStringLiteral("build-wasm"));
        if (isValidWasmDir(cand))
            return QDir(cand).canonicalPath();
        if (!probe.cdUp())
            break;
    }
    return {};
}

QString McpBridgeServer::effectiveWasmDir() const
{
    if (!m_wasmDirOverride.isEmpty())
        return isValidWasmDir(m_wasmDirOverride) ? QDir(m_wasmDirOverride).canonicalPath() : QString();
    return findWasmDir();
}

McpBridgeServer::McpBridgeServer(QObject *parent)
    : QObject(parent)
    , m_sessionId(QUuid::createUuid().toByteArray(QUuid::WithoutBraces))
{
    auto *expiry = new QTimer(this);
    connect(expiry, &QTimer::timeout, this, [this] {
        m_clients.removeIf([](auto it) { return it.value().lastSeen.elapsed() >= kActiveSeconds * 1000; });
    });
    expiry->start(5000);
}

McpBridgeServer::~McpBridgeServer()
{
    stopListening();
}

void McpBridgeServer::setHostProvider(std::function<ToolHost()> provider)
{
    m_hostProvider = std::move(provider);
}

bool McpBridgeServer::setConfig(const Config &config)
{
    if (isListening() && config.enabled && config.port == m_config.port
        && config.allowLan == m_config.allowLan && config.allowWrite == m_config.allowWrite
        && config.relayWrite == m_config.relayWrite
        && config.publicEnabled == m_config.publicEnabled
        && config.selfHosted == m_config.selfHosted
        && config.relayUrl == m_config.relayUrl
        && config.accessKey == m_config.accessKey
        && config.relayHostKey == m_config.relayHostKey
        && config.requireLocalKey == m_config.requireLocalKey) {
        m_config.lanIp = config.lanIp;
        emit stateChanged();
        return true;
    }
    m_config = config;
    m_lastError.clear();
    stopListening();
    m_relayStatus.clear();

    if (!m_config.enabled) {
        emit stateChanged();
        return true;
    }

    if ((m_config.allowLan || m_config.publicEnabled || m_config.requireLocalKey) && !RemoteAccess::valid(m_config.accessKey)) {
        m_lastError = tr("访问密钥无效，请在远程控制设置中重置密钥");
        qWarning().noquote() << tr("远程控制与 MCP 服务未启动：%1").arg(m_lastError);
        emit stateChanged();
        return false;
    }

    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &McpBridgeServer::onNewConnection);
    const QHostAddress bindAddr = m_config.allowLan ? QHostAddress::AnyIPv4 : QHostAddress::LocalHost;
    if (!m_server->listen(bindAddr, m_config.port)) {
        m_lastError = m_server->errorString();
        m_server->deleteLater();
        m_server = nullptr;
        qWarning().noquote() << tr("远程控制与 MCP 服务启动失败（端口 %1）：%2").arg(m_config.port).arg(m_lastError);
        emit stateChanged();
        return false;
    }

#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    m_live = new QWebSocketServer("Velix", QWebSocketServer::NonSecureMode, this);
    connect(m_live, &QWebSocketServer::newConnection, this, &McpBridgeServer::acceptStream);
    if (m_config.publicEnabled) startRelay();
#endif
    const QString bindLabel = m_config.allowLan ? tr("局域网 0.0.0.0") : tr("仅本机 127.0.0.1");
    qInfo().noquote() << tr("远程控制与 MCP 服务已启动：%1（%2 · %3）")
                             .arg(m_config.webUrl(m_server->serverPort()),
                                  bindLabel,
                                  m_config.allowWrite ? tr("可写入与控制设备") : tr("仅只读"));
    emit stateChanged();
    return true;
}

bool McpBridgeServer::isListening() const
{
    return m_server && m_server->isListening();
}

quint16 McpBridgeServer::listeningPort() const
{
    return isListening() ? m_server->serverPort() : 0;
}

QString McpBridgeServer::stateText() const
{
    if (!m_config.enabled)
        return tr("未启用");
    if (isListening()) {
        const quint16 p = m_server->serverPort();
        const QString perm = m_config.allowWrite ? tr("允许写入与控制设备") : tr("仅只读");
        if (m_config.allowLan) {
            const QStringList ips = localLanAddresses();
            const QString host = m_config.preferredHost(ips);
            return tr("运行中（局域网）：%1（%2）").arg(m_config.webUrl(p, host), perm) + m_relayStatus;
        }
        return tr("运行中（仅本机）：%1（%2）").arg(m_config.webUrl(p), perm) + m_relayStatus;
    }
    return m_lastError.isEmpty() ? tr("未启动") : tr("启动失败：%1").arg(m_lastError);
}

void McpBridgeServer::stopListening()
{
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    if (m_live) {
        auto *old = m_live;
        m_live = nullptr;
        old->close();
        for (auto *peer : old->findChildren<RelayChannel *>()) peer->abort();
        for (auto *peer : old->findChildren<QWebSocket *>()) peer->abort();
        old->deleteLater();
    }
#endif
    m_clients.clear();
    const auto sockets = m_pending.keys();
    m_pending.clear();
    for (QTcpSocket *socket : sockets) {
        if (socket) {
            socket->disconnect(this);
            socket->close();
            socket->deleteLater();
        }
    }
    if (m_server) {
        m_server->close();
        m_server->deleteLater();
        m_server = nullptr;
    }
}

void McpBridgeServer::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *socket = m_server->nextPendingConnection();
        if (!socket)
            continue;
        m_pending.insert(socket, PendingRequest{});
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            m_pending.remove(socket);
            socket->deleteLater();
        });
    }
}

void McpBridgeServer::onReadyRead(QTcpSocket *socket)
{
    auto it = m_pending.find(socket);
    if (it == m_pending.end())
        return;

    PendingRequest &req = it.value();
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    // 在 HTTP 解析器消费字节前，将完整的升级握手交给 Qt。
    if (m_live && req.buffer.isEmpty()) {
        const auto head = socket->peek(kMaxHeaderBytes);
        if (!head.contains("\r\n\r\n") && head.size() < kMaxHeaderBytes) return;
        if (head.startsWith("GET /api/live HTTP/") && head.contains("\r\n\r\n")) {
            m_pending.remove(socket);
            socket->disconnect(this);
            socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            m_live->handleConnection(socket);
            QMetaObject::invokeMethod(socket, "readyRead", Qt::QueuedConnection);
            return;
        }
    }
#endif
    req.buffer.append(socket->readAll());

    if (!req.headersDone) {
        const qsizetype sep = req.buffer.indexOf("\r\n\r\n");
        if (sep < 0) {
            if (req.buffer.size() > kMaxHeaderBytes) {
                sendHttpResponse(socket, 431, "Request Header Fields Too Large",
                                 R"({"error":"headers too large"})");
                m_pending.remove(socket);
            }
            return;
        }
        req.headersDone = true;
        req.headerEnd = sep + 4;
        const QList<QByteArray> lines = req.buffer.left(sep).split('\n');
        if (lines.isEmpty()) {
            sendHttpResponse(socket, 400, "Bad Request", R"({"error":"empty request"})");
            m_pending.remove(socket);
            return;
        }
        const QList<QByteArray> parts = lines.first().trimmed().split(' ');
        if (parts.size() < 2) {
            sendHttpResponse(socket, 400, "Bad Request", R"({"error":"malformed request line"})");
            m_pending.remove(socket);
            return;
        }
        req.method = parts.at(0).toUpper();
        const QByteArray rawTarget = parts.at(1);
        const qsizetype qPos = rawTarget.indexOf('?');
        req.path = qPos >= 0 ? rawTarget.left(qPos) : rawTarget;
        req.query = qPos >= 0 ? rawTarget.mid(qPos + 1) : QByteArray();
        for (qsizetype i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            const QByteArray key = line.left(colon).trimmed().toLower();
            const QByteArray val = line.mid(colon + 1).trimmed();
            req.headers.insert(key, val);
        }
        if (req.headers.contains("content-length")) {
            bool ok = false;
            const qlonglong len = req.headers.value("content-length").toLongLong(&ok);
            if (!ok || len < 0 || len > kMaxBodyBytes) {
                sendHttpResponse(socket, 413, "Payload Too Large", R"({"error":"invalid or oversized body"})");
                m_pending.remove(socket);
                return;
            }
            req.contentLength = qsizetype(len);
        }
    }

    if (req.buffer.size() < req.headerEnd + req.contentLength)
        return;

    const PendingRequest completed = req;
    m_pending.remove(socket);
    handleHttpRequest(socket, completed);
}

bool McpBridgeServer::checkAuth(QTcpSocket *socket, const PendingRequest &req)
{
    if (m_config.directToken().isEmpty())
        return true;
    const QByteArray expected = "Bearer " + m_config.directToken().toUtf8();
    if (req.headers.value("authorization") == expected)
        return true;
    sendHttpResponse(socket, 401, "Unauthorized", R"({"error":"unauthorized"})",
                     "application/json; charset=utf-8",
                     {{"WWW-Authenticate", "Bearer"}});
    return false;
}

QList<McpBridgeServer::ClientInfo> McpBridgeServer::activeClients() const
{
    QList<ClientInfo> result;
    for (const auto &c : m_clients)
        if (c.lastSeen.elapsed() < kActiveSeconds * 1000) result.append(c);
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) {
        return a.lastSeen > b.lastSeen;
    });
    return result;
}

void McpBridgeServer::noteClient(const QString &address, const PendingRequest &req)
{
    // HTTP requests are short-lived. Count authenticated activity, never static assets.
    const auto agent = req.headers.value("user-agent").left(256);
    const auto id = req.headers.value("x-velix-client").left(48);
    const auto clientKind = req.headers.value("x-velix-kind");
    const bool mcp = req.path == "/mcp";
    const bool relayWeb = clientKind == "web" || (clientKind.isEmpty() && id.isEmpty());
    const auto kind = req.path == "/relay" ? (relayWeb ? tr("公网浏览器") : tr("公网 Velix 桌面端"))
                      : mcp ? tr("MCP") : agent.contains("Mozilla/") ? tr("浏览器")
                      : !id.isEmpty() || agent.contains("Qt") ? tr("Velix 桌面端") : tr("远程 API");
    const auto key = address.toUtf8() + '\0' + kind.toUtf8() + '\0' + (id.isEmpty() ? agent : id);
    if (req.method == "DELETE") {
        m_clients.remove(key);
        return;
    }
    if (m_clients.size() >= 128 && !m_clients.contains(key)) {
        auto oldest = m_clients.begin();
        for (auto it = oldest; it != m_clients.end(); ++it)
            if (it->lastSeen < oldest->lastSeen) oldest = it;
        m_clients.erase(oldest);
    }
    auto &client = m_clients[key];
    client.address = address;
    client.kind = kind;
    client.lastSeen.start();
}

void McpBridgeServer::handleHttpRequest(QTcpSocket *socket, const PendingRequest &req)
{
    if (req.method == "OPTIONS") {
        sendHttpResponse(socket, 204, "No Content", {}, "text/plain");
        return;
    }

    if (req.method == "GET" && (req.path == "/" || req.path == "/index.html")) {
        const QString wasmDir = effectiveWasmDir();
        if (!wasmDir.isEmpty()) {
            sendHttpResponse(socket, 200, "OK", wasmShellHtml(wasmDir), "text/html; charset=utf-8",
                             {{"Cache-Control", "no-store"}});
            return;
        }
        sendHttpResponse(socket, 503, "Service Unavailable",
                         QByteArrayLiteral("<!doctype html><html lang=zh-CN><meta charset=utf-8>"
                                           "<meta name=viewport content='width=device-width,initial-scale=1'>"
                                           "<title>Velix 网页工作台未部署</title><h1>Velix 网页工作台未部署</h1>"
                                           "<p>请在运行 Velix 的电脑上将同一次构建生成的 Velix.wasm、Velix.js 和 qtloader.js "
                                           "放入程序旁的 wasm 目录，或用 VELIX_WASM_DIR 指定资源目录。</p>"
                                           "<p>使用安装包时，请重新完整解压或安装。补齐文件后刷新本页。</p></html>"), "text/html; charset=utf-8",
                         {{"Cache-Control", "no-store"}});
        return;
    }

    if (req.method == "GET" && req.path == "/health") {
        const QJsonObject health{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("app"), QStringLiteral("Velix")},
            {QStringLiteral("version"), QCoreApplication::applicationVersion()},
            {QStringLiteral("allowWrite"), m_config.allowWrite},
            {QStringLiteral("authRequired"), !m_config.directToken().isEmpty()},
            {QStringLiteral("wasmAvailable"), !effectiveWasmDir().isEmpty()},
        };
        sendHttpResponse(socket, 200, "OK", QJsonDocument(health).toJson(QJsonDocument::Compact));
        return;
    }

    if (req.path == "/api/font") {
        if (req.method != "GET") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use GET"})");
            return;
        }
        handleApiFont(socket, req);
        return;
    }

    if (req.path == "/api/config-bundle") {
        if (req.method != "GET") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use GET"})");
            return;
        }
        if (!checkAuth(socket, req))
            return;
        noteClient(socket->peerAddress().toString(), req);
        handleApiConfigBundle(socket);
        return;
    }

    if (req.path == "/api/snapshot") {
        if (req.method != "GET") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use GET"})");
            return;
        }
        if (!checkAuth(socket, req))
            return;
        noteClient(socket->peerAddress().toString(), req);
        handleApiSnapshot(socket, req);
        return;
    }

    if (req.path == "/api/tool") {
        if (req.method != "POST") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use POST"})");
            return;
        }
        if (!checkAuth(socket, req))
            return;
        noteClient(socket->peerAddress().toString(), req);
        handleApiTool(socket, req);
        return;
    }

    if (req.method == "GET" && tryServeWasmFile(socket, req))
        return;

    if (req.path != "/mcp") {
        sendHttpResponse(socket, 404, "Not Found", R"({"error":"not found"})");
        return;
    }

    if (!checkAuth(socket, req))
        return;

    if (req.method == "POST" || req.method == "DELETE") noteClient(socket->peerAddress().toString(), req);
    if (req.method == "DELETE") {
        sendHttpResponse(socket, 204, "No Content", {}, "text/plain");
        return;
    }
    if (req.method == "GET") {
        sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use POST for MCP requests"})",
                         "application/json; charset=utf-8", {{"Allow", "POST, DELETE, OPTIONS"}});
        return;
    }
    if (req.method != "POST") {
        sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"method not allowed"})",
                         "application/json; charset=utf-8", {{"Allow", "POST, DELETE, OPTIONS"}});
        return;
    }

    handleMcpPost(socket, req);
}

void McpBridgeServer::handleApiSnapshot(QTcpSocket *socket, const PendingRequest &req)
{
    const auto payload = makeSnapshot(QUrlQuery(QString::fromUtf8(req.query)), nullptr);
    sendHttpResponse(socket, 200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
}

QJsonObject McpBridgeServer::makeSnapshot(const QUrlQuery &query, QByteArray *binary)
{
    const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};

    QJsonObject state = host.readAppState ? host.readAppState() : QJsonObject{};
    if (host.files && query.queryItemValue("files") == "1") {
        QJsonArray files;
        for (int i = 0; i < host.files->count(); ++i) {
            const auto &file = host.files->at(i);
            files.append(QJsonObject{{"id", file.id}, {"name", file.name}, {"folder", file.folder},
                                     {"tags", QJsonArray::fromStringList(file.tags)}});
        }
        state.insert("files", files);
    }
    if (host.isFlowRunning)
        state.insert(QStringLiteral("flowRunning"), host.isFlowRunning());

    QJsonArray channels;
    if (host.channels) {
        for (int i = 0; i < host.channels->count(); ++i) {
            const auto &meta = host.channels->channel(i);
            const double val = host.channels->latestValue(i);
            channels.append(QJsonObject{
                {QStringLiteral("index"), i},
                {QStringLiteral("name"), meta.name},
                {QStringLiteral("unit"), meta.unit},
                {QStringLiteral("color"), meta.color.isValid() ? meta.color.name() : QString()},
                {QStringLiteral("address"), meta.displayAddress()},
                {QStringLiteral("static"), meta.staticChannel},
                {"virtual", meta.virtualChannel},
                {QStringLiteral("stale"), meta.stale},
                {QStringLiteral("value"), std::isfinite(val) ? QJsonValue(val) : QJsonValue()},
            });
        }
    } else if (host.readChannels) {
        const auto list = host.readChannels();
        for (int i = 0; i < list.size(); ++i) {
            const auto &[name, val] = list.at(i);
            channels.append(QJsonObject{
                {QStringLiteral("index"), i},
                {QStringLiteral("name"), name},
                {QStringLiteral("value"), std::isfinite(val) ? QJsonValue(val) : QJsonValue()},
            });
        }
    }

    // 近期波形采样窗口：默认跟随桌面 TimeWindow 宽度（上限 260 采样点/路，防止 JSON 过大）
    QJsonObject waveform;
    if (host.channels) {
        const qint64 totalFrames = host.channels->totalFrames();
        const qint64 bufferedFrames = qint64(host.channels->bufferedFrames());
        const qint64 defaultSpan = host.timeWindow ? qBound(qint64(60), qint64(host.timeWindow->size()), qint64(2000)) : qint64(240);
        const bool hasSpanArg = query.hasQueryItem(QStringLiteral("span"));
        const qint64 reqSpan = hasSpanArg
                                   ? qBound(qint64(20), qint64(query.queryItemValue(QStringLiteral("span")).toLongLong()), qint64(20000))
                                   : defaultSpan;
        const int maxPoints = query.hasQueryItem(QStringLiteral("points"))
                                  ? qBound(30, query.queryItemValue(QStringLiteral("points")).toInt(), 600)
                                  : 260;

        waveform.insert(QStringLiteral("totalFrames"), totalFrames);
        waveform.insert(QStringLiteral("bufferedFrames"), bufferedFrames);
        waveform.insert(QStringLiteral("windowSize"), defaultSpan);
        waveform.insert(QStringLiteral("paused"), host.timeWindow ? host.timeWindow->isPaused() : false);
        waveform.insert(QStringLiteral("frameIntervalUs"), host.timeWindow ? host.timeWindow->frameIntervalUs() : 0.0);

        // 完整工作台使用绝对帧号续传。预览曲线已降采样，不能当作原始采样。
        if (query.queryItemValue("samples") == "1" && host.channels->count() > 0) {
            const int width = host.channels->count();
            const qint64 limit = qBound(1, 262144 / width, 16384); // 每批最多 1 MiB float32
            const qint64 oldest = totalFrames - bufferedFrames;
            const auto conn = state.value("connection").toObject();
            bool valid = false;
            const qint64 next = query.queryItemValue("next").toLongLong(&valid);
            const bool resume = valid && next >= 0 && next <= totalFrames
                                && query.queryItemValue("session") == conn.value("session").toString();
            const qint64 initial = host.timeWindow ? host.timeWindow->size() : 5000;
            const qint64 first = qMax(oldest, resume ? next : totalFrames - qMin(initial, limit));
            const int count = int(qMin(totalFrames - first, limit));
            QByteArray bytes(qsizetype(count) * width * sizeof(float), Qt::Uninitialized);
            char *out = bytes.data();
            for (qint64 f = first; f < first + count; ++f) {
                for (int c = 0; c < width; ++c) {
                    const float sample = host.channels->valueAt(c, f);
                    quint32 bits;
                    std::memcpy(&bits, &sample, sizeof(bits));
                    qToLittleEndian(bits, out);
                    out += sizeof(bits);
                }
            }
            waveform.insert("firstFrame", first);
            waveform.insert("count", count);
            if (binary) *binary = std::move(bytes);
            else waveform.insert("samplesF32LE", QString::fromLatin1(bytes.toBase64()));
        } else if (bufferedFrames > 0 && totalFrames > 0) {
            const qint64 span = qMin(bufferedFrames, reqSpan);
            const qint64 firstFrame = totalFrames - span;
            const qint64 lastFrame = totalFrames - 1;
            const int pointCount = int(qMin<qint64>(span, maxPoints));

            QVector<qint64> sampledFrames;
            sampledFrames.reserve(pointCount);
            QJsonArray framesJson;
            for (int p = 0; p < pointCount; ++p) {
                const qint64 frameNo = (pointCount <= 1)
                                           ? lastFrame
                                           : (firstFrame + qRound64(double(p) * double(span - 1) / double(pointCount - 1)));
                sampledFrames.append(frameNo);
                framesJson.append(frameNo);
            }

            QJsonObject series;
            for (int ch = 0; ch < host.channels->count(); ++ch) {
                if (host.channels->channel(ch).staticChannel)
                    continue;
                QJsonArray vals;
                bool anyFinite = false;
                for (qint64 frameNo : sampledFrames) {
                    const float v = host.channels->valueAt(ch, frameNo);
                    if (std::isfinite(v)) {
                        anyFinite = true;
                        vals.append(double(v));
                    } else {
                        vals.append(QJsonValue::Null);
                    }
                }
                if (anyFinite)
                    series.insert(QString::number(ch), vals);
            }

            waveform.insert(QStringLiteral("firstFrame"), firstFrame);
            waveform.insert(QStringLiteral("lastFrame"), lastFrame);
            waveform.insert(QStringLiteral("frames"), framesJson);
            waveform.insert(QStringLiteral("series"), series);
        }
    }

    QJsonObject workspace = host.readWorkspaceLayout ? host.readWorkspaceLayout() : QJsonObject{};

    QJsonArray terminal;
    if (host.readRecentTerminal) {
        for (const QString &line : host.readRecentTerminal(120))
            terminal.append(line);
    }

    QJsonArray commands;
    if (host.commands) {
        const QJsonArray full = host.commands->toJson();
        for (const QJsonValue &v : full) {
            QJsonObject obj = v.toObject();
            obj.insert(QStringLiteral("hex"), obj.value(QStringLiteral("format")).toString() == QLatin1String("hex"));
            commands.append(obj);
        }
    }

    QJsonArray flows;
    QJsonArray variables;
    if (host.automation) {
        for (const auto &flow : host.automation->flows()) {
            flows.append(QJsonObject{
                {QStringLiteral("id"), flow.id},
                {QStringLiteral("name"), flow.name},
            });
        }
        const auto &vars = host.automation->variables();
        for (auto it = vars.cbegin(); it != vars.cend(); ++it) {
            variables.append(QJsonObject{
                {QStringLiteral("name"), it.key()},
                {QStringLiteral("value"), it.value()},
            });
        }
    }

    QJsonArray profiles;
    QString currentProfile;
    if (host.profiles) {
        currentProfile = host.profiles->currentName();
        for (int i = 0; i < host.profiles->count(); ++i)
            profiles.append(host.profiles->at(i).name);
    }

    const QJsonObject payload{
        {QStringLiteral("version"), QCoreApplication::applicationVersion()},
        {QStringLiteral("allowWrite"), m_config.allowWrite},
        {QStringLiteral("state"), state},
        {QStringLiteral("workspace"), workspace},
        {QStringLiteral("waveform"), waveform},
        {QStringLiteral("channels"), channels},
        {QStringLiteral("terminal"), terminal},
        {QStringLiteral("commands"), commands},
        {QStringLiteral("flows"), flows},
        {QStringLiteral("variables"), variables},
        {QStringLiteral("profiles"), profiles},
        {QStringLiteral("currentProfile"), currentProfile},
    };
    return payload;
}

void McpBridgeServer::handleApiConfigBundle(QTcpSocket *socket)
{
    const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};
    const QJsonObject bundle = host.readConfigBundle ? host.readConfigBundle() : QJsonObject{};
    sendHttpResponse(socket, 200, "OK", QJsonDocument(bundle).toJson(QJsonDocument::Compact));
}

void McpBridgeServer::handleApiFont(QTcpSocket *socket, const PendingRequest &req)
{
    const QString path = findSystemCjkFont();
    if (path.isEmpty()) {
        sendHttpResponse(socket, 404, "Not Found", R"({"error":"no cjk font available"})");
        return;
    }
    const QFileInfo info(path);
    const QByteArray etag = "\"" + QByteArray::number(info.size()) + "-"
                            + QByteArray::number(info.lastModified().toMSecsSinceEpoch()) + "\"";
    if (req.headers.value("if-none-match") == etag) {
        sendHttpResponse(socket, 304, "Not Modified", {}, "text/plain",
                         {{"ETag", etag}, {"Cache-Control", "public, max-age=86400"}});
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        sendHttpResponse(socket, 500, "Internal Server Error", R"({"error":"failed to read font"})");
        return;
    }
    sendHttpResponse(socket, 200, "OK", file.readAll(), "application/octet-stream",
                     {{"ETag", etag}, {"Cache-Control", "public, max-age=86400"}});
}

bool McpBridgeServer::tryServeWasmFile(QTcpSocket *socket, const PendingRequest &req)
{
    const QString wasmDir = effectiveWasmDir();
    if (wasmDir.isEmpty() || !req.path.startsWith('/'))
        return false;
    const QString rel = QString::fromUtf8(req.path.mid(1));
    // build-wasm also contains build logs and CMake cache files.
    if (rel != QStringLiteral("Velix.js") && rel != QStringLiteral("Velix.wasm")
        && rel != QStringLiteral("qtloader.js"))
        return false;

    const QFileInfo info(QDir(wasmDir).filePath(rel));
    const QString canonical = info.canonicalFilePath();
    if (!info.isFile() || !canonical.startsWith(wasmDir + QLatin1Char('/')))
        return false;

    const QByteArray etag = "\"" + QByteArray::number(info.size()) + "-"
                            + QByteArray::number(info.lastModified().toMSecsSinceEpoch()) + "\"";
    if (req.headers.value("if-none-match") == etag) {
        sendHttpResponse(socket, 304, "Not Modified", {}, "text/plain",
                         {{"ETag", etag}, {"Cache-Control", "no-cache"}});
        return true;
    }

    QFile file(canonical);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray bytes = file.readAll();
    sendHttpResponse(socket, 200, "OK", bytes, mimeTypeForWasmFile(info.fileName()),
                     {{"ETag", etag}, {"Cache-Control", "no-cache"}});
    return true;
}

void McpBridgeServer::handleApiTool(QTcpSocket *socket, const PendingRequest &req)
{
    const QByteArray body = req.buffer.mid(req.headerEnd, req.contentLength);
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        const QJsonObject err{{QStringLiteral("ok"), false}, {QStringLiteral("output"), tr("无效 JSON")}};
        sendHttpResponse(socket, 400, "Bad Request", QJsonDocument(err).toJson(QJsonDocument::Compact));
        return;
    }

    dispatchTool(doc.object(), [this, peer = QPointer<QTcpSocket>(socket)](int status, QJsonObject out) {
        if (!peer) return;
        sendHttpResponse(peer, status, status == 200 ? "OK" : status == 403 ? "Forbidden"
                         : status == 409 ? "Conflict" : "Bad Request", QJsonDocument(out).toJson(QJsonDocument::Compact));
    });
}

void McpBridgeServer::dispatchTool(const QJsonObject &obj, std::function<void(int, QJsonObject)> respond)
{
    const QString name = obj.value(QStringLiteral("name")).toString();
    const QJsonObject arguments = obj.value(QStringLiteral("arguments")).toObject();
    if (name.isEmpty() || !hasToolNamed(name)) {
        const QJsonObject err{{QStringLiteral("ok"), false}, {QStringLiteral("output"), tr("未知工具：%1").arg(name)}};
        respond(400, err);
        return;
    }
    if (toolRequiresApproval(name) && !m_config.allowWrite) {
        emit toolCalled(name, false);
        const QJsonObject err{
            {QStringLiteral("ok"), false},
            {QStringLiteral("output"), tr("当前远程服务处于仅只读模式，请在 Velix「设置 → 远程控制」中开启「允许写入配置与控制设备」。")},
        };
        respond(403, err);
        return;
    }

    const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};
    // 多人同时操作时，不让旧网页上的连接按钮切断刚换上的设备。
    if (name == "control_connection" && arguments.contains("expected") && host.readAppState) {
        const auto actual = host.readAppState().value("connection").toObject();
        const auto expected = arguments.value("expected").toObject();
        if (expected.contains("modbusPoints")) {
            const auto modbus = actual.value("panelSettings").toObject().value("modbus").toObject();
            if (expected.value("modbusPoints") != modbus.value("points")
                || expected.value("modbusBase") != modbus.value("addressBase")) {
                respond(409, {{"ok", false}, {"output", tr("远端寄存器表已变化，请重新打开后编辑")}});
                return;
            }
        }
        for (const auto key : {"session", "currentKind", "status"}) {
            if (expected.value(key) == actual.value(key)) continue;
            const QJsonObject err{{"ok", false}, {"output", tr("桌面端连接已变化，请确认当前设备后重试")}};
            respond(409, err);
            return;
        }
    }
    const ToolCall call{QStringLiteral("web"), name, arguments};
    executeTool(call, host, [self = QPointer<McpBridgeServer>(this), respond, name](ToolResult res) {
        if (!self) return;
        emit self->toolCalled(name, res.ok);
        respond(200, {{"ok", res.ok}, {"output", res.output}});
    });
}

void McpBridgeServer::handleMcpPost(QTcpSocket *socket, const PendingRequest &req)
{
    const QByteArray body = req.buffer.mid(req.headerEnd, req.contentLength);
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        sendJsonRpcError(socket, QJsonValue::Null, -32700,
                         tr("无效 JSON：%1").arg(parseError.errorString()), 400);
        return;
    }

    const QJsonObject rpc = doc.object();
    const bool hasId = rpc.contains(QStringLiteral("id"));
    const QJsonValue id = rpc.value(QStringLiteral("id"));
    const QString method = rpc.value(QStringLiteral("method")).toString();
    const QJsonObject params = rpc.value(QStringLiteral("params")).toObject();

    // JSON-RPC 通知（没有 id）：返回 202 Accepted
    if (!hasId || method.startsWith(QLatin1String("notifications/"))) {
        sendHttpResponse(socket, 202, "Accepted", {}, "text/plain",
                         {{"Mcp-Session-Id", m_sessionId}});
        return;
    }

    if (method == QLatin1String("initialize")) {
        QString protocolVersion = params.value(QStringLiteral("protocolVersion")).toString().trimmed();
        if (protocolVersion.isEmpty())
            protocolVersion = QString::fromLatin1(kDefaultProtocolVersion);
        const QString version = QCoreApplication::applicationVersion().isEmpty()
                                    ? QStringLiteral("0.0.0")
                                    : QCoreApplication::applicationVersion();
        const QJsonObject result{
            {QStringLiteral("protocolVersion"), protocolVersion},
            {QStringLiteral("capabilities"), QJsonObject{
                {QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), false}}},
            }},
            {QStringLiteral("serverInfo"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("velix")},
                {QStringLiteral("version"), version},
            }},
            {QStringLiteral("instructions"), defaultSystemPrompt()},
        };
        sendJsonRpcResult(socket, id, result, m_sessionId);
        return;
    }

    if (method == QLatin1String("ping")) {
        sendJsonRpcResult(socket, id, QJsonObject{}, m_sessionId);
        return;
    }

    if (method == QLatin1String("tools/list")) {
        QJsonArray tools;
        for (const ToolSpec &spec : defaultTools()) {
            const bool writeTool = toolRequiresApproval(spec.name);
            if (writeTool && !m_config.allowWrite)
                continue;
            tools.append(QJsonObject{
                {QStringLiteral("name"), spec.name},
                {QStringLiteral("description"), spec.description},
                {QStringLiteral("inputSchema"), spec.parameters},
                {QStringLiteral("annotations"), QJsonObject{
                    {QStringLiteral("readOnlyHint"), !writeTool},
                    {QStringLiteral("destructiveHint"), writeTool},
                }},
            });
        }
        sendJsonRpcResult(socket, id, QJsonObject{{QStringLiteral("tools"), tools}}, m_sessionId);
        return;
    }

    if (method == QLatin1String("tools/call")) {
        const QString name = params.value(QStringLiteral("name")).toString();
        const QJsonObject arguments = params.value(QStringLiteral("arguments")).toObject();
        if (name.isEmpty() || !hasToolNamed(name)) {
            sendJsonRpcError(socket, id, -32602, tr("未知工具：%1").arg(name), 200, m_sessionId);
            return;
        }
        if (toolRequiresApproval(name) && !m_config.allowWrite) {
            const QJsonObject denied{
                {QStringLiteral("content"), QJsonArray{QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"), tr("当前远程 MCP 服务处于仅只读模式，已拒绝写入或设备控制操作「%1」。"
                                                "请在 Velix「设置 → 远程控制」中开启「允许写入配置与控制设备」。").arg(name)},
                }}},
                {QStringLiteral("isError"), true},
            };
            emit toolCalled(name, false);
            sendJsonRpcResult(socket, id, denied, m_sessionId);
            return;
        }

        const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};
        const ToolCall call{id.toVariant().toString(), name, arguments};
        QPointer<QTcpSocket> guardedSocket(socket);
        const QByteArray sessionId = m_sessionId;
        executeTool(call, host, [this, guardedSocket, id, name, sessionId](ToolResult res) {
            emit toolCalled(name, res.ok);
            if (!guardedSocket)
                return;
            const QJsonObject payload{
                {QStringLiteral("content"), QJsonArray{QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"), res.output},
                }}},
                {QStringLiteral("isError"), !res.ok},
            };
            sendJsonRpcResult(guardedSocket, id, payload, sessionId);
        });
        return;
    }

    sendJsonRpcError(socket, id, -32601, tr("不支持的方法：%1").arg(method), 200, m_sessionId);
}

void McpBridgeServer::sendJsonRpcResult(QTcpSocket *socket, const QJsonValue &id, const QJsonObject &result,
                                        const QByteArray &sessionId)
{
    const QJsonObject response{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("result"), result},
    };
    QList<QPair<QByteArray, QByteArray>> headers;
    if (!sessionId.isEmpty())
        headers.append({"Mcp-Session-Id", sessionId});
    sendHttpResponse(socket, 200, "OK", QJsonDocument(response).toJson(QJsonDocument::Compact),
                     "application/json; charset=utf-8", headers);
}

void McpBridgeServer::sendJsonRpcError(QTcpSocket *socket, const QJsonValue &id, int code, const QString &message,
                                       int httpStatus, const QByteArray &sessionId)
{
    const QJsonObject response{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("error"), QJsonObject{
            {QStringLiteral("code"), code},
            {QStringLiteral("message"), message},
        }},
    };
    QList<QPair<QByteArray, QByteArray>> headers;
    if (!sessionId.isEmpty())
        headers.append({"Mcp-Session-Id", sessionId});
    const QByteArray statusText = httpStatus == 400 ? "Bad Request" : "OK";
    sendHttpResponse(socket, httpStatus, statusText, QJsonDocument(response).toJson(QJsonDocument::Compact),
                     "application/json; charset=utf-8", headers);
}

void McpBridgeServer::sendHttpResponse(QTcpSocket *socket, int statusCode, const QByteArray &statusText,
                                       const QByteArray &body, const QByteArray &contentType,
                                       const QList<QPair<QByteArray, QByteArray>> &extraHeaders)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray raw;
    raw.reserve(256 + body.size());
    raw.append("HTTP/1.1 ");
    raw.append(QByteArray::number(statusCode));
    raw.append(' ');
    raw.append(statusText);
    raw.append("\r\n");
    if (!body.isEmpty()) {
        raw.append("Content-Type: ");
        raw.append(contentType);
        raw.append("\r\n");
    }
    if (statusCode != 204 && statusCode != 304) {
        raw.append("Content-Length: ");
        raw.append(QByteArray::number(body.size()));
        raw.append("\r\n");
    }
    raw.append("Access-Control-Allow-Origin: *\r\n");
    raw.append("Access-Control-Allow-Methods: GET, POST, DELETE, OPTIONS\r\n");
    raw.append("Access-Control-Allow-Headers: Content-Type, Authorization, Mcp-Session-Id, Accept\r\n");
    raw.append("Connection: close\r\n");
    for (const auto &[k, v] : extraHeaders) {
        raw.append(k);
        raw.append(": ");
        raw.append(v);
        raw.append("\r\n");
    }
    raw.append("\r\n");
    raw.append(body);
    socket->write(raw);
    if (body.size() < 256 * 1024)
        socket->flush();
    socket->disconnectFromHost();
}

} // namespace Ai

#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
void Ai::McpBridgeServer::startRelay()
{
    if (m_config.shareUrl().isEmpty()) {
        m_relayStatus = tr(" · 公网未配置，请检查中转地址与密钥");
        return;
    }
    QUrl url(m_config.relayBase());
    url.setScheme(url.scheme() == "https" ? "wss" : "ws");
    url.setPath("/host");
    auto *live = m_live;
    auto *control = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, live);
    control->setMaxAllowedIncomingMessageSize(1024);
    auto *retry = new QTimer(control);
    retry->setSingleShot(true);
    auto *watchdog = new QTimer(control);
    watchdog->setSingleShot(true);
    auto backoff = std::make_shared<int>(0);
    auto reconnect = [this, live, control, retry, watchdog, backoff] {
        if (live != m_live || retry->isActive()) return;
        watchdog->stop();
        if (int(control->closeCode()) == 4001) {
            m_relayStatus = tr(" · 公网中转注册失败：请检查注册密钥");
            emit stateChanged();
            return;
        }
        const int delayMs = qMin(30000, 2000 << qMin(*backoff, 4));
        ++(*backoff);
        m_relayStatus = tr(" · 公网中转断开，%1 秒后重试").arg(delayMs / 1000);
        retry->start(delayMs);
        emit stateChanged();
    };
    connect(control, &QWebSocket::disconnected, this, reconnect);
    connect(control, &QWebSocket::errorOccurred, this, reconnect);
    connect(watchdog, &QTimer::timeout, control, [control, reconnect] {
        control->abort();
        reconnect();
    });
    connect(retry, &QTimer::timeout, this, [this, live, url, control, watchdog] {
        if (live != m_live) return;
        m_relayStatus = tr(" · 正在连接公网中转");
        watchdog->start(15000);
        control->open(url);
    });
    connect(control, &QWebSocket::connected, this, [this, live, control, retry] {
        if (live != m_live) return;
        retry->stop();
        QJsonObject auth{{"registration", RelayChannel::registration(m_config.accessKey)}};
        auth.insert("hostKey", m_config.selfHosted ? m_config.relayHostKey
                                                   : qEnvironmentVariable("VELIX_OFFICIAL_RELAY_HOST_KEY"));
        control->sendTextMessage(QString::fromUtf8(QJsonDocument(auth).toJson(QJsonDocument::Compact)));
    });
    connect(control, &QWebSocket::textMessageReceived, this,
            [this, live, url, watchdog, control, backoff](const QString &message) mutable {
        if (live != m_live) return;
        if (message == "ready" || message == "heartbeat") {
            *backoff = 0;
            watchdog->start(65000);
            m_relayStatus = tr(" · 公网中转在线");
            if (message == "ready") emit stateChanged();
            return;
        }
        if (!RelayChannel::validSecret(message)) { control->abort(); return; }
        if (live->findChildren<RelayChannel *>().size() >= 8) return;
        url.setPath("/pair");
        QNetworkRequest req(url);
        req.setRawHeader("X-Velix-Ticket", message.toLatin1());
        auto *peer = new RelayChannel(live, m_config.accessKey, true);
        connect(peer, &RelayChannel::disconnected, peer, &QObject::deleteLater);
        auto *timeout = new QTimer(peer);
        timeout->setSingleShot(true);
        connect(timeout, &QTimer::timeout, peer, [peer] { peer->abort(); peer->deleteLater(); });
        timeout->start(10000);
        connect(peer, &RelayChannel::connected, this, [this, live, peer, timeout] {
            if (live != m_live) return;
            timeout->stop();
            serveStream(peer, true, "Velix Relay");
        });
        peer->open(req);
    });
    retry->start(0);
}

void Ai::McpBridgeServer::acceptStream()
{
    auto *ws = m_live->nextPendingConnection();
    if (!ws) return;
    ws->setParent(m_live);
    connect(ws, &QWebSocket::disconnected, ws, &QObject::deleteLater);
    const auto request = ws->request();
    const QUrl origin(ws->origin());
    // 浏览器只能从同源页面访问，桌面客户端不发送 Origin。
    if (request.url().path() != "/api/live" || (!ws->origin().isEmpty()
        && ((origin.scheme() != "http" && origin.scheme() != "https")
            || origin.host().compare(request.url().host(), Qt::CaseInsensitive) != 0
            || origin.port(origin.scheme() == "https" ? 443 : 80) != request.url().port(80)))) {
        ws->close(QWebSocketProtocol::CloseCodePolicyViolated);
        return;
    }
    ws->setMaxAllowedIncomingMessageSize(kMaxBodyBytes);
    serveStream(ws, false, request.rawHeader("User-Agent"));
}

template<class Peer>
void Ai::McpBridgeServer::serveStream(Peer *ws, bool relay, const QByteArray &agent)
{
    struct Stream {
        bool authenticated = false, files = false;
        int outstanding = 0;
        int idle = 0;
        qint64 next = -1;
        QString session;
        QString clientAddress;
        PendingRequest identity;
        QJsonObject previous;
        QJsonObject previousWaveform;
        QElapsedTimer activity;
    };
    auto stream = std::make_shared<Stream>();
    if (relay) stream->identity.path = "/relay";
    stream->identity.headers["user-agent"] = agent;
    stream->activity.start();
    connect(ws, &Peer::disconnected, this, [this, stream] {
        if (!stream->authenticated || stream->clientAddress.isEmpty()) return;
        stream->identity.method = "DELETE";
        noteClient(stream->clientAddress, stream->identity);
    });
    auto *timer = new QTimer(ws);
    timer->setTimerType(Qt::PreciseTimer);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, ws, stream, timer, relay] {
        if (ws->parent() != m_live || ws->state() != QAbstractSocket::ConnectedState) return;
        if (!stream->authenticated || stream->activity.elapsed() > 15000) {
            ws->close();
            return;
        }
        // 限制未确认的批次。慢端恢复后仍从未发出的第一帧开始，不排队累积快照。
        if (stream->outstanding >= 6 || ws->bytesToWrite() > 1024 * 1024) {
            timer->start(25);
            return;
        }
        QUrlQuery query;
        query.addQueryItem("samples", "1");
        query.addQueryItem("next", QString::number(stream->next));
        query.addQueryItem("session", stream->session);
        if (std::exchange(stream->files, false)) query.addQueryItem("files", "1");
        QByteArray samples;
        auto snap = makeSnapshot(query, &samples);
        if (relay && !m_config.relayWrite) snap.insert("allowWrite", false);
        const auto wf = snap.value("waveform").toObject();
        const auto session = snap.value("state").toObject().value("connection").toObject().value("session").toString();
        if (session != stream->session) stream->next = -1;
        stream->session = session;
        const int sampleCount = wf.value("count").toInt();
        if (wf.contains("count"))
            stream->next = wf.value("firstFrame").toInteger() + sampleCount;
        bool changed = sampleCount > 0 || wf != stream->previousWaveform;
        stream->previousWaveform = wf;
        // WebSocket 有序可靠，每次建连先发完整状态，后续省略未变化的顶层字段。
        // 波形头始终与本批二进制数据一起发送，空批次也是保活信号。
        for (auto it = snap.begin(); it != snap.end();) {
            const auto key = it.key();
            if (key == "waveform") { ++it; continue; }
            if (stream->previous.value(key) == it.value()) {
                it = snap.erase(it);
            } else {
                changed = true;
                stream->previous.insert(key, it.value());
                ++it;
            }
        }
        const auto header = QJsonDocument(snap).toJson(QJsonDocument::Compact);
        QByteArray packet(4, Qt::Uninitialized);
        qToLittleEndian(quint32(header.size()), packet.data());
        packet.append(header).append(samples);
        ++stream->outstanding;
        ws->sendBinaryMessage(packet);
        const bool behind = stream->next >= 0 && stream->next < wf.value("totalFrames").toInteger();
        if (behind) {
            stream->idle = 0;
            timer->start(0);
        } else if (changed) {
            stream->idle = 0;
            timer->start(25);
        } else {
            stream->idle = qMin(stream->idle + 1, 3);
            timer->start(25 << stream->idle);
        }
    });
    timer->start(5000);
    connect(ws, &Peer::textMessageReceived, this, [this, ws, stream, timer, relay](const QString &message) {
        if (ws->parent() != m_live || ws->state() != QAbstractSocket::ConnectedState) return;
        stream->activity.start();
        if (!stream->authenticated) {
            const auto hello = QJsonDocument::fromJson(message.toUtf8()).object();
            if (!hello.contains("token") || hello.value("token").toString() != (relay ? QString() : m_config.directToken())) {
                ws->sendTextMessage("unauthorized");
                ws->close(QWebSocketProtocol::CloseCodePolicyViolated);
                return;
            }
            stream->authenticated = true;
            if (relay && hello.value("wantConfig").toBool()) {
                const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};
                const QJsonObject bundle = host.readConfigBundle ? host.readConfigBundle() : QJsonObject{};
                ws->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"config", bundle}})
                                                          .toJson(QJsonDocument::Compact)));
            }
            stream->identity.headers["x-velix-client"] = hello.value("client").toString().left(48).toUtf8();
            stream->identity.headers["x-velix-kind"] = hello.value("kind").toString().left(16).toUtf8();
            stream->clientAddress = relay ? m_config.relayBase() : ws->peerAddress().toString();
            noteClient(stream->clientAddress, stream->identity);
            stream->next = hello.value("next").toInteger(-1);
            stream->session = hello.value("session").toString();
            timer->start(0);
            return;
        }
        if (message == "ping") {
            noteClient(stream->clientAddress, stream->identity);
            ws->sendTextMessage("pong");
        } else if (message == "ack" || message == "ack-files") {
            if (stream->outstanding > 0) --stream->outstanding;
            if (message == "ack-files") {
                stream->files = true;
                stream->idle = 0;
                if (timer->isActive() && timer->remainingTime() > 25) timer->start(0);
            }
        } else {
            const auto obj = QJsonDocument::fromJson(message.toUtf8()).object();
            const auto id = obj.value("id").toInteger(-1);
            if (id < 0) return;
            if (relay && !m_config.relayWrite) {
                const QJsonObject denied{{"id", id}, {"ok", false}, {"output", tr("公网会话仅允许查看")}};
                ws->sendTextMessage(QString::fromUtf8(QJsonDocument(denied).toJson(QJsonDocument::Compact)));
                return;
            }
            dispatchTool(obj, [peer = QPointer<Peer>(ws), id, stream, timer](int, QJsonObject result) {
                if (!peer || peer->state() != QAbstractSocket::ConnectedState) return;
                result.insert("id", id);
                peer->sendTextMessage(QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
                stream->idle = 0;
                if (timer->isActive() && timer->remainingTime() > 25) timer->start(0);
            });
        }
    });
}
#endif
