#pragma once

#include <QHash>
#include <QObject>
#include <QString>

#include <functional>

#include "ai/agenttools.h"

class QTcpServer;
class QTcpSocket;

namespace Ai {

// 本地 MCP(Model Context Protocol) Streamable HTTP 桥接服务：
// 仅监听 127.0.0.1，将 Velix 内置 AI 的 ToolHost / defaultTools() 暴露给本机任意 MCP 客户端
// （Antigravity、Claude Code、Cursor、Codex 等），让外部订阅 AI 可以直接读取实时数据并操控软件。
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
        bool allowWrite = false;  // false = 仅只读工具；true = 允许写入配置与控制设备
        QString authToken;        // 非空时要求 HTTP Header 带 Authorization: Bearer <token>

        static Config load();
        void save() const;
        QString endpointUrl(quint16 actualPort = 0) const;
    };

    explicit McpBridgeServer(QObject *parent = nullptr);
    ~McpBridgeServer() override;

    // 每次调用工具时取最新的 ToolHost（主窗口里的各业务对象与回调）
    void setHostProvider(std::function<ToolHost()> provider);

    Config config() const { return m_config; }
    bool setConfig(const Config &config);

    bool isListening() const;
    quint16 listeningPort() const;
    QString lastError() const { return m_lastError; }
    QString stateText() const;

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
        QHash<QByteArray, QByteArray> headers;
    };

    void stopListening();
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void handleHttpRequest(QTcpSocket *socket, const PendingRequest &req);
    void handleMcpPost(QTcpSocket *socket, const PendingRequest &req);
    void sendHttpResponse(QTcpSocket *socket, int statusCode, const QByteArray &statusText,
                          const QByteArray &body, const QByteArray &contentType = "application/json; charset=utf-8",
                          const QList<QPair<QByteArray, QByteArray>> &extraHeaders = {});
    void sendJsonRpcResult(QTcpSocket *socket, const QJsonValue &id, const QJsonObject &result,
                           const QByteArray &sessionId = {});
    void sendJsonRpcError(QTcpSocket *socket, const QJsonValue &id, int code, const QString &message,
                          int httpStatus = 200, const QByteArray &sessionId = {});

    Config m_config;
    QTcpServer *m_server = nullptr;
    std::function<ToolHost()> m_hostProvider;
    QHash<QTcpSocket *, PendingRequest> m_pending;
    QString m_lastError;
    QByteArray m_sessionId;
};

} // namespace Ai
