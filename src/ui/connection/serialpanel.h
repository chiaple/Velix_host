#pragma once

#include "comm/serialoptions.h"
#include "ui/connection/connectionpanel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class SerialSource;

// 串口：端口(可以手动输入虚拟串口路径)、刷新、波特率；下面直接是数据位、校验、停止位、流控和 DTR / RTS，
// 都在连接卡片里，不用再点 ⚙ 开一个窗口。数据位这些改了马上生效(连着也是)，DTR / RTS 点一下马上拉高 / 拉低
class SerialPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit SerialPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("serial"); }
    QString title() const override { return tr("串口"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    QString summary() const override;

    void refreshPorts();
    // 把系统里的串口按「USB 转串口在前」列进下拉框，previous 还在就选中它(Modbus RTU 也用)
    static QJsonArray availablePorts();
    static void fillPorts(QComboBox *box, const QString &previous);
    // 下拉框里选的串口名(列表里的用背后的端口名，手动输入的用输入的文字)
    static QString portOf(const QComboBox *box);

private:
    // 要连的串口名：选的是列表里的就用它背后的端口名；手动输入的(列表里没有，比如虚拟串口
    // /dev/ttys003)就用输入的文字
    QString selectedPort() const;
    void optionsEdited();   // 数据位、校验、停止位、流控改了：记下来，连着就当场生效
    void showOptions();     // 按 m_options 设下拉框(不当成用户改的)
    void refreshLines();    // DTR / RTS 勾选框跟着串口现在的状态走

    SerialSource *m_serial;
    SerialOptions m_options;  // 每次打开串口都用
    QComboBox *m_portBox;
    QPushButton *m_refreshButton;
    QComboBox *m_baudBox;
    QComboBox *m_dataBits;
    QComboBox *m_parity;
    QComboBox *m_stopBits;
    QComboBox *m_flow;
    QCheckBox *m_dtr;
    QCheckBox *m_rts;
    QPushButton *m_standard;  // 恢复 8N1
};
