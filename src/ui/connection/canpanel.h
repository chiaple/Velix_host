#pragma once

#include "comm/slcansource.h"
#include "ui/connection/connectionpanel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

// CAN(SLCAN 串口适配器)：串口、CAN 波特率、只听、.dbc 文件
class CanPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit CanPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("can"); }
    QString title() const override { return tr("CAN(SLCAN 适配器)"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    // 换了 .dbc 就是换了一套通道：连上时把上次的清掉
    QString channelLayout() const override;

private:
    SlcanSource::Config config() const;
    void updateDbcLabel();

    SlcanSource *m_source;
    QString m_dbcPath;
    QComboBox *m_port;
    QPushButton *m_refresh;
    QComboBox *m_serialBaud;
    QComboBox *m_bitrate;
    QCheckBox *m_listenOnly;
    QCheckBox *m_showFrames;
    QComboBox *m_layer;
    QLabel *m_dbc;
    QPushButton *m_chooseDbc;
    QPushButton *m_clearDbc;
};
