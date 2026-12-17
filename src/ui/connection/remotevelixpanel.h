#pragma once

#include "ui/connection/connectionpanel.h"

class QLineEdit;
class QSpinBox;
class RemoteVelixSource;

// 远程 Velix：连接到另一台电脑上开启了「远程控制与 MCP 服务」的 Velix 实例，
// 在本机工作台实时查看远端通道波形和终端，并向远端设备转发指令。
class RemoteVelixPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit RemoteVelixPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("remoteVelix"); }
    QString title() const override { return tr("远程 Velix"); }
    DataSource *source() const override;
    RemoteVelixSource *remoteSource() const { return m_source; }
    void setEndpoint(const QString &url, const QString &authToken, int intervalMs = 80);
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    RemoteVelixSource *m_source;
    QLineEdit *m_url;
    QLineEdit *m_token;
    QSpinBox *m_interval;
};
