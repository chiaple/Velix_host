#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>

class QTcpServer;
class QTcpSocket;
class RemoteFs;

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

    // 在线文件(#10)：不先下载，浏览器要哪一段就从在线位置读哪一段转给它。
    // opener 按连接编号造访问在线位置的对象(文件区设置，它管着连接和密码)
    using RemoteOpener = std::function<RemoteFs *(const QString &connectionId, QObject *parent)>;
    void setRemoteOpener(RemoteOpener opener) { m_remoteOpener = std::move(opener); }
    RemoteFs *openRemote(const QString &connectionId, QObject *parent) const
    {
        return m_remoteOpener ? m_remoteOpener(connectionId, parent) : nullptr;
    }
    // remoteRef："<连接编号>:<在线路径>"(FileEntry::remote)
    QString urlForRemote(const QString &remoteRef);

private:
    explicit LocalMediaServer(QObject *parent = nullptr);
    ~LocalMediaServer() override;

    void ensureStarted();
    void handleConnection();
    void processHttpRequest(QTcpSocket *socket, const QByteArray &rawHeaders);
    struct RemoteSource;
    bool ensureRemoteFs(const std::shared_ptr<RemoteSource> &source);
    bool requestRemoteBlock(const std::shared_ptr<RemoteSource> &source, qint64 block, bool demand);
    void serveRemote(QTcpSocket *socket, const QByteArray &method, const QByteArray &rangeHeader,
                     const std::shared_ptr<RemoteSource> &source);
    void streamRemote(QTcpSocket *socket, const QByteArray &method, const QByteArray &rangeHeader,
                      const std::shared_ptr<RemoteSource> &source);

    QTcpServer *m_server = nullptr;
    QString m_sessionToken;
    QHash<QString, QString> m_tokenToPath;
    QHash<QString, QString> m_pathToToken;
    RemoteOpener m_remoteOpener;
    QHash<QString, std::shared_ptr<RemoteSource>> m_remoteSources;  // 令牌 → 在线文件
    QHash<QString, QString> m_remoteToToken;
    quint64 m_nextTag = 1;
};
