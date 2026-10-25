#pragma once

#include "comm/datasource.h"

class QTcpSocket;

// TCP 客户端：主动连到设备(ESP32、以太网板子、Wi-Fi 模块……)开的 TCP 服务器。
// 连接要等一会儿(握手)，所以 open 只是开始连，真正连上时才发 opened；连不上发 errorOccurred
class TcpClientSource : public DataSource
{
    Q_OBJECT

public:
    explicit TcpClientSource(QObject *parent = nullptr);

    void open(const QString &host, quint16 port);
    bool isConnecting() const;  // 正在连(还没连上)

    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    QTcpSocket *m_socket;
    QString m_host;
    quint16 m_port = 0;
    bool m_wasOpen = false;  // 发过 opened：断开时才发 closed(没连上就失败的不算断开)
};
