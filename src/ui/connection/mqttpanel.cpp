#include "ui/connection/mqttpanel.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSpinBox>
#include <QToolButton>

#include "comm/mqttsource.h"
#include "ui/theme.h"
#include "ui/helptext.h"

MqttPanel::MqttPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new MqttSource(this))
    , m_host(new QLineEdit(QStringLiteral("broker.emqx.io"), this))
    , m_port(new QSpinBox(this))
    , m_subscribe(new QLineEdit(this))
    , m_publish(new QLineEdit(this))
    , m_settingsButton(new QToolButton(this))
    // 客户端 ID 同一个服务器上不能重复，默认带一串随机数
    , m_clientId(QStringLiteral("velix-%1").arg(QRandomGenerator::global()->bounded(100000, 999999)))
{
    m_host->setMinimumWidth(140);
    m_host->setToolTip(tr("MQTT 服务器地址(mosquitto、EMQX……)"));
    m_port->setRange(1, 65535);
    m_port->setValue(1883);
    m_port->setGroupSeparatorShown(false);
    m_subscribe->setPlaceholderText(tr("收：设备发到的主题"));
    m_subscribe->setToolTip(tr("订阅此主题后，设备发布到该主题的消息将显示出来。可使用通配符，例如 velix/#"));
    m_publish->setPlaceholderText(tr("发：设备订阅的主题"));
    m_publish->setToolTip(tr("终端、指令、按钮发的东西发到这个主题"));
    m_settingsButton->setObjectName(QStringLiteral("settingsButton"));
    Theme::setButtonIcon(m_settingsButton, QStringLiteral("settings"), QStringLiteral("iconText"), 15);
    m_settingsButton->setToolTip(tr("客户端 ID、用户名、密码、保活时间"));

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_host);
    layout->addWidget(m_port);
    layout->addWidget(m_subscribe);
    layout->addWidget(m_publish);
    layout->addWidget(m_settingsButton);
    layout->addStretch();

    connect(m_settingsButton, &QToolButton::clicked, this, &MqttPanel::openSettings);
}

DataSource *MqttPanel::source() const
{
    return m_source;
}

bool MqttPanel::open(QString *error)
{
    if (m_host->text().trimmed().isEmpty()) {
        *error = tr("先填 MQTT 服务器地址");
        return false;
    }
    MqttSource::Options options;
    options.host = m_host->text().trimmed();
    options.port = quint16(m_port->value());
    options.connect.clientId = m_clientId;
    options.connect.username = m_username;
    options.connect.password = m_password;
    options.connect.keepAliveSeconds = quint16(m_keepAlive);
    options.subscribeTopic = m_subscribe->text().trimmed();
    options.publishTopic = m_publish->text().trimmed();
    options.appendNewline = m_appendNewline;
    m_source->open(options);  // 服务器回了"连接成功"才算打开
    return true;
}

void MqttPanel::setConnected(bool connected)
{
    for (QWidget *widget : {static_cast<QWidget *>(m_host), static_cast<QWidget *>(m_port),
                            static_cast<QWidget *>(m_subscribe), static_cast<QWidget *>(m_publish),
                            static_cast<QWidget *>(m_settingsButton)})
        widget->setEnabled(!connected);
}

void MqttPanel::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("MQTT 设置"));
    auto *clientId = new QLineEdit(m_clientId, &dialog);
    auto *username = new QLineEdit(m_username, &dialog);
    auto *password = new QLineEdit(m_password, &dialog);
    password->setEchoMode(QLineEdit::Password);  // 输入时显示成圆点
    auto *keepAlive = new QSpinBox(&dialog);
    keepAlive->setRange(5, 3600);
    keepAlive->setValue(m_keepAlive);
    keepAlive->setSuffix(tr(" 秒"));
    auto *newline = new QCheckBox(tr("消息末尾无换行时自动补换行"), &dialog);
    newline->setChecked(m_appendNewline);
    auto *note = new QLabel(tr("设备发的是 JustFloat 这类二进制波形时，把补换行去掉"), &dialog);
    note->setProperty("role", "note");
    HelpText::attach(note);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("客户端 ID"), clientId);
    form->addRow(tr("用户名"), username);
    form->addRow(tr("密码"), password);
    form->addRow(tr("保活"), keepAlive);
    form->addRow(newline);
    form->addRow(note);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    m_clientId = clientId->text().trimmed().isEmpty() ? m_clientId : clientId->text().trimmed();
    m_username = username->text();
    m_password = password->text();
    m_keepAlive = keepAlive->value();
    m_appendNewline = newline->isChecked();
}

QJsonObject MqttPanel::saveSettings() const
{
    // 密码也存：这是本机的设置文件，跟浏览器记住密码一样。导出配置时会跟着导出，分享前留意
    return {{"host", m_host->text()},          {"port", m_port->value()},         {"subscribe", m_subscribe->text()},
            {"publish", m_publish->text()},    {"clientId", m_clientId},          {"username", m_username},
            {"password", m_password},          {"keepAlive", m_keepAlive},        {"appendNewline", m_appendNewline}};
}

void MqttPanel::loadSettings(const QJsonObject &settings)
{
    m_host->setText(settings.value("host").toString(m_host->text()));
    m_port->setValue(settings.value("port").toInt(m_port->value()));
    m_subscribe->setText(settings.value("subscribe").toString());
    m_publish->setText(settings.value("publish").toString());
    m_clientId = settings.value("clientId").toString(m_clientId);
    m_username = settings.value("username").toString();
    m_password = settings.value("password").toString();
    m_keepAlive = settings.value("keepAlive").toInt(m_keepAlive);
    m_appendNewline = settings.value("appendNewline").toBool(true);
}

QString MqttPanel::brief() const
{
    return QStringLiteral("%1:%2").arg(m_host->text().trimmed()).arg(m_port->value());
}
