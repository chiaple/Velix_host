#pragma once

#include "ui/connection/connectionpanel.h"

class QLineEdit;
class QSpinBox;
class QToolButton;
class MqttSource;

// MQTT：服务器、端口、订阅主题(收)、发布主题(发)；客户端 ID、用户名密码、保活这些不常改的放在 ⚙ 里
class MqttPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit MqttPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("mqtt"); }
    QString title() const override { return tr("MQTT"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    void openSettings();

    MqttSource *m_source;
    QLineEdit *m_host;
    QSpinBox *m_port;
    QLineEdit *m_subscribe;
    QLineEdit *m_publish;
    QToolButton *m_settingsButton;
    // ⚙ 里的
    QString m_clientId;
    QString m_username;
    QString m_password;
    int m_keepAlive = 60;
    bool m_appendNewline = true;
};
