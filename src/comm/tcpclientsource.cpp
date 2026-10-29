#include "comm/tcpclientsource.h"

#include <QTcpSocket>

TcpClientSource::TcpClientSource(QObject *parent)
    : DataSource(parent)
    , m_socket(new QTcpSocket(this))
{
    connect(m_socket, &QTcpSocket::connected, this, [this] {
        m_wasOpen = true;
        emit opened();
    });
    connect(m_socket, &QTcpSocket::readyRead, this, [this] { emit bytesReceived(m_socket->readAll()); });
    // 套接字的状态(查地址、连接中、已连接、没连)一变就告诉界面：开始连、连上、失败、取消都会改状态
    connect(m_socket, &QTcpSocket::stateChanged, this, &DataSource::connectingChanged);
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {
        if (m_wasOpen) {
            m_wasOpen = false;
            emit closed();
        }
    });
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        // 对方正常关掉连接也会报 RemoteHostClosedError，disconnected 里已经处理，不算错
        if (error == QAbstractSocket::RemoteHostClosedError)
            return;
        emit errorOccurred(tr("TCP %1:%2：%3").arg(m_host).arg(m_port).arg(m_socket->errorString()));
        if (!m_wasOpen)
            m_socket->abort();  // 没连上就失败了：回到没连的状态，可以重新点连接
    });
}

void TcpClientSource::open(const QString &host, quint16 port)
{
    close();
    m_host = host;
    m_port = port;
    emit notice(tr("正在连接 %1:%2…").arg(host).arg(port));
    // 异步：马上返回，连上了发 connected 信号(像发起一次 DMA，完成了进中断)
    m_socket->connectToHost(host, port);
}

bool TcpClientSource::isConnecting() const
{
    return m_socket->state() == QAbstractSocket::HostLookupState
           || m_socket->state() == QAbstractSocket::ConnectingState;
}

void TcpClientSource::close()
{
    if (m_socket->state() == QAbstractSocket::UnconnectedState)
        return;
    if (m_wasOpen)
        m_socket->disconnectFromHost();  // 正常断开：把没发完的发完再关，关好会发 disconnected
    else
        m_socket->abort();  // 还在连：直接放弃
}

bool TcpClientSource::isOpen() const
{
    return m_socket->state() == QAbstractSocket::ConnectedState;
}

qint64 TcpClientSource::write(const QByteArray &data)
{
    return isOpen() ? m_socket->write(data) : -1;
}

QString TcpClientSource::description() const
{
    return tr("TCP %1:%2").arg(m_host).arg(m_port);
}
