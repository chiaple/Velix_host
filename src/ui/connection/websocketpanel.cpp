#include "ui/connection/websocketpanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QUrl>

#include "comm/websocketsource.h"

WebSocketPanel::WebSocketPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new WebSocketSource(this))
    , m_url(new QLineEdit(QStringLiteral("ws://192.168.4.1:81/"), this))
    , m_format(new QComboBox(this))
{
    m_url->setMinimumWidth(220);
    m_url->setToolTip(tr("ws:// 或者 wss://(加密)开头的地址"));
    m_format->addItem(tr("文本帧"), true);
    m_format->addItem(tr("二进制帧"), false);
    m_format->setToolTip(tr("发出去的消息用文本帧还是二进制帧，看设备那边怎么收"));

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(new QLabel(tr("地址"), this));
    layout->addWidget(m_url);
    layout->addWidget(m_format);
    layout->addStretch();
}

DataSource *WebSocketPanel::source() const
{
    return m_source;
}

bool WebSocketPanel::open(QString *error)
{
    const QUrl url(m_url->text().trimmed());
    if (!url.isValid() || (url.scheme() != QLatin1String("ws") && url.scheme() != QLatin1String("wss"))) {
        *error = tr("地址要以 ws:// 或 wss:// 开头");
        return false;
    }
    m_source->open(url.toString(), m_format->currentData().toBool());
    return true;
}

void WebSocketPanel::setConnected(bool connected)
{
    m_url->setEnabled(!connected);
    m_format->setEnabled(!connected);
}

QJsonObject WebSocketPanel::saveSettings() const
{
    return {{"url", m_url->text()}, {"sendAsText", m_format->currentData().toBool()}};
}

void WebSocketPanel::loadSettings(const QJsonObject &settings)
{
    m_url->setText(settings.value("url").toString(m_url->text()));
    m_format->setCurrentIndex(settings.value("sendAsText").toBool(true) ? 0 : 1);
}

QString WebSocketPanel::brief() const
{
    return m_url->text().trimmed();
}
