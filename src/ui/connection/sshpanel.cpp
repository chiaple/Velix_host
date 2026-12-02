#include "ui/connection/sshpanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QToolButton>

#include "comm/sshsource.h"
#include "ui/helptext.h"
#include "ui/theme.h"

SshPanel::SshPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new SshSource(this))
    , m_host(new QLineEdit(this))
    , m_port(new QSpinBox(this))
    , m_user(new QLineEdit(QStringLiteral("root"), this))
    , m_settingsButton(new QToolButton(this))
{
    m_host->setPlaceholderText(tr("地址，例如 raspberrypi.local"));
    m_host->setMinimumWidth(170);
    m_port->setRange(1, 65535);
    m_port->setValue(22);
    m_port->setGroupSeparatorShown(false);
    m_user->setPlaceholderText(tr("用户名"));
    m_user->setMaximumWidth(110);
    m_settingsButton->setObjectName(QStringLiteral("settingsButton"));
    Theme::setButtonIcon(m_settingsButton, QStringLiteral("settings"), QStringLiteral("iconText"), 15);
    m_settingsButton->setToolTip(tr("登录方式：密钥、密码或者指定私钥文件"));

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_user);
    layout->addWidget(new QLabel(QStringLiteral("@"), this));
    layout->addWidget(m_host);
    layout->addWidget(m_port);
    layout->addWidget(m_settingsButton);
    layout->addStretch();

    connect(m_settingsButton, &QToolButton::clicked, this, &SshPanel::openSettings);
}

DataSource *SshPanel::source() const
{
    return m_source;
}

bool SshPanel::open(QString *error)
{
    SshSource::Options options;
    options.host = m_host->text().trimmed();
    options.port = quint16(m_port->value());
    options.user = m_user->text().trimmed();
    if (options.host.isEmpty() || options.user.isEmpty()) {
        *error = tr("先填用户名和地址");
        return false;
    }
    switch (m_auth) {
    case Auth::Auto:
        break;  // 让 libssh 自己试 ssh-agent 和 ~/.ssh 里默认的私钥
    case Auth::KeyFile:
        options.keyFile = m_keyFile;
        if (m_keyFile.isEmpty()) {
            *error = tr("登录方式为私钥文件，但尚未选择文件(单击 ⚙)");
            return false;
        }
        break;
    case Auth::Password:
        options.password = m_password;
        if (options.password.isEmpty()) {
            // 没记住密码：每次连接时问一次。QLineEdit::Password 让输入的字显示成圆点
            bool ok = false;
            options.password = QInputDialog::getText(this, tr("SSH 密码"), tr("%1@%2 的密码：").arg(options.user, options.host),
                                                     QLineEdit::Password, QString(), &ok);
            if (!ok)
                return false;  // 取消了，不算错
        }
        break;
    }
    m_source->open(options);  // 在后台线程连接、登录，成功了发 opened
    return true;
}

void SshPanel::setConnected(bool connected)
{
    m_host->setEnabled(!connected);
    m_port->setEnabled(!connected);
    m_user->setEnabled(!connected);
    m_settingsButton->setEnabled(!connected);
}

void SshPanel::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("SSH 登录方式"));

    auto *auth = new QComboBox(&dialog);
    auth->addItem(tr("密钥"), int(Auth::Auto));
    auth->addItem(tr("密码"), int(Auth::Password));
    auth->addItem(tr("指定私钥文件"), int(Auth::KeyFile));
    auth->setToolTip(tr("密钥方式会自动尝试 ssh-agent 或 ~/.ssh 下的私钥"));
    auth->setCurrentIndex(auth->findData(int(m_auth)));

    auto *password = new QLineEdit(m_password, &dialog);
    password->setEchoMode(QLineEdit::Password);
    auto *remember = new QCheckBox(tr("记住密码"), &dialog);
    remember->setToolTip(tr("保存于本机设置；未勾选时每次连接询问"));
    remember->setChecked(m_rememberPassword);

    auto *keyFile = new QLineEdit(m_keyFile, &dialog);
    keyFile->setPlaceholderText(QDir::homePath() + QStringLiteral("/.ssh/id_ed25519"));
    auto *browse = new QPushButton(tr("选择…"), &dialog);
    auto *keyRow = new QHBoxLayout;
    keyRow->addWidget(keyFile, 1);
    keyRow->addWidget(browse);
    connect(browse, &QPushButton::clicked, &dialog, [&dialog, keyFile] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("选择私钥文件"), QDir::homePath() + QStringLiteral("/.ssh"));
        if (!path.isEmpty())
            keyFile->setText(path);
    });

    auto *note = new QLabel(tr("第一次连一台机器会记下它的指纹(跟 ssh 命令共用 ~/.ssh/known_hosts)，以后指纹变了会拒绝连接"),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("登录方式"), auth);
    form->addRow(tr("密码"), password);
    form->addRow(QString(), remember);
    form->addRow(tr("私钥文件"), keyRow);
    form->addRow(note);
    form->addRow(buttons);

    // 只显示跟选的登录方式有关的那几行
    // 私钥文件那一行是一个布局(输入框 + 按钮)，按行号(第 3 行)来藏
    auto updateRows = [form, auth, password, remember] {
        const Auth mode = Auth(auth->currentData().toInt());
        form->setRowVisible(password, mode == Auth::Password);
        form->setRowVisible(remember, mode == Auth::Password);
        form->setRowVisible(3, mode == Auth::KeyFile);
    };
    connect(auth, &QComboBox::currentIndexChanged, &dialog, updateRows);
    updateRows();

    if (dialog.exec() != QDialog::Accepted)
        return;
    m_auth = Auth(auth->currentData().toInt());
    m_rememberPassword = remember->isChecked();
    m_password = m_rememberPassword ? password->text() : QString();
    m_keyFile = keyFile->text().trimmed();
}

QJsonObject SshPanel::saveSettings() const
{
    QJsonObject json{{"host", m_host->text()}, {"port", m_port->value()}, {"user", m_user->text()},
                     {"auth", int(m_auth)},    {"keyFile", m_keyFile},   {"rememberPassword", m_rememberPassword}};
    if (m_rememberPassword)
        json.insert("password", m_password);  // 导出配置时会跟着导出，分享前留意
    return json;
}

void SshPanel::loadSettings(const QJsonObject &settings)
{
    m_host->setText(settings.value("host").toString());
    m_port->setValue(settings.value("port").toInt(22));
    m_user->setText(settings.value("user").toString(m_user->text()));
    m_auth = Auth(qBound(0, settings.value("auth").toInt(), 2));
    m_keyFile = settings.value("keyFile").toString();
    m_rememberPassword = settings.value("rememberPassword").toBool();
    m_password = m_rememberPassword ? settings.value("password").toString() : QString();
}

QString SshPanel::brief() const
{
    const QString user = m_user->text().trimmed();
    const QString host = m_host->text().trimmed();
    return user.isEmpty() ? host : QStringLiteral("%1@%2").arg(user, host);
}
