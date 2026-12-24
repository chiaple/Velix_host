#pragma once

#include "comm/modbussource.h"
#include "ui/connection/connectionpanel.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;

// Modbus 主站：连接卡片里选 RTU(串口)或 TCP、站号、轮询间隔，「寄存器…」里列要读的点
class ModbusPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit ModbusPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("modbus"); }
    QString title() const override { return tr("Modbus"); }
    DataSource *source() const override;

    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    const QList<Modbus::Point> &points() const { return m_points; }  // 「寄存器…」里列的点
    static bool editPointTable(QWidget *parent, QList<Modbus::Point> &points, int base, const QString &title);
    void setPoints(const QList<Modbus::Point> &points);
    struct PointPreset
    {
        QString name;
        QList<Modbus::Point> points;
    };
    QStringList presetNames() const;
    int activePresetIndex() const { return m_activePreset; }
    void selectPreset(int index);
    void runPresetAction(int action);
    void addPreset(const QString &name, const QList<Modbus::Point> &points);
    void renamePreset(int index, const QString &name);
    void removePreset(int index);
    int addressBase() const;
    void setAddressBase(int base);
    QStringList generatedNames() const;
    QHash<QString, QString> addressLabels() const;
    QString channelLayout() const override;
    QStringList channelAddresses() const override;  // 每个点的地址，按 Modscan 的写法(45404)  // 寄存器表：点改了，通道就跟上次不一样

signals:
    void pointsEdited();
    void presetsChanged();
    void addressBaseChanged(int from, int to);

private:
    ModbusConfig config() const;  // 按面板上填的拼出来
    void editPoints();            // 「寄存器…」
    void updatePointsLabel();
    void updateMode();
    void syncPresetBox();

    ModbusSource *m_source;
    QList<Modbus::Point> m_points;
    QList<PointPreset> m_presets;
    int m_activePreset = 0;
    QComboBox *m_presetBox = nullptr;
    QComboBox *m_mode;
    QStackedWidget *m_transport;  // RTU：串口参数；TCP：地址、端口
    QComboBox *m_port;
    QPushButton *m_refresh;
    QComboBox *m_baud;
    QComboBox *m_parity;
    QComboBox *m_stopBits;
    QLineEdit *m_host;
    QSpinBox *m_tcpPort;
    QSpinBox *m_slave;
    QComboBox *m_base;
    QSpinBox *m_interval;
    QSpinBox *m_timeout;
    QPushButton *m_pointsButton;
    QLabel *m_pointsLabel;
};
