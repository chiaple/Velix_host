#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include "ui/connection/connectionpanel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class RemoteVelixSource;

// 远程 Velix：连接到另一台电脑上开启了「远程控制与 MCP 服务」的 Velix 实例，
// 在本机工作台实时查看远端通道波形和终端、向远端设备转发指令，
// 并在远端允许写入时直接查看和操控远端电脑如何连接下位机。
class RemoteVelixPanel : public ConnectionPanel
{
    Q_OBJECT

public:
    explicit RemoteVelixPanel(QWidget *parent = nullptr);

    QString key() const override { return QStringLiteral("remoteVelix"); }
    QString title() const override { return tr("远程 Velix"); }
    DataSource *source() const override;
    RemoteVelixSource *remoteSource() const { return m_source; }
    void setEndpoint(const QString &url, const QString &authToken, int intervalMs = 80);
    bool open(QString *error) override;
    void setConnected(bool connected) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    QString brief() const override;
    QString summary() const override;

signals:
    void layoutSizeChanged();
    void editRegistersRequested(bool remote);
    void localPresetSelected(int index);
    void localPresetActionRequested(int action);

public:
    void setRemoteGroup(bool remote);
    void setLocalModbusPresets(const QStringList &names, int activeIndex);
    bool remoteModbusActive() const {
        return m_remoteConnection.value("currentKind").toString() == "modbus"
            && m_remoteConnection.value("status").toString() == "connected";
    }
    QJsonObject remoteModbusSettings() const { return m_remotePanelSettings.value("modbus").toObject(); }
    void saveRemotePoints(const QJsonArray &points, const QJsonObject &original, int generation);
    int registerGeneration() const { return m_registerGeneration; }

private:
    void buildRemoteDeviceSection();
    void handleSnapshot(const QJsonObject &snapshot);
    void clearRemoteDeviceState();
    void selectRemoteParamPage(const QString &kind);
    void loadRemoteKindParams(const QString &kind, const QJsonObject &settings);
    QJsonObject collectRemoteKindParams(const QString &kind) const;
    void updateRemoteModbusModeUi();
    void fillRemoteSerialPorts(const QJsonArray &ports, const QString &preferred);
    void refreshRemoteControls();
    void syncRegisterPresetBox();
    void saveRemoteModbusPresets(const QJsonArray &presets, int activeIndex, const QJsonArray &activePoints);
    void submitRemoteConnectionToggle();
    void submitRemoteSerialOptions();
    void submitRemoteProtocol();

    RemoteVelixSource *m_source;
    QLineEdit *m_url;
    QLineEdit *m_token;
    int m_intervalMs = 100;

    // 远端设备连接控制区（连上远端 Velix 后展开，网页镜像模式不显示以免与顶栏重复）
    QWidget *m_remoteGroup = nullptr;
    QLabel *m_remoteStatusLabel = nullptr;
    QPushButton *m_remoteConnectButton = nullptr;
    QComboBox *m_remoteKindBox = nullptr;
    QComboBox *m_remoteProtocolBox = nullptr;
    QStackedWidget *m_remoteParamStack = nullptr;

    // 各连接方式的常用参数子页
    QWidget *m_serialPage = nullptr;
    QComboBox *m_remoteSerialPort = nullptr;
    QComboBox *m_remoteSerialBaud = nullptr;
    QComboBox *m_remoteSerialDataBits = nullptr;
    QComboBox *m_remoteSerialParity = nullptr;
    QComboBox *m_remoteSerialStopBits = nullptr;
    QComboBox *m_remoteSerialFlow = nullptr;

    QWidget *m_tcpClientPage = nullptr;
    QLineEdit *m_remoteTcpHost = nullptr;
    QSpinBox *m_remoteTcpPort = nullptr;

    QWidget *m_tcpServerPage = nullptr;
    QSpinBox *m_remoteTcpServerPort = nullptr;

    QWidget *m_udpPage = nullptr;
    QSpinBox *m_remoteUdpLocalPort = nullptr;
    QLineEdit *m_remoteUdpHost = nullptr;
    QSpinBox *m_remoteUdpPort = nullptr;

    QWidget *m_wsPage = nullptr;
    QLineEdit *m_remoteWsUrl = nullptr;
    QComboBox *m_remoteWsFormat = nullptr;

    QWidget *m_mqttPage = nullptr;
    QLineEdit *m_remoteMqttHost = nullptr;
    QSpinBox *m_remoteMqttPort = nullptr;
    QLineEdit *m_remoteMqttSub = nullptr;
    QLineEdit *m_remoteMqttPub = nullptr;

    QWidget *m_modbusPage = nullptr;
    QComboBox *m_remoteModbusMode = nullptr;
    QWidget *m_remoteModbusRtuBox = nullptr;
    QComboBox *m_remoteModbusPort = nullptr;
    QComboBox *m_remoteModbusBaud = nullptr;
    QComboBox *m_remoteModbusParity = nullptr;
    QComboBox *m_remoteModbusStopBits = nullptr;
    QWidget *m_remoteModbusTcpBox = nullptr;
    QLineEdit *m_remoteModbusHost = nullptr;
    QSpinBox *m_remoteModbusTcpPort = nullptr;
    QSpinBox *m_remoteModbusSlave = nullptr;
    QSpinBox *m_remoteModbusInterval = nullptr;
    QComboBox *m_registerPresetBox = nullptr;
    QPushButton *m_registerButton = nullptr;
    QStringList m_localPresetNames;
    int m_localPresetActive = 0;
    bool m_remoteGroupSelected = false;
    int m_registerGeneration = 0;
    QSpinBox *m_remoteModbusTimeout = nullptr;
    QComboBox *m_remoteModbusBase = nullptr;

    QWidget *m_sshPage = nullptr;
    QLineEdit *m_remoteSshHost = nullptr;
    QSpinBox *m_remoteSshPort = nullptr;
    QLineEdit *m_remoteSshUser = nullptr;

    QWidget *m_canPage = nullptr;
    QComboBox *m_remoteCanPort = nullptr;
    QComboBox *m_remoteCanSerialBaud = nullptr;
    QComboBox *m_remoteCanBitrate = nullptr;
    QCheckBox *m_remoteCanListenOnly = nullptr;
    QCheckBox *m_remoteCanShowFrames = nullptr;

    QWidget *m_canBusPage = nullptr;
    QLineEdit *m_remoteCanBusPlugin = nullptr;
    QLineEdit *m_remoteCanBusInterface = nullptr;
    QComboBox *m_remoteCanBusBitrate = nullptr;
    QCheckBox *m_remoteCanBusFd = nullptr;
    QComboBox *m_remoteCanBusDataBitrate = nullptr;
    QCheckBox *m_remoteCanBusListenOnly = nullptr;
    QCheckBox *m_remoteCanBusShowFrames = nullptr;

    QWidget *m_rttPage = nullptr;
    QLineEdit *m_remoteRttDevice = nullptr;
    QComboBox *m_remoteRttInterface = nullptr;
    QSpinBox *m_remoteRttSpeed = nullptr;
    QLineEdit *m_remoteRttSerial = nullptr;
    QLineEdit *m_remoteRttControlBlock = nullptr;
    QSpinBox *m_remoteRttUpBuffer = nullptr;

    QWidget *m_memoryPage = nullptr;
    QLineEdit *m_remoteMemDevice = nullptr;
    QComboBox *m_remoteMemInterface = nullptr;
    QSpinBox *m_remoteMemSpeed = nullptr;
    QLineEdit *m_remoteMemSerial = nullptr;
    QSpinBox *m_remoteMemInterval = nullptr;

    QWidget *m_simulatedPage = nullptr;
    QCheckBox *m_remoteSimPerf = nullptr;
    QSpinBox *m_remoteSimRate = nullptr;
    QSpinBox *m_remoteSimChannels = nullptr;
    QCheckBox *m_remoteSimArray = nullptr;
    QCheckBox *m_remoteSimImage = nullptr;
    QCheckBox *m_remoteSimFreq = nullptr;

    QWidget *m_fallbackPage = nullptr;
    QLabel *m_remoteFallbackLabel = nullptr;

    QJsonObject m_remoteConnection;
    QJsonObject m_remoteProtocol;
    QJsonObject m_remotePanelSettings;
    QJsonArray m_remoteSerialPorts;
    bool m_remoteWritable = false;
    bool m_remotePending = false;
    bool m_remoteDirty = false;
    bool m_syncingRemote = false;
};
