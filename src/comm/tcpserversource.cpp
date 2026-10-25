#include "comm/tcpserversource.h"

#include <QTcpServer>
#include <QTcpSocket>

TcpServerSource::TcpServerSource(QObject *parent)
    : DataSource(parent)
    , m_server(new QTcpServer(this))
{
    connect(m_server, &QTcpServer::newConnection, this, &TcpServerSource::acceptClients);
}

bool TcpServerSource::open(quint16 port)
{
    close();
    // QHostAddress::Any：本机所有网卡都监听，同一个局域网里的设备都能连上来
    if (!m_server->listen(QHostAddress::Any, port)) {
        emit errorOccurred(tr("TCP 服务器开不了端口 %1：%2").arg(port).arg(m_server->errorString()));
        return false;
    }
    emit opened();
    emit notice(tr("等设备连到本机端口 %1…").arg(port));
    return true;
}

void TcpServerSource::acceptClients()
{
    while (QTcpSocket *client = m_server->nextPendingConnection()) {
        m_clients.append(client);
        emit notice(tr("设备 %1 连上了(现在 %2 个)").arg(peerName(client)).arg(m_clients.size()));
        connect(client, &QTcpSocket::readyRead, this, [this, client] { emit bytesReceived(client->readAll()); });
        connect(client, &QTcpSocket::disconnected, this, [this, client] {
            m_clients.removeOne(client);
            emit notice(tr("设备 %1 断开了(还剩 %2 个)").arg(peerName(client)).arg(m_clients.size()));
            client->deleteLater();  // 不能在它自己的信号里直接 delete，交给事件循环稍后删
        });
    }
}

QString TcpServerSource::peerName(const QTcpSocket *socket)
{
    return QStringLiteral("%1:%2").arg(socket->peerAddress().toString()).arg(socket->peerPort());
}

void TcpServerSource::close()
{
    if (!m_server->isListening())
        return;
    for (QTcpSocket *client : std::as_const(m_clients)) {
        client->disconnect(this);  // 断开信号连接：下面关的时候不再一条条提示"断开了"
        client->abort();
        client->deleteLater();
    }
    m_clients.clear();
    m_server->close();
    emit closed();
}

bool TcpServerSource::isOpen() const
{
    return m_server->isListening();
}

qint64 TcpServerSource::write(const QByteArray &data)
{
    if (m_clients.isEmpty()) {
        emit errorOccurred(tr("还没有设备连上来，发不出去"));
        return -1;
    }
    for (QTcpSocket *client : std::as_const(m_clients))
        client->write(data);
    return data.size();
}

QString TcpServerSource::description() const
{
    return tr("TCP 服务器 :%1 · %2 个设备").arg(m_server->serverPort()).arg(m_clients.size());
}
