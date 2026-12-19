#pragma once

#include <QHash>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

#include "ai/agenttools.h"

class QTcpServer;
class QTcpSocket;
class QWebSocketServer;
class QUrlQuery;

namespace Ai {

// 本地 / 局域网远程控制与 MCP(Model Context Protocol) Streamable HTTP 桥接服务：
//   - 默认仅监听 127.0.0.1；开启 allowLan 时监听 0.0.0.0（必须配置访问令牌）
//   - POST /mcp：标准 MCP Streamable HTTP，供 Antigravity、Claude Code、Cursor 等外部 AI 接入
//   - GET /：内置响应式 Web 控制台，手机 / 浏览器打开即可看实时通道、终端日志、发指令、运行流程
//   - GET /api/snapshot & POST /api/tool：供 Web 控制台及后续远程 Velix 客户端复用的实时数据与控制接口
// 属于 velixcore，不依赖 Widgets，便于在无界面单元测试里直接验证协议与权限拦截。
class McpBridgeServer : public QObject
{
    Q_OBJECT

public:
    static constexpr quint16 kDefaultPort = 27410;

    struct Config
    {
        bool enabled = false;
        quint16 port = kDefaultPort;
        bool allowLan = false;    // false = 仅 127.0.0.1；true = 0.0.0.0（局域网/内网穿透，必须设令牌）
        bool allowWrite = false;  // false = 仅只读工具；true = 允许写入配置与控制设备
        QString accessKey;
        bool requireLocalKey = false; // 保留旧版本机访问保护
        QString directToken() const;

        bool relayWrite = false;
        bool publicEnabled = false;
        bool selfHosted = false;
        QString relayUrl, relayHostKey;
        QString relayBase() const;
        QString shareUrl() const;
        QString lanIp; // 空值自动选择，仅影响展示和分享地址
        QString preferredHost(const QStringList &ips) const;
        static Config load();
        void save() const;
        QString endpointUrl(quint16 actualPort = 0, const QString &host = QStringLiteral("127.0.0.1")) const;
        QString webUrl(quint16 actualPort = 0, const QString &host = QStringLiteral("127.0.0.1")) const;
    };

    explicit McpBridgeServer(QObject *parent = nullptr);
    ~McpBridgeServer() override;

    // 每次调用工具或采集快照时取最新的 ToolHost（主窗口里的各业务对象与回调）
    void setHostProvider(std::function<ToolHost()> provider);

    Config config() const { return m_config; }
    bool setConfig(const Config &config);

    bool isListening() const;
    quint16 listeningPort() const;
    QString lastError() const { return m_lastError; }
    QString stateText() const;
    struct ClientInfo {
        QString address;
        QString kind;
        QElapsedTimer lastSeen;
    };
    static constexpr int kActiveSeconds = 30;
    QList<ClientInfo> activeClients() const;

    // 列出本机活跃的非回环 IPv4 地址（用于设置页展示手机/局域网访问地址）
    static QStringList localLanAddresses(QStringList *labels = nullptr);
    // 自动查找已编译的 Qt WebAssembly 网页版目录（VELIX_WASM_DIR / 程序旁 wasm / build-wasm）
    static QString findWasmDir();
    void setWasmDir(const QString &dir) { m_wasmDirOverride = dir; }

signals:
    void stateChanged();
    void toolCalled(const QString &name, bool ok);

private:
    struct PendingRequest
    {
        QByteArray buffer;
        bool headersDone = false;
        qsizetype headerEnd = 0;
        qsizetype contentLength = 0;
        QByteArray method;
        QByteArray path;
        QByteArray query;
        QHash<QByteArray, QByteArray> headers;
    };

    QJsonObject makeSnapshot(const QUrlQuery &query, QByteArray *binary);
    void dispatchTool(const QJsonObject &obj, std::function<void(int, QJsonObject)> respond);
#if defined(VELIX_HAS_WEBSOCKETS) && !defined(__EMSCRIPTEN__)
    QWebSocketServer *m_live = nullptr;
    void acceptStream();
    void startRelay();
    template<class Peer> void serveStream(Peer *ws, bool relay, const QByteArray &agent);
#endif
    void stopListening();
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    bool checkAuth(QTcpSocket *socket, const PendingRequest &req);
    void handleHttpRequest(QTcpSocket *socket, const PendingRequest &req);
    void handleMcpPost(QTcpSocket *socket, const PendingRequest &req);
    void handleApiSnapshot(QTcpSocket *socket, const PendingRequest &req);
    void handleApiConfigBundle(QTcpSocket *socket);
    void handleApiFont(QTcpSocket *socket, const PendingRequest &req);
    void handleApiTool(QTcpSocket *socket, const PendingRequest &req);
    bool tryServeWasmFile(QTcpSocket *socket, const PendingRequest &req);
    QString effectiveWasmDir() const;
    void sendHttpResponse(QTcpSocket *socket, int statusCode, const QByteArray &statusText,
                          const QByteArray &body, const QByteArray &contentType = "application/json; charset=utf-8",
                          const QList<QPair<QByteArray, QByteArray>> &extraHeaders = {});
    void sendJsonRpcResult(QTcpSocket *socket, const QJsonValue &id, const QJsonObject &result,
                           const QByteArray &sessionId = {});
    void sendJsonRpcError(QTcpSocket *socket, const QJsonValue &id, int code, const QString &message,
                          int httpStatus = 200, const QByteArray &sessionId = {});

    void noteClient(const QString &address, const PendingRequest &req);
    QHash<QByteArray, ClientInfo> m_clients;
    QString m_relayStatus;
    Config m_config;
    QTcpServer *m_server = nullptr;
    std::function<ToolHost()> m_hostProvider;
    QHash<QTcpSocket *, PendingRequest> m_pending;
    QString m_lastError;
    QByteArray m_sessionId;
    QString m_wasmDirOverride;
};

} // namespace Ai
