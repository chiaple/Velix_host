#pragma once

#include <QList>

#include "comm/datasource.h"

class QTcpServer;
class QTcpSocket;

// TCP 服务器：在本机开一个端口，等设备连上来(设备做客户端时用)。
// 可以同时连好几个：收到的数据合在一起交给后面，发出去的发给所有连着的设备。
// 开始监听就算"已连接"(打开了)，设备连上 / 断开在命令行里记一笔
class TcpServerSource : public DataSource
{
    Q_OBJECT

public:
    explicit TcpServerSource(QObject *parent = nullptr);

    bool open(quint16 port);
    int clientCount() const { return int(m_clients.size()); }

    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void acceptClients();
    static QString peerName(const QTcpSocket *socket);

    QTcpServer *m_server;
    QList<QTcpSocket *> m_clients;
};
