#pragma once

#include "comm/datasource.h"

class QWebSocket;

// WebSocket 客户端：连 ws:// 或 wss:// 地址(ESP32 网页服务器、Node-RED……)。
// 收到的文本消息后面补一个换行(一条消息一行)，二进制消息原样交给后面；发的时候按选的格式发文本或二进制
class WebSocketSource : public DataSource
{
    Q_OBJECT

public:
    explicit WebSocketSource(QObject *parent = nullptr);

    void open(const QString &url, bool sendAsText);

    void close() override;
    bool isOpen() const override;
    bool isConnecting() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    QWebSocket *m_socket;
    QString m_url;
    bool m_sendAsText = true;
    bool m_wasOpen = false;
};
