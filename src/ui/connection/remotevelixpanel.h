#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include "ui/connection/connectionpanel.h"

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

private:
    void buildRemoteDeviceSection();
    void handleSnapshot(const QJsonObject &snapshot);
    void clearRemoteDeviceState();
    void selectRemoteParamPage(const QString &kind);
    void loadRemoteKindParams(const QString &kind, const QJsonObject &settings);
    QJsonObject collectRemoteKindParams(const QString &kind) const;
    QString selectedRemoteSerialPort() const;
    void fillRemoteSerialPorts(const QJsonArray &ports, const QString &preferred);
    void refreshRemoteControls();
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
