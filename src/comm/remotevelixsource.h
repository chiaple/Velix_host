#pragma once

#include "comm/datasource.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

// 远程 Velix 数据源（两台电脑 Velix 互联）：
// 连接到现场电脑上开启了「远程控制与 MCP 服务」的 Velix 实例：
//   - 定时拉取 GET /api/snapshot，将远端通道名/单位(#CH)、实时数值(JustFloat 帧)与新增终端行送入本地解码器
//   - 本地发送的指令(write)通过 POST /api/tool(send_command) 转发到远端 Velix 及其连接的设备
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
    bool isOpen() const override { return m_open; }
    bool isConnecting() const override { return m_connecting; }
    qint64 write(const QByteArray &data) override;
    QString description() const override;

    static QUrl normalizeBaseUrl(const QString &input);

private:
    void setConnecting(bool connecting);
    void poll();
    void handleSnapshotReply(QNetworkReply *reply);
    void emitTerminalDiff(const QStringList &lines);

    QNetworkAccessManager *m_nam = nullptr;
    QTimer *m_pollTimer = nullptr;
    QPointer<QNetworkReply> m_pollReply;
    QElapsedTimer m_cycleClock;

    QUrl m_baseUrl;
    QString m_authToken;
    int m_intervalMs = 100;
    bool m_open = false;
    bool m_connecting = false;
    int m_consecutiveErrors = 0;

    QString m_lastChannelHeader;
    QStringList m_lastTerminalLines;
    bool m_terminalPrimed = false;
};
