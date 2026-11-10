#pragma once

#include "ui/connection/connectionpanel.h"

class QLineEdit;
class QSpinBox;
class QToolButton;
class SshSource;

// SSH：地址、端口、用户名；登录方式(密钥 / 密码 / 指定私钥文件)在 ⚙ 里。需要 libssh，没装就不编这一项
class SshPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit SshPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("ssh"); }
    QString title() const override { return tr("SSH"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    enum class Auth { Auto, Password, KeyFile };  // 自动(ssh-agent、~/.ssh 里的私钥)、密码、指定私钥文件
    void openSettings();

    SshSource *m_source;
    QLineEdit *m_host;
    QSpinBox *m_port;
    QLineEdit *m_user;
    QToolButton *m_settingsButton;
    Auth m_auth = Auth::Auto;
    QString m_password;          // 只有勾了「记住密码」才存
    bool m_rememberPassword = false;
    QString m_keyFile;
};
