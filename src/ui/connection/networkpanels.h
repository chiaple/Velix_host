#pragma once

#include "ui/connection/connectionpanel.h"

class QLineEdit;
class QSpinBox;
class TcpClientSource;
class TcpServerSource;
class UdpSource;

// 网络的三种连接方式。参数都很少(地址、端口)，放在一个文件里

// TCP 客户端：地址、端口
class TcpClientPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit TcpClientPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("tcpClient"); }
    QString title() const override { return tr("TCP 客户端"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    TcpClientSource *m_source;
    QLineEdit *m_host;
    QSpinBox *m_port;
};

// TCP 服务器：监听端口
class TcpServerPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit TcpServerPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("tcpServer"); }
    QString title() const override { return tr("TCP 服务器"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    TcpServerSource *m_source;
    QSpinBox *m_port;
};

// UDP：本地端口，对方地址和端口(可以不填)
class UdpPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit UdpPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("udp"); }
    QString title() const override { return tr("UDP"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    UdpSource *m_source;
    QSpinBox *m_localPort;
    QLineEdit *m_remoteHost;
    QSpinBox *m_remotePort;
};
