#include "comm/udpsource.h"

#include <QNetworkDatagram>
#include <QUdpSocket>

UdpSource::UdpSource(QObject *parent)
    : DataSource(parent)
    , m_socket(new QUdpSocket(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &UdpSource::readDatagrams);
}

bool UdpSource::open(quint16 localPort, const QString &remoteHost, quint16 remotePort)
{
    close();
    m_remote = remoteHost.trimmed().isEmpty() ? QHostAddress() : QHostAddress(remoteHost.trimmed());
    if (!remoteHost.trimmed().isEmpty() && m_remote.isNull()) {
        emit errorOccurred(tr("对方地址 %1 不是 IP 地址").arg(remoteHost));
        return false;
    }
    m_remotePort = remotePort;
    m_lastSender.clear();
    m_lastSenderPort = 0;
    // ShareAddress：别的程序也在收这个端口(比如广播)时也能一起收
    if (!m_socket->bind(QHostAddress::Any, localPort, QUdpSocket::ShareAddress)) {
        emit errorOccurred(tr("UDP 开不了本地端口 %1：%2").arg(localPort).arg(m_socket->errorString()));
        return false;
    }
    emit opened();
    return true;
}

void UdpSource::readDatagrams()
{
    // 一次可能攒了好几个数据报，一个个取出来
    while (m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        m_lastSender = datagram.senderAddress();
        m_lastSenderPort = quint16(datagram.senderPort());
        emit bytesReceived(datagram.data());
    }
}

void UdpSource::close()
{
    if (m_socket->state() != QAbstractSocket::BoundState)
        return;
    m_socket->close();
    emit closed();
}

bool UdpSource::isOpen() const
{
    return m_socket->state() == QAbstractSocket::BoundState;
}

qint64 UdpSource::write(const QByteArray &data)
{
    if (!isOpen())
        return -1;
    if (!m_remote.isNull() && m_remotePort != 0)
        return m_socket->writeDatagram(data, m_remote, m_remotePort);
    if (m_lastSenderPort != 0)
        return m_socket->writeDatagram(data, m_lastSender, m_lastSenderPort);
    emit errorOccurred(tr("未填写对方地址，且尚未收到数据，无法确定发送目标"));
    return -1;
}

QString UdpSource::description() const
{
    QString text = tr("UDP :%1").arg(m_socket->localPort());
    if (!m_remote.isNull())
        text += tr(" → %1:%2").arg(m_remote.toString()).arg(m_remotePort);
    return text;
}
