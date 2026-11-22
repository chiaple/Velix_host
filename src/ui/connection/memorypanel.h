#pragma once

#include "comm/memorysource.h"
#include "ui/connection/connectionpanel.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

// 调试器变量(J-Link)：芯片型号、接口、速度、ELF 文件、要看的变量、采样间隔
class MemoryPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit MemoryPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("memory"); }
    QString title() const override { return tr("调试器变量(J-Link)"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    // 换了变量就是换了一套通道：连上时把上次的清掉
    QString channelLayout() const override;

private:
    MemoryConfig config() const;
    void editVariables();
    void updateLabels();

    MemorySource *m_source;
    QString m_libraryPath;
    QString m_elfPath;
    QList<MemoryVariable> m_variables;
    QLineEdit *m_device;
    QComboBox *m_interface;
    QSpinBox *m_speed;
    QLineEdit *m_serial;
    QSpinBox *m_interval;
    QLabel *m_summary;
    QPushButton *m_editVariables;
    QPushButton *m_chooseElf;
    QLabel *m_library;
    QPushButton *m_chooseLibrary;
    QPushButton *m_autoLibrary;
};
