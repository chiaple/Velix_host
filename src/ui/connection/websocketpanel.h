#pragma once

#include "ui/connection/connectionpanel.h"

class QComboBox;
class QLineEdit;
class WebSocketSource;

// WebSocket：地址(ws:// 或 wss://)，发送用文本还是二进制。需要 Qt WebSockets 模块，没装就不编这一项
class WebSocketPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit WebSocketPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("websocket"); }
    QString title() const override { return tr("WebSocket"); }
    DataSource *source() const override;
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    WebSocketSource *m_source;
    QLineEdit *m_url;
    QComboBox *m_format;
};
