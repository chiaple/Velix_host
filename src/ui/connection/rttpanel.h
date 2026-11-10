#pragma once

#include "comm/rttsource.h"
#include "ui/connection/connectionpanel.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

// J-Link RTT：芯片型号、SWD / JTAG、速度、读哪个缓冲区、控制块地址、J-Link 库在哪
class RttPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit RttPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("rtt"); }
    QString title() const override { return tr("J-Link RTT"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;

private:
    RttConfig config() const;
    void updateLibraryLabel();

    RttSource *m_source;
    QString m_libraryPath;  // 用户手动选的；空 = 自动找
    QLineEdit *m_device;
    QComboBox *m_interface;
    QSpinBox *m_speed;
    QSpinBox *m_upBuffer;
    QLineEdit *m_controlBlock;
    QLineEdit *m_serial;
    QLabel *m_library;
    QPushButton *m_chooseLibrary;
    QPushButton *m_autoLibrary;
};
