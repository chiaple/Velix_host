#pragma once

#include <QHostAddress>

#include "comm/datasource.h"

class QUdpSocket;

// UDP：在本机端口收数据报；发给填的对方地址和端口。
// 没填对方地址时，发给最后一个发来数据的那一方(设备先发过来，就能直接回它)
class UdpSource : public DataSource
{
    Q_OBJECT

public:
    explicit UdpSource(QObject *parent = nullptr);

    // remoteHost 可以是空的(回给最后发来的一方)
    bool open(quint16 localPort, const QString &remoteHost, quint16 remotePort);

    void close() override;
    bool isOpen() const override;
    qint64 write(const QByteArray &data) override;
    QString description() const override;

private:
    void readDatagrams();

    QUdpSocket *m_socket;
    QHostAddress m_remote;
    quint16 m_remotePort = 0;
    QHostAddress m_lastSender;  // 最后一个发来数据的
    quint16 m_lastSenderPort = 0;
};
