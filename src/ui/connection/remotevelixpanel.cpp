#include "ui/connection/remotevelixpanel.h"

#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

#include "comm/remotevelixsource.h"

RemoteVelixPanel::RemoteVelixPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new RemoteVelixSource(this))
    , m_url(new QLineEdit(QStringLiteral("http://192.168.1.100:27410"), this))
    , m_token(new QLineEdit(this))
    , m_interval(new QSpinBox(this))
{
    m_url->setMinimumWidth(220);
    m_url->setPlaceholderText(QStringLiteral("http://192.168.1.100:27410"));
    m_url->setToolTip(tr("远端 Velix 开启「远程控制与 MCP 服务」后的地址"));

    m_token->setEchoMode(QLineEdit::Password);
    m_token->setPlaceholderText(tr("远端访问令牌（仅本机可留空）"));
    m_token->setToolTip(tr("与远端 Velix「设置 → AI 助手」里设置的访问令牌一致"));

    m_interval->setRange(30, 5000);
    m_interval->setSingleStep(50);
    m_interval->setValue(100);
    m_interval->setSuffix(tr(" ms"));
    m_interval->setToolTip(tr("从远端拉取实时通道与终端日志的间隔"));

    auto *layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setHorizontalSpacing(8);
    layout->setVerticalSpacing(8);
    layout->addWidget(new QLabel(tr("远端地址"), this), 0, 0);
    layout->addWidget(m_url, 0, 1, 1, 3);
    layout->addWidget(new QLabel(tr("访问令牌"), this), 1, 0);
    layout->addWidget(m_token, 1, 1);
    layout->addWidget(new QLabel(tr("拉取间隔"), this), 1, 2);
    layout->addWidget(m_interval, 1, 3);
    layout->setColumnStretch(1, 1);
}

DataSource *RemoteVelixPanel::source() const
{
    return m_source;
}

void RemoteVelixPanel::setEndpoint(const QString &url, const QString &authToken, int intervalMs)
{
    m_url->setText(url.trimmed());
    m_token->setText(authToken.trimmed());
    m_interval->setValue(qBound(30, intervalMs, 5000));
}

bool RemoteVelixPanel::open(QString *error)
{
    return m_source->open(m_url->text(), m_token->text(), m_interval->value(), error);
}

void RemoteVelixPanel::setConnected(bool connected)
{
    m_url->setEnabled(!connected);
    m_token->setEnabled(!connected);
    m_interval->setEnabled(!connected);
}

QJsonObject RemoteVelixPanel::saveSettings() const
{
    // 令牌不写入明文布局/导出，仅保留地址与间隔
    return {
        {QStringLiteral("url"), m_url->text().trimmed()},
        {QStringLiteral("intervalMs"), m_interval->value()},
    };
}

void RemoteVelixPanel::loadSettings(const QJsonObject &settings)
{
    m_url->setText(settings.value(QStringLiteral("url")).toString(m_url->text()));
    m_interval->setValue(qBound(30, settings.value(QStringLiteral("intervalMs")).toInt(100), 5000));
}

QString RemoteVelixPanel::brief() const
{
    const QUrl url = RemoteVelixSource::normalizeBaseUrl(m_url->text());
    if (!url.isValid())
        return m_url->text().trimmed();
    return url.port() > 0 ? QStringLiteral("%1:%2").arg(url.host()).arg(url.port()) : url.host();
}
