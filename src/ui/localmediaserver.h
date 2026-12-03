#pragma once

#include <QHash>
#include <QObject>
#include <QString>

class QTcpServer;
class QTcpSocket;

// 本机环回流媒体服务器（仅绑定 127.0.0.1，仅供软件内 WKWebView <video>/<audio> 读取已授权本地文件）：
//   macOS WKWebView 的 AVFoundation 媒体引擎不支持自定义 URL Scheme（如 velix-tile://）播放视频，
//   通过带随机 128-bit 会话令牌的本机 HTTP 206 Partial Content 端点，安全流式提供用户选择的文件与侧栏文件。
class LocalMediaServer : public QObject
{
    Q_OBJECT

public:
    static LocalMediaServer *instance();

    quint16 port() const;
    QString urlForPath(const QString &filePath);
    void unregisterPath(const QString &filePath);

private:
    explicit LocalMediaServer(QObject *parent = nullptr);
    ~LocalMediaServer() override;

    void ensureStarted();
    void handleConnection();
    void processHttpRequest(QTcpSocket *socket, const QByteArray &rawHeaders);

    QTcpServer *m_server = nullptr;
    QString m_sessionToken;
    QHash<QString, QString> m_tokenToPath;
    QHash<QString, QString> m_pathToToken;
};
