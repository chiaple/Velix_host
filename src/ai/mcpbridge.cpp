#include "ai/mcpbridge.h"

#include <QCoreApplication>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QPointer>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUuid>

#include <cmath>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "data/channelstore.h"
#include "data/commandstore.h"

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

QByteArray pathWithoutQuery(const QByteArray &rawPath)
{
    const qsizetype q = rawPath.indexOf('?');
    return q >= 0 ? rawPath.left(q) : rawPath;
}

QByteArray loadWebConsoleHtml()
{
    QFile file(QStringLiteral(":/web/remote.html"));
    if (file.open(QIODevice::ReadOnly))
        return file.readAll();
    return QByteArrayLiteral("<!doctype html><html><body><h3>Velix Remote Console resource missing</h3></body></html>");
}

} // namespace

McpBridgeServer::Config McpBridgeServer::Config::load()
{
    QSettings s;
    Config c;
    c.enabled = s.value(QStringLiteral("mcp/enabled"), false).toBool();
    const int port = s.value(QStringLiteral("mcp/port"), int(kDefaultPort)).toInt();
    c.port = (port >= 1 && port <= 65535) ? quint16(port) : kDefaultPort;
    c.allowLan = s.value(QStringLiteral("mcp/allowLan"), false).toBool();
    c.allowWrite = s.value(QStringLiteral("mcp/allowWrite"), false).toBool();
    c.authToken = s.value(QStringLiteral("mcp/authToken")).toString().trimmed();
    return c;
}

void McpBridgeServer::Config::save() const
{
    QSettings s;
    s.setValue(QStringLiteral("mcp/enabled"), enabled);
    s.setValue(QStringLiteral("mcp/port"), int(port));
    s.setValue(QStringLiteral("mcp/allowLan"), allowLan);
    s.setValue(QStringLiteral("mcp/allowWrite"), allowWrite);
    s.setValue(QStringLiteral("mcp/authToken"), authToken.trimmed());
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

QStringList McpBridgeServer::localLanAddresses()
{
    QStringList ips;
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)
            || (flags & QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() == QAbstractSocket::IPv4Protocol && !addr.isLoopback()) {
                const QString ip = addr.toString();
                if (!ip.startsWith(QLatin1String("169.254.")) && !ips.contains(ip))
                    ips.append(ip);
            }
        }
    }
    return ips;
}

McpBridgeServer::McpBridgeServer(QObject *parent)
    : QObject(parent)
    , m_sessionId(QUuid::createUuid().toByteArray(QUuid::WithoutBraces))
{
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
    m_config = config;
    m_config.authToken = m_config.authToken.trimmed();
    m_lastError.clear();
    stopListening();

    if (!m_config.enabled) {
        emit stateChanged();
        return true;
    }

    if (m_config.allowLan && m_config.authToken.isEmpty()) {
        m_lastError = tr("允许局域网访问时必须设置访问令牌");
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
            const QString host = ips.isEmpty() ? QStringLiteral("127.0.0.1") : ips.first();
            return tr("运行中（局域网）：%1（%2）").arg(m_config.webUrl(p, host), perm);
        }
        return tr("运行中（仅本机）：%1（%2）").arg(m_config.webUrl(p), perm);
    }
    return m_lastError.isEmpty() ? tr("未启动") : tr("启动失败：%1").arg(m_lastError);
}

void McpBridgeServer::stopListening()
{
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
        req.path = pathWithoutQuery(parts.at(1));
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
    if (m_config.authToken.isEmpty())
        return true;
    const QByteArray expected = "Bearer " + m_config.authToken.toUtf8();
    if (req.headers.value("authorization") == expected)
        return true;
    sendHttpResponse(socket, 401, "Unauthorized", R"({"error":"unauthorized"})",
                     "application/json; charset=utf-8",
                     {{"WWW-Authenticate", "Bearer"}});
    return false;
}

void McpBridgeServer::handleHttpRequest(QTcpSocket *socket, const PendingRequest &req)
{
    if (req.method == "OPTIONS") {
        sendHttpResponse(socket, 204, "No Content", {}, "text/plain");
        return;
    }

    if (req.method == "GET" && (req.path == "/" || req.path == "/index.html")) {
        sendHttpResponse(socket, 200, "OK", loadWebConsoleHtml(), "text/html; charset=utf-8");
        return;
    }

    if (req.method == "GET" && req.path == "/health") {
        const QJsonObject health{
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("app"), QStringLiteral("Velix")},
            {QStringLiteral("version"), QCoreApplication::applicationVersion()},
            {QStringLiteral("allowWrite"), m_config.allowWrite},
            {QStringLiteral("authRequired"), !m_config.authToken.isEmpty()},
        };
        sendHttpResponse(socket, 200, "OK", QJsonDocument(health).toJson(QJsonDocument::Compact));
        return;
    }

    if (req.path == "/api/snapshot") {
        if (req.method != "GET") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use GET"})");
            return;
        }
        if (!checkAuth(socket, req))
            return;
        handleApiSnapshot(socket);
        return;
    }

    if (req.path == "/api/tool") {
        if (req.method != "POST") {
            sendHttpResponse(socket, 405, "Method Not Allowed", R"({"error":"use POST"})");
            return;
        }
        if (!checkAuth(socket, req))
            return;
        handleApiTool(socket, req);
        return;
    }

    if (req.path != "/mcp") {
        sendHttpResponse(socket, 404, "Not Found", R"({"error":"not found"})");
        return;
    }

    if (!checkAuth(socket, req))
        return;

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

void McpBridgeServer::handleApiSnapshot(QTcpSocket *socket)
{
    const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};

    QJsonObject state = host.readAppState ? host.readAppState() : QJsonObject{};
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

    QJsonArray terminal;
    if (host.readRecentTerminal) {
        for (const QString &line : host.readRecentTerminal(120))
            terminal.append(line);
    }

    QJsonArray commands;
    if (host.commands) {
        for (int i = 0; i < host.commands->count(); ++i) {
            const Command &cmd = host.commands->at(i);
            commands.append(QJsonObject{
                {QStringLiteral("id"), cmd.id},
                {QStringLiteral("name"), cmd.name},
                {QStringLiteral("group"), cmd.group},
                {QStringLiteral("content"), cmd.content},
                {QStringLiteral("hex"), cmd.format == Command::Format::Hex},
            });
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
        {QStringLiteral("channels"), channels},
        {QStringLiteral("terminal"), terminal},
        {QStringLiteral("commands"), commands},
        {QStringLiteral("flows"), flows},
        {QStringLiteral("variables"), variables},
        {QStringLiteral("profiles"), profiles},
        {QStringLiteral("currentProfile"), currentProfile},
    };
    sendHttpResponse(socket, 200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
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

    const QJsonObject obj = doc.object();
    const QString name = obj.value(QStringLiteral("name")).toString();
    const QJsonObject arguments = obj.value(QStringLiteral("arguments")).toObject();
    if (name.isEmpty() || !hasToolNamed(name)) {
        const QJsonObject err{{QStringLiteral("ok"), false}, {QStringLiteral("output"), tr("未知工具：%1").arg(name)}};
        sendHttpResponse(socket, 400, "Bad Request", QJsonDocument(err).toJson(QJsonDocument::Compact));
        return;
    }
    if (toolRequiresApproval(name) && !m_config.allowWrite) {
        emit toolCalled(name, false);
        const QJsonObject err{
            {QStringLiteral("ok"), false},
            {QStringLiteral("output"), tr("当前远程服务处于仅只读模式，请在 Velix「设置 → AI 助手」中开启「允许写入配置与控制设备」。")},
        };
        sendHttpResponse(socket, 403, "Forbidden", QJsonDocument(err).toJson(QJsonDocument::Compact));
        return;
    }

    const ToolHost host = m_hostProvider ? m_hostProvider() : ToolHost{};
    const ToolCall call{QStringLiteral("web"), name, arguments};
    QPointer<QTcpSocket> guardedSocket(socket);
    executeTool(call, host, [this, guardedSocket, name](ToolResult res) {
        emit toolCalled(name, res.ok);
        if (!guardedSocket)
            return;
        const QJsonObject out{
            {QStringLiteral("ok"), res.ok},
            {QStringLiteral("output"), res.output},
        };
        sendHttpResponse(guardedSocket, 200, "OK", QJsonDocument(out).toJson(QJsonDocument::Compact));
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
                                                "请在 Velix「设置 → AI 助手」中开启「允许写入配置与控制设备」。").arg(name)},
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
    raw.append("Content-Length: ");
    raw.append(QByteArray::number(body.size()));
    raw.append("\r\n");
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
    socket->flush();
    socket->disconnectFromHost();
}

} // namespace Ai
