#pragma once

#include "comm/datasource.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <functional>
#include <QPointer>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class RelayChannel;

// 远程 Velix 数据源（两台电脑 Velix 互联）：
// 连接到现场电脑上开启了「远程控制与 MCP 服务」的 Velix 实例：
//   - 优先通过 /api/live 推送，旧版定时拉取 GET /api/snapshot，将远端连续样本按绝对帧号写入通道缓冲区，旧服务回退到 JustFloat 快照
//   - 本地发送的指令(write)通过长连接或 POST /api/tool(send_command) 转发到远端 Velix 及其连接的设备
// 属于 velixcore，不依赖 Widgets。
class RemoteVelixSource : public DataSource
{
    Q_OBJECT

public:
    explicit RemoteVelixSource(QObject *parent = nullptr);
    ~RemoteVelixSource() override;

    // url 支持 http://ip:port、http://ip:port/mcp 或 ip:port
    bool open(const QString &url, const QString &authToken, int intervalMs = 100, QString *error = nullptr);
    void close() override;
    // 工作台镜像保持远程会话，DataSource 的开关只跟随现场设备。
    void setMirrorMode(bool enabled) { m_mirror = enabled; }
    bool isMirrorMode() const { return m_mirror; }
    void requestFileList() { m_requestFiles = true; }
    bool reconnecting() const { return m_usingStream && m_open && !m_streamReady; }
    bool streaming() const { return m_streamReady; }
    int roundTripMs() const { return m_rtt; }
    double lagMs(double displayedEnd) const;
    bool online() const { return m_open; }
    bool writable() const { return online() && m_writable && (!m_usingStream || m_streamReady); }
    bool isOpen() const override { return m_open && (!m_mirror || m_deviceOpen); }
    void callTool(const QString &name, const QJsonObject &args, std::function<void(bool, QString)> done);
    bool isConnecting() const override { return m_connecting; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

    static QUrl normalizeBaseUrl(const QString &input);

signals:
    void remoteConfigReceived(const QJsonObject &bundle);
    void mirrorSamples(qint64 first, const QJsonArray &channels, const QList<float> &samples, double intervalUs);
    void mirrorTerminal(const QByteArray &text);
    void sessionClosed();
    void snapshotReceived(const QJsonObject &snapshot);

private:
    void setConnecting(bool connecting);
    void beginTransport();
    void poll();
    void handleSnapshot(const QJsonObject &snapshot, const QByteArray *binary);
    bool m_usingStream = false, m_streamReady = false;
    int m_rtt = -1;
    double m_stepUs = 0;
    qint64 m_latest = 0;
    QElapsedTimer m_age;
#ifdef VELIX_HAS_WEBSOCKETS
    void startStream();
    void dropStream();
    void streamFailed();
    RelayChannel *m_ws = nullptr;
    QElapsedTimer m_pingClock, m_lastPacket;
    int m_retry = 0;
    qint64 m_requestId = 0;
    QHash<qint64, std::function<void(bool, QString)>> m_calls;
#endif
    void handleSnapshotReply(QNetworkReply *reply);
    void emitTerminalDiff(const QStringList &lines);

    QNetworkAccessManager *m_nam = nullptr;
    QTimer *m_pollTimer = nullptr;
    QPointer<QNetworkReply> m_pollReply;
    QElapsedTimer m_cycleClock;
    QElapsedTimer m_dragActivity;

    QUrl m_baseUrl;
    QString m_authToken;
    int m_intervalMs = 100;
    bool m_mirror = false;
    bool m_requestFiles = false;
    bool m_deviceOpen = false;
    bool m_writable = false;
    QString m_deviceDescription;
    QString m_deviceSession;
    qint64 m_nextFrame = -1;
    bool m_open = false;
    bool m_connecting = false;
    int m_consecutiveErrors = 0;

    QString m_lastChannelHeader;
    QStringList m_lastTerminalLines;
    bool m_terminalPrimed = false;
};
