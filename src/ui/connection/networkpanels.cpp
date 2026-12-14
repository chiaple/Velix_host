#include "ui/connection/networkpanels.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QVBoxLayout>

#include "comm/tcpclientsource.h"
#include "comm/tcpserversource.h"
#include "comm/udpsource.h"

namespace {

// 端口输入框：1 ~ 65535，不要千位分隔符(8,080 看着别扭)
QSpinBox *portBox(int value, QWidget *parent)
{
    auto *box = new QSpinBox(parent);
    box->setRange(1, 65535);
    box->setValue(value);
    box->setGroupSeparatorShown(false);
    return box;
}

QHBoxLayout *panelLayout(QWidget *panel)
{
    auto *layout = new QHBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    return layout;
}

} // namespace

// ---------- TCP 客户端 ----------

TcpClientPanel::TcpClientPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new TcpClientSource(this))
    , m_host(new QLineEdit(QStringLiteral("192.168.4.1"), this))
    , m_port(portBox(8080, this))
{
    m_host->setPlaceholderText(tr("IP 地址或域名"));
    m_host->setMinimumWidth(150);
    m_host->setToolTip(tr("设备的 IP 地址，例如 ESP32 开热点时一般是 192.168.4.1"));
    auto *body = new QVBoxLayout(this);
    body->setContentsMargins(0, 0, 0, 0);
    auto *layout = new QHBoxLayout;
    layout->setSpacing(8);
    layout->addWidget(new QLabel(tr("地址"), this));
    layout->addWidget(m_host);
    layout->addWidget(new QLabel(tr("端口"), this));
    layout->addWidget(m_port);
    layout->addStretch();
    body->addLayout(layout);
    body->addLayout(staticQueryRow());
    auto clearQuery = [this] { m_staticQuery->setChecked(false); };
    connect(m_host, &QLineEdit::textChanged, this, clearQuery);
    connect(m_port, &QSpinBox::valueChanged, this, clearQuery);
}

DataSource *TcpClientPanel::source() const
{
    return m_source;
}

bool TcpClientPanel::open(QString *error)
{
    const QString host = m_host->text().trimmed();
    if (host.isEmpty()) {
        *error = tr("先填设备的地址");
        return false;
    }
    m_source->open(host, quint16(m_port->value()));  // 连上了会发 opened
    return true;
}

void TcpClientPanel::setConnected(bool connected)
{
    m_host->setEnabled(!connected);
    m_port->setEnabled(!connected);
    setQueryConnected(connected);
}

QJsonObject TcpClientPanel::saveSettings() const
{
    return {{"host", m_host->text()}, {"port", m_port->value()},
            {"queryStaticOnConnect", m_staticQuery->isChecked()}, {"staticQueryCommand", m_queryCommand->text()}};
}

void TcpClientPanel::loadSettings(const QJsonObject &settings)
{
    m_host->setText(settings.value("host").toString(m_host->text()));
    m_port->setValue(settings.value("port").toInt(m_port->value()));
    loadQuerySettings(settings, settings.value("host").toString() == m_host->text()
                                 && settings.value("port").toInt() == m_port->value());
}

// ---------- TCP 服务器 ----------

TcpServerPanel::TcpServerPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new TcpServerSource(this))
    , m_port(portBox(8080, this))
{
    m_port->setToolTip(tr("本机开这个端口，等设备连上来；设备那边填本机的 IP 和这个端口"));
    QHBoxLayout *layout = panelLayout(this);
    layout->addWidget(new QLabel(tr("监听端口"), this));
    layout->addWidget(m_port);
    layout->addStretch();
}

DataSource *TcpServerPanel::source() const
{
    return m_source;
}

bool TcpServerPanel::open(QString *)
{
    return m_source->open(quint16(m_port->value()));  // 开不了时 TcpServerSource 自己报原因
}

void TcpServerPanel::setConnected(bool connected)
{
    m_port->setEnabled(!connected);
}

QJsonObject TcpServerPanel::saveSettings() const
{
    return {{"port", m_port->value()}};
}

void TcpServerPanel::loadSettings(const QJsonObject &settings)
{
    m_port->setValue(settings.value("port").toInt(m_port->value()));
}

// ---------- UDP ----------

UdpPanel::UdpPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new UdpSource(this))
    , m_localPort(portBox(9000, this))
    , m_remoteHost(new QLineEdit(this))
    , m_remotePort(portBox(9001, this))
{
    m_remoteHost->setPlaceholderText(tr("不填：回给最后发来的"));
    m_remoteHost->setMinimumWidth(150);
    m_remoteHost->setToolTip(tr("发出去的数据发给谁。不填的话，发给最后一个发数据过来的设备"));
    QHBoxLayout *layout = panelLayout(this);
    layout->addWidget(new QLabel(tr("本地端口"), this));
    layout->addWidget(m_localPort);
    layout->addWidget(new QLabel(tr("对方"), this));
    layout->addWidget(m_remoteHost);
    layout->addWidget(m_remotePort);
    layout->addStretch();
}

DataSource *UdpPanel::source() const
{
    return m_source;
}

bool UdpPanel::open(QString *)
{
    return m_source->open(quint16(m_localPort->value()), m_remoteHost->text(), quint16(m_remotePort->value()));
}

void UdpPanel::setConnected(bool connected)
{
    m_localPort->setEnabled(!connected);
    m_remoteHost->setEnabled(!connected);
    m_remotePort->setEnabled(!connected);
}

QJsonObject UdpPanel::saveSettings() const
{
    return {{"localPort", m_localPort->value()}, {"remoteHost", m_remoteHost->text()}, {"remotePort", m_remotePort->value()}};
}

void UdpPanel::loadSettings(const QJsonObject &settings)
{
    m_localPort->setValue(settings.value("localPort").toInt(m_localPort->value()));
    m_remoteHost->setText(settings.value("remoteHost").toString(m_remoteHost->text()));
    m_remotePort->setValue(settings.value("remotePort").toInt(m_remotePort->value()));
}

QString TcpClientPanel::brief() const
{
    return QStringLiteral("%1:%2").arg(m_host->text().trimmed()).arg(m_port->value());
}

QString TcpServerPanel::brief() const
{
    return tr("监听 %1").arg(m_port->value());
}

QString UdpPanel::brief() const
{
    return tr("本地 %1 → %2:%3").arg(m_localPort->value()).arg(m_remoteHost->text().trimmed()).arg(m_remotePort->value());
}
