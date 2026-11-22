#pragma once

#include "comm/canbussource.h"
#include "ui/connection/connectionpanel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

// CAN 卡(Qt SerialBus)：驱动、通道、波特率、CAN FD、只听、.dbc、上层协议解读
class CanBusPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit CanBusPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("canbus"); }
    QString title() const override { return tr("CAN 卡(PCAN / Vector / SocketCAN…)"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    QString channelLayout() const override { return m_dbcPath; }

private:
    CanBusSource::Config config() const;
    void refreshInterfaces(const QString &keep);
    void updateDbcLabel();

    CanBusSource *m_source;
    QString m_dbcPath;
    QComboBox *m_plugin;
    QComboBox *m_interface;
    QPushButton *m_refresh;
    QComboBox *m_bitrate;
    QCheckBox *m_canFd;
    QComboBox *m_dataBitrate;
    QCheckBox *m_listenOnly;
    QCheckBox *m_showFrames;
    QComboBox *m_layer;
    QLabel *m_dbc;
    QPushButton *m_chooseDbc;
    QPushButton *m_clearDbc;
};
