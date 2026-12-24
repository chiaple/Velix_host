#include "ui/connection/remotevelixpanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include "comm/modbus.h"
#include "comm/remotevelixsource.h"
#include "ui/theme.h"

namespace {

void selectByData(QComboBox *box, const QVariant &value, int fallbackIndex = 0)
{
    const int idx = box->findData(value);
    box->setCurrentIndex(idx >= 0 ? idx : fallbackIndex);
}

QJsonObject diffObject(const QJsonObject &current, const QJsonObject &baseline)
{
    QJsonObject patch;
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        if (it.value() != baseline.value(it.key()))
            patch.insert(it.key(), it.value());
    }
    return patch;
}

QString selectedPortOf(const QComboBox *box)
{
    const int idx = box->findText(box->currentText());
    return idx >= 0 ? box->itemData(idx).toString() : box->currentText().trimmed();
}

void fillPortCombo(QComboBox *box, const QJsonArray &ports, const QString &preferred)
{
    const QSignalBlocker blocker(box);
    box->clear();
    for (const QJsonValue &v : ports) {
        const QJsonObject p = v.toObject();
        box->addItem(p.value(QStringLiteral("label")).toString(),
                     p.value(QStringLiteral("port")).toString());
    }
    const int idx = box->findData(preferred);
    if (idx >= 0)
        box->setCurrentIndex(idx);
    else if (!preferred.isEmpty())
        box->setEditText(preferred);
    else if (box->count() > 0)
        box->setCurrentIndex(0);
}

void populateCanBitrates(QComboBox *box, int fallback = 500)
{
    for (int kbps : {10, 20, 50, 100, 125, 250, 500, 800, 1000})
        box->addItem(QStringLiteral("%1 kbps").arg(kbps), kbps);
    selectByData(box, fallback);
}

} // namespace

RemoteVelixPanel::RemoteVelixPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new RemoteVelixSource(this))
    , m_url(new QLineEdit(this))
    , m_token(new QLineEdit(this))
{
    m_url->setObjectName("remoteAddress");
    m_token->setObjectName("remoteSecret");
    m_url->setMinimumWidth(300);
    m_url->setPlaceholderText(tr("局域网地址、中转域名或分享链接"));
    m_url->setClearButtonEnabled(true);
    m_token->setEchoMode(QLineEdit::Password);
    m_token->setPlaceholderText(tr("现场端提供的访问密钥"));
    connect(m_url, &QLineEdit::textEdited, m_token, &QLineEdit::clear);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);
    auto *topGrid = new QGridLayout;
    topGrid->setSpacing(8);
    topGrid->addWidget(new QLabel(tr("远端地址"), this), 0, 0);
    topGrid->addWidget(m_url, 0, 1);
    topGrid->addWidget(new QLabel(tr("访问密钥"), this), 1, 0);
    topGrid->addWidget(m_token, 1, 1);
    topGrid->setColumnStretch(1, 1);
    root->addLayout(topGrid);

    buildRemoteDeviceSection();
    root->addWidget(m_remoteGroup);

    connect(m_source, &RemoteVelixSource::snapshotReceived, this, &RemoteVelixPanel::handleSnapshot);
    connect(m_source, &RemoteVelixSource::sessionClosed, this, &RemoteVelixPanel::clearRemoteDeviceState);
}

void RemoteVelixPanel::buildRemoteDeviceSection()
{
    m_remoteGroup = new QWidget(this);
    m_remoteGroup->setObjectName(QStringLiteral("remoteDeviceSection"));
    m_remoteGroup->hide();

    auto *layout = new QVBoxLayout(m_remoteGroup);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto *sep = new QFrame(m_remoteGroup);
    sep->setFrameShape(QFrame::HLine);
    sep->setFrameShadow(QFrame::Plain);
    layout->addWidget(sep);

    // 标题行：远端设备状态 + 连接/断开远端设备按钮
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    auto *title = new QLabel(tr("远端设备连接"), m_remoteGroup);
    QFont titleFont = title->font();
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    header->addWidget(title);

    m_remoteStatusLabel = new QLabel(tr("未连接"), m_remoteGroup);
    m_remoteStatusLabel->setObjectName(QStringLiteral("remoteDeviceStatus"));
    m_remoteStatusLabel->setProperty("role", "hint");
    header->addWidget(m_remoteStatusLabel, 1);

    m_remoteConnectButton = new QPushButton(tr("连接远端设备"), m_remoteGroup);
    m_remoteConnectButton->setObjectName(QStringLiteral("popoverConnect"));
    m_remoteConnectButton->setProperty("state", QStringLiteral("idle"));
    connect(m_remoteConnectButton, &QPushButton::clicked, this, &RemoteVelixPanel::submitRemoteConnectionToggle);
    header->addWidget(m_remoteConnectButton);
    layout->addLayout(header);

    // 远端连接方式 + 解码协议
    auto *kindRow = new QHBoxLayout;
    kindRow->setSpacing(8);
    kindRow->addWidget(new QLabel(tr("连接方式"), m_remoteGroup));
    m_remoteKindBox = new QComboBox(m_remoteGroup);
    m_remoteKindBox->setObjectName(QStringLiteral("remoteDeviceKind"));
    m_remoteKindBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    kindRow->addWidget(m_remoteKindBox, 1);

    kindRow->addWidget(new QLabel(tr("协议"), m_remoteGroup));
    m_remoteProtocolBox = new QComboBox(m_remoteGroup);
    m_remoteProtocolBox->setObjectName(QStringLiteral("remoteDeviceProtocol"));
    m_remoteProtocolBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    kindRow->addWidget(m_remoteProtocolBox, 1);
    layout->addLayout(kindRow);

    // 各连接方式参数区
    m_remoteParamStack = new QStackedWidget(m_remoteGroup);
    layout->addWidget(m_remoteParamStack);

    // 1. 串口参数页
    m_serialPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_serialPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);

        m_remoteSerialPort = new QComboBox(m_serialPage);
        m_remoteSerialPort->setObjectName(QStringLiteral("remoteSerialPort"));
        m_remoteSerialPort->setEditable(true);
        m_remoteSerialPort->setInsertPolicy(QComboBox::NoInsert);
        m_remoteSerialPort->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        m_remoteSerialPort->setToolTip(tr("远端电脑可用的串口，也可直接输入远端串口路径"));

        m_remoteSerialBaud = new QComboBox(m_serialPage);
        m_remoteSerialBaud->setObjectName(QStringLiteral("remoteSerialBaud"));
        m_remoteSerialBaud->setEditable(true);
        m_remoteSerialBaud->addItems({"2000000", "1000000", "921600", "460800", "115200", "57600", "38400", "19200", "9600"});

        m_remoteSerialDataBits = new QComboBox(m_serialPage);
        for (int bits : {8, 7, 6, 5})
            m_remoteSerialDataBits->addItem(QString::number(bits), bits);

        m_remoteSerialParity = new QComboBox(m_serialPage);
        m_remoteSerialParity->addItem(tr("无 (N)"), QStringLiteral("N"));
        m_remoteSerialParity->addItem(tr("偶 (E)"), QStringLiteral("E"));
        m_remoteSerialParity->addItem(tr("奇 (O)"), QStringLiteral("O"));
        m_remoteSerialParity->addItem(tr("固定 1 (M)"), QStringLiteral("M"));
        m_remoteSerialParity->addItem(tr("固定 0 (S)"), QStringLiteral("S"));

        m_remoteSerialStopBits = new QComboBox(m_serialPage);
        m_remoteSerialStopBits->addItem(QStringLiteral("1"), 1);
        m_remoteSerialStopBits->addItem(QStringLiteral("1.5"), 15);
        m_remoteSerialStopBits->addItem(QStringLiteral("2"), 2);

        m_remoteSerialFlow = new QComboBox(m_serialPage);
        m_remoteSerialFlow->addItem(tr("无"), QStringLiteral("none"));
        m_remoteSerialFlow->addItem(tr("RTS/CTS"), QStringLiteral("rtscts"));
        m_remoteSerialFlow->addItem(tr("XON/XOFF"), QStringLiteral("xonxoff"));

        grid->addWidget(new QLabel(tr("串口"), m_serialPage), 0, 0);
        grid->addWidget(m_remoteSerialPort, 0, 1, 1, 3);
        grid->addWidget(new QLabel(tr("波特率"), m_serialPage), 0, 4);
        grid->addWidget(m_remoteSerialBaud, 0, 5, 1, 3);

        grid->addWidget(new QLabel(tr("数据位"), m_serialPage), 1, 0);
        grid->addWidget(m_remoteSerialDataBits, 1, 1);
        grid->addWidget(new QLabel(tr("校验"), m_serialPage), 1, 2);
        grid->addWidget(m_remoteSerialParity, 1, 3);
        grid->addWidget(new QLabel(tr("停止位"), m_serialPage), 1, 4);
        grid->addWidget(m_remoteSerialStopBits, 1, 5);
        grid->addWidget(new QLabel(tr("流控"), m_serialPage), 1, 6);
        grid->addWidget(m_remoteSerialFlow, 1, 7);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
        grid->setColumnStretch(5, 1);
        grid->setColumnStretch(7, 1);
    }
    m_remoteParamStack->addWidget(m_serialPage);

    // 2. TCP 客户端参数页
    m_tcpClientPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_tcpClientPage);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        m_remoteTcpHost = new QLineEdit(QStringLiteral("127.0.0.1"), m_tcpClientPage);
        m_remoteTcpHost->setObjectName(QStringLiteral("remoteTcpHost"));
        m_remoteTcpPort = new QSpinBox(m_tcpClientPage);
        m_remoteTcpPort->setObjectName(QStringLiteral("remoteTcpPort"));
        m_remoteTcpPort->setRange(1, 65535);
        m_remoteTcpPort->setValue(8080);
        row->addWidget(new QLabel(tr("主机"), m_tcpClientPage));
        row->addWidget(m_remoteTcpHost, 1);
        row->addWidget(new QLabel(tr("端口"), m_tcpClientPage));
        row->addWidget(m_remoteTcpPort);
    }
    m_remoteParamStack->addWidget(m_tcpClientPage);

    // 3. TCP 服务端参数页
    m_tcpServerPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_tcpServerPage);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        m_remoteTcpServerPort = new QSpinBox(m_tcpServerPage);
        m_remoteTcpServerPort->setRange(1, 65535);
        m_remoteTcpServerPort->setValue(8080);
        row->addWidget(new QLabel(tr("监听端口"), m_tcpServerPage));
        row->addWidget(m_remoteTcpServerPort);
        row->addStretch(1);
    }
    m_remoteParamStack->addWidget(m_tcpServerPage);

    // 4. UDP 参数页
    m_udpPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_udpPage);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        m_remoteUdpLocalPort = new QSpinBox(m_udpPage);
        m_remoteUdpLocalPort->setRange(1, 65535);
        m_remoteUdpLocalPort->setValue(8080);
        m_remoteUdpHost = new QLineEdit(QStringLiteral("127.0.0.1"), m_udpPage);
        m_remoteUdpPort = new QSpinBox(m_udpPage);
        m_remoteUdpPort->setRange(1, 65535);
        m_remoteUdpPort->setValue(8081);
        row->addWidget(new QLabel(tr("本地端口"), m_udpPage));
        row->addWidget(m_remoteUdpLocalPort);
        row->addWidget(new QLabel(tr("目标主机"), m_udpPage));
        row->addWidget(m_remoteUdpHost, 1);
        row->addWidget(new QLabel(tr("目标端口"), m_udpPage));
        row->addWidget(m_remoteUdpPort);
    }
    m_remoteParamStack->addWidget(m_udpPage);

    // 5. WebSocket 参数页
    m_wsPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_wsPage);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        m_remoteWsUrl = new QLineEdit(QStringLiteral("ws://127.0.0.1:8080"), m_wsPage);
        m_remoteWsFormat = new QComboBox(m_wsPage);
        m_remoteWsFormat->addItem(tr("文本"), true);
        m_remoteWsFormat->addItem(tr("二进制"), false);
        row->addWidget(new QLabel(tr("地址"), m_wsPage));
        row->addWidget(m_remoteWsUrl, 1);
        row->addWidget(new QLabel(tr("发送"), m_wsPage));
        row->addWidget(m_remoteWsFormat);
    }
    m_remoteParamStack->addWidget(m_wsPage);

    // 6. MQTT 参数页
    m_mqttPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_mqttPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteMqttHost = new QLineEdit(QStringLiteral("127.0.0.1"), m_mqttPage);
        m_remoteMqttPort = new QSpinBox(m_mqttPage);
        m_remoteMqttPort->setRange(1, 65535);
        m_remoteMqttPort->setValue(1883);
        m_remoteMqttSub = new QLineEdit(m_mqttPage);
        m_remoteMqttPub = new QLineEdit(m_mqttPage);
        grid->addWidget(new QLabel(tr("服务器"), m_mqttPage), 0, 0);
        grid->addWidget(m_remoteMqttHost, 0, 1);
        grid->addWidget(new QLabel(tr("端口"), m_mqttPage), 0, 2);
        grid->addWidget(m_remoteMqttPort, 0, 3);
        grid->addWidget(new QLabel(tr("订阅"), m_mqttPage), 1, 0);
        grid->addWidget(m_remoteMqttSub, 1, 1);
        grid->addWidget(new QLabel(tr("发布"), m_mqttPage), 1, 2);
        grid->addWidget(m_remoteMqttPub, 1, 3);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
    }
    m_remoteParamStack->addWidget(m_mqttPage);

    // 7. Modbus（RTU / TCP）参数页
    m_modbusPage = new QWidget(m_remoteParamStack);
    {
        auto *vbox = new QVBoxLayout(m_modbusPage);
        vbox->setContentsMargins(0, 0, 0, 0);
        vbox->setSpacing(6);

        auto *topRow = new QHBoxLayout;
        topRow->setSpacing(8);
        m_remoteModbusMode = new QComboBox(m_modbusPage);
        m_remoteModbusMode->setObjectName(QStringLiteral("remoteModbusMode"));
        m_remoteModbusMode->addItem(tr("Modbus RTU（串口）"), QStringLiteral("rtu"));
        m_remoteModbusMode->addItem(tr("Modbus TCP（网口）"), QStringLiteral("tcp"));

        m_remoteModbusSlave = new QSpinBox(m_modbusPage);
        m_remoteModbusSlave->setObjectName(QStringLiteral("remoteModbusSlave"));
        m_remoteModbusSlave->setRange(0, 255);
        m_remoteModbusSlave->setValue(1);

        m_remoteModbusBase = new QComboBox(m_modbusPage);
        m_remoteModbusBase->setObjectName(QStringLiteral("remoteModbusBase"));
        m_remoteModbusBase->addItem(tr("零基（0 起）"), 0);
        m_remoteModbusBase->addItem(tr("一基（1 起）"), 1);

        topRow->addWidget(new QLabel(tr("模式"), m_modbusPage));
        topRow->addWidget(m_remoteModbusMode);
        topRow->addWidget(new QLabel(tr("从站"), m_modbusPage));
        topRow->addWidget(m_remoteModbusSlave);
        topRow->addWidget(new QLabel(tr("寻址"), m_modbusPage));
        topRow->addWidget(m_remoteModbusBase);
        topRow->addStretch(1);
        vbox->addLayout(topRow);

        // RTU 串口参数
        m_remoteModbusRtuBox = new QWidget(m_modbusPage);
        {
            auto *grid = new QGridLayout(m_remoteModbusRtuBox);
            grid->setContentsMargins(0, 0, 0, 0);
            grid->setHorizontalSpacing(8);
            grid->setVerticalSpacing(6);

            m_remoteModbusPort = new QComboBox(m_remoteModbusRtuBox);
            m_remoteModbusPort->setObjectName(QStringLiteral("remoteModbusPort"));
            m_remoteModbusPort->setEditable(true);
            m_remoteModbusPort->setInsertPolicy(QComboBox::NoInsert);
            m_remoteModbusPort->setSizeAdjustPolicy(QComboBox::AdjustToContents);

            m_remoteModbusBaud = new QComboBox(m_remoteModbusRtuBox);
            m_remoteModbusBaud->setObjectName(QStringLiteral("remoteModbusBaud"));
            m_remoteModbusBaud->setEditable(true);
            m_remoteModbusBaud->addItems({"9600", "19200", "38400", "57600", "115200", "256000", "460800", "921600"});

            m_remoteModbusParity = new QComboBox(m_remoteModbusRtuBox);
            m_remoteModbusParity->addItem(tr("无 (N)"), QStringLiteral("N"));
            m_remoteModbusParity->addItem(tr("偶 (E)"), QStringLiteral("E"));
            m_remoteModbusParity->addItem(tr("奇 (O)"), QStringLiteral("O"));

            m_remoteModbusStopBits = new QComboBox(m_remoteModbusRtuBox);
            m_remoteModbusStopBits->addItem(QStringLiteral("1"), 1);
            m_remoteModbusStopBits->addItem(QStringLiteral("2"), 2);

            grid->addWidget(new QLabel(tr("串口"), m_remoteModbusRtuBox), 0, 0);
            grid->addWidget(m_remoteModbusPort, 0, 1);
            grid->addWidget(new QLabel(tr("波特率"), m_remoteModbusRtuBox), 0, 2);
            grid->addWidget(m_remoteModbusBaud, 0, 3);
            grid->addWidget(new QLabel(tr("校验"), m_remoteModbusRtuBox), 0, 4);
            grid->addWidget(m_remoteModbusParity, 0, 5);
            grid->addWidget(new QLabel(tr("停止位"), m_remoteModbusRtuBox), 0, 6);
            grid->addWidget(m_remoteModbusStopBits, 0, 7);
            grid->setColumnStretch(1, 1);
        }
        vbox->addWidget(m_remoteModbusRtuBox);

        // TCP 参数
        m_remoteModbusTcpBox = new QWidget(m_modbusPage);
        {
            auto *row = new QHBoxLayout(m_remoteModbusTcpBox);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(8);
            m_remoteModbusHost = new QLineEdit(QStringLiteral("127.0.0.1"), m_remoteModbusTcpBox);
            m_remoteModbusHost->setObjectName(QStringLiteral("remoteModbusHost"));
            m_remoteModbusTcpPort = new QSpinBox(m_remoteModbusTcpBox);
            m_remoteModbusTcpPort->setObjectName(QStringLiteral("remoteModbusTcpPort"));
            m_remoteModbusTcpPort->setRange(1, 65535);
            m_remoteModbusTcpPort->setValue(502);
            row->addWidget(new QLabel(tr("主机"), m_remoteModbusTcpBox));
            row->addWidget(m_remoteModbusHost, 1);
            row->addWidget(new QLabel(tr("端口"), m_remoteModbusTcpBox));
            row->addWidget(m_remoteModbusTcpPort);
        }
        vbox->addWidget(m_remoteModbusTcpBox);

        auto *timingRow = new QHBoxLayout;
        timingRow->setSpacing(8);
        m_remoteModbusInterval = new QSpinBox(m_modbusPage);
        m_remoteModbusInterval->setObjectName(QStringLiteral("remoteModbusInterval"));
        m_remoteModbusInterval->setRange(10, 3600000);
        m_remoteModbusInterval->setSuffix(tr(" ms"));
        m_remoteModbusInterval->setValue(100);

        m_remoteModbusTimeout = new QSpinBox(m_modbusPage);
        m_remoteModbusTimeout->setObjectName(QStringLiteral("remoteModbusTimeout"));
        m_remoteModbusTimeout->setRange(20, 60000);
        m_remoteModbusTimeout->setSuffix(tr(" ms"));
        m_remoteModbusTimeout->setValue(500);

        timingRow->addWidget(new QLabel(tr("轮询间隔"), m_modbusPage));
        timingRow->addWidget(m_remoteModbusInterval);
        timingRow->addWidget(new QLabel(tr("超时"), m_modbusPage));
        timingRow->addWidget(m_remoteModbusTimeout);
        m_registerPresetBox = new QComboBox(m_modbusPage);
        m_registerPresetBox->setObjectName(QStringLiteral("remoteModbusPointPreset"));
        m_registerPresetBox->setToolTip(tr("切换或管理点表"));
        connect(m_registerPresetBox, &QComboBox::activated, this, [this](int index) {
            const int action = m_registerPresetBox->itemData(index).toInt();
            if (!m_remoteGroupSelected) {
                if (action >= 0)
                    emit localPresetSelected(action);
                else {
                    syncRegisterPresetBox();
                    emit localPresetActionRequested(action);
                }
                return;
            }
            const QJsonObject settings = remoteModbusSettings();
            QJsonArray presets = settings.value(QStringLiteral("pointPresets")).toArray();
            if (presets.isEmpty()) {
                presets.append(QJsonObject{
                    {"name", tr("默认点表")},
                    {"points", settings.value(QStringLiteral("points")).toArray()},
                });
            }
            int active = qBound(0, settings.value(QStringLiteral("activePointPreset")).toInt(0), presets.size() - 1);
            if (action >= 0) {
                if (action >= presets.size() || action == active)
                    return;
                const QJsonArray pts = presets.at(action).toObject().value(QStringLiteral("points")).toArray();
                saveRemoteModbusPresets(presets, action, pts);
                return;
            }
            syncRegisterPresetBox();
            if (action == -1) {
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("新建点表"), tr("点表名称："), QLineEdit::Normal,
                                                           tr("点表 %1").arg(presets.size() + 1), &ok).trimmed();
                if (!ok || name.isEmpty())
                    return;
                Modbus::Point example;
                example.generatedName = true;
                example.name = example.displayName(settings.value(QStringLiteral("addressBase")).toInt());
                const QJsonArray pts = Modbus::pointsToJson({example});
                presets.append(QJsonObject{{"name", name}, {"points", pts}});
                saveRemoteModbusPresets(presets, presets.size() - 1, pts);
            } else if (action == -2) {
                const QString currentName = presets.at(active).toObject().value(QStringLiteral("name")).toString(tr("默认点表"));
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("复制点表"), tr("新点表名称："), QLineEdit::Normal,
                                                           tr("%1 副本").arg(currentName), &ok).trimmed();
                if (!ok || name.isEmpty())
                    return;
                const QJsonArray pts = settings.value(QStringLiteral("points")).toArray();
                presets.append(QJsonObject{{"name", name}, {"points", pts}});
                saveRemoteModbusPresets(presets, presets.size() - 1, pts);
            } else if (action == -3) {
                const QString currentName = presets.at(active).toObject().value(QStringLiteral("name")).toString();
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("重命名点表"), tr("点表名称："), QLineEdit::Normal,
                                                           currentName, &ok).trimmed();
                if (!ok || name.isEmpty())
                    return;
                QJsonObject obj = presets.at(active).toObject();
                obj.insert(QStringLiteral("name"), name);
                presets[active] = obj;
                saveRemoteModbusPresets(presets, active, settings.value(QStringLiteral("points")).toArray());
            } else if (action == -4 && presets.size() > 1) {
                presets.removeAt(active);
                const int next = qBound(0, active, presets.size() - 1);
                const QJsonArray pts = presets.at(next).toObject().value(QStringLiteral("points")).toArray();
                saveRemoteModbusPresets(presets, next, pts);
            }
        });
        m_registerButton = new QPushButton(tr("本地点表…"), m_modbusPage);
        m_registerButton->setObjectName("modbusGroupRegisters");
        connect(m_registerButton, &QPushButton::clicked, this, [this] {
            emit editRegistersRequested(m_remoteGroupSelected);
        });
        timingRow->addWidget(m_registerPresetBox);
        timingRow->addWidget(m_registerButton);
        timingRow->addStretch(1);
        vbox->addLayout(timingRow);

        updateRemoteModbusModeUi();
    }
    m_remoteParamStack->addWidget(m_modbusPage);

    // 8. SSH 参数页
    m_sshPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_sshPage);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        m_remoteSshHost = new QLineEdit(m_sshPage);
        m_remoteSshHost->setObjectName(QStringLiteral("remoteSshHost"));
        m_remoteSshPort = new QSpinBox(m_sshPage);
        m_remoteSshPort->setObjectName(QStringLiteral("remoteSshPort"));
        m_remoteSshPort->setRange(1, 65535);
        m_remoteSshPort->setValue(22);
        m_remoteSshUser = new QLineEdit(m_sshPage);
        m_remoteSshUser->setObjectName(QStringLiteral("remoteSshUser"));
        row->addWidget(new QLabel(tr("主机"), m_sshPage));
        row->addWidget(m_remoteSshHost, 2);
        row->addWidget(new QLabel(tr("端口"), m_sshPage));
        row->addWidget(m_remoteSshPort);
        row->addWidget(new QLabel(tr("用户"), m_sshPage));
        row->addWidget(m_remoteSshUser, 1);
    }
    m_remoteParamStack->addWidget(m_sshPage);

    // 9. CAN (SLCAN) 参数页
    m_canPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_canPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteCanPort = new QComboBox(m_canPage);
        m_remoteCanPort->setEditable(true);
        m_remoteCanPort->setInsertPolicy(QComboBox::NoInsert);
        m_remoteCanSerialBaud = new QComboBox(m_canPage);
        m_remoteCanSerialBaud->setEditable(true);
        m_remoteCanSerialBaud->addItems({"115200", "460800", "921600", "1000000", "2000000"});
        m_remoteCanBitrate = new QComboBox(m_canPage);
        populateCanBitrates(m_remoteCanBitrate, 500);
        m_remoteCanListenOnly = new QCheckBox(tr("只听模式"), m_canPage);
        m_remoteCanShowFrames = new QCheckBox(tr("终端显示帧"), m_canPage);
        grid->addWidget(new QLabel(tr("串口"), m_canPage), 0, 0);
        grid->addWidget(m_remoteCanPort, 0, 1);
        grid->addWidget(new QLabel(tr("串口波特率"), m_canPage), 0, 2);
        grid->addWidget(m_remoteCanSerialBaud, 0, 3);
        grid->addWidget(new QLabel(tr("CAN 波特率"), m_canPage), 1, 0);
        grid->addWidget(m_remoteCanBitrate, 1, 1);
        grid->addWidget(m_remoteCanListenOnly, 1, 2);
        grid->addWidget(m_remoteCanShowFrames, 1, 3);
        grid->setColumnStretch(1, 1);
    }
    m_remoteParamStack->addWidget(m_canPage);

    // 10. CAN 总线 参数页
    m_canBusPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_canBusPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteCanBusPlugin = new QLineEdit(m_canBusPage);
        m_remoteCanBusInterface = new QLineEdit(m_canBusPage);
        m_remoteCanBusBitrate = new QComboBox(m_canBusPage);
        populateCanBitrates(m_remoteCanBusBitrate, 500);
        m_remoteCanBusFd = new QCheckBox(tr("CAN FD"), m_canBusPage);
        m_remoteCanBusDataBitrate = new QComboBox(m_canBusPage);
        for (int kbps : {500, 1000, 2000, 4000, 5000})
            m_remoteCanBusDataBitrate->addItem(QStringLiteral("%1 kbps").arg(kbps), kbps);
        selectByData(m_remoteCanBusDataBitrate, 2000);
        m_remoteCanBusListenOnly = new QCheckBox(tr("只听模式"), m_canBusPage);
        m_remoteCanBusShowFrames = new QCheckBox(tr("终端显示帧"), m_canBusPage);
        grid->addWidget(new QLabel(tr("驱动"), m_canBusPage), 0, 0);
        grid->addWidget(m_remoteCanBusPlugin, 0, 1);
        grid->addWidget(new QLabel(tr("接口"), m_canBusPage), 0, 2);
        grid->addWidget(m_remoteCanBusInterface, 0, 3);
        grid->addWidget(new QLabel(tr("波特率"), m_canBusPage), 1, 0);
        grid->addWidget(m_remoteCanBusBitrate, 1, 1);
        grid->addWidget(m_remoteCanBusFd, 1, 2);
        grid->addWidget(m_remoteCanBusDataBitrate, 1, 3);
        grid->addWidget(m_remoteCanBusListenOnly, 2, 0, 1, 2);
        grid->addWidget(m_remoteCanBusShowFrames, 2, 2, 1, 2);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
    }
    m_remoteParamStack->addWidget(m_canBusPage);

    // 11. J-Link RTT 参数页
    m_rttPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_rttPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteRttDevice = new QLineEdit(m_rttPage);
        m_remoteRttDevice->setObjectName(QStringLiteral("remoteRttDevice"));
        m_remoteRttInterface = new QComboBox(m_rttPage);
        m_remoteRttInterface->addItem(QStringLiteral("SWD"), true);
        m_remoteRttInterface->addItem(QStringLiteral("JTAG"), false);
        m_remoteRttSpeed = new QSpinBox(m_rttPage);
        m_remoteRttSpeed->setRange(5, 100000);
        m_remoteRttSpeed->setSuffix(QStringLiteral(" kHz"));
        m_remoteRttSpeed->setValue(4000);
        m_remoteRttSerial = new QLineEdit(m_rttPage);
        m_remoteRttControlBlock = new QLineEdit(m_rttPage);
        m_remoteRttUpBuffer = new QSpinBox(m_rttPage);
        m_remoteRttUpBuffer->setRange(0, 31);
        grid->addWidget(new QLabel(tr("芯片"), m_rttPage), 0, 0);
        grid->addWidget(m_remoteRttDevice, 0, 1);
        grid->addWidget(new QLabel(tr("接口"), m_rttPage), 0, 2);
        grid->addWidget(m_remoteRttInterface, 0, 3);
        grid->addWidget(new QLabel(tr("速度"), m_rttPage), 0, 4);
        grid->addWidget(m_remoteRttSpeed, 0, 5);
        grid->addWidget(new QLabel(tr("序列号"), m_rttPage), 1, 0);
        grid->addWidget(m_remoteRttSerial, 1, 1);
        grid->addWidget(new QLabel(tr("控制块"), m_rttPage), 1, 2);
        grid->addWidget(m_remoteRttControlBlock, 1, 3);
        grid->addWidget(new QLabel(tr("通道"), m_rttPage), 1, 4);
        grid->addWidget(m_remoteRttUpBuffer, 1, 5);
        grid->setColumnStretch(1, 1);
    }
    m_remoteParamStack->addWidget(m_rttPage);

    // 12. 内存变量 参数页
    m_memoryPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_memoryPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteMemDevice = new QLineEdit(m_memoryPage);
        m_remoteMemInterface = new QComboBox(m_memoryPage);
        m_remoteMemInterface->addItem(QStringLiteral("SWD"), true);
        m_remoteMemInterface->addItem(QStringLiteral("JTAG"), false);
        m_remoteMemSpeed = new QSpinBox(m_memoryPage);
        m_remoteMemSpeed->setRange(5, 100000);
        m_remoteMemSpeed->setSuffix(QStringLiteral(" kHz"));
        m_remoteMemSpeed->setValue(4000);
        m_remoteMemSerial = new QLineEdit(m_memoryPage);
        m_remoteMemInterval = new QSpinBox(m_memoryPage);
        m_remoteMemInterval->setRange(1, 60000);
        m_remoteMemInterval->setSuffix(tr(" ms"));
        m_remoteMemInterval->setValue(10);
        grid->addWidget(new QLabel(tr("芯片"), m_memoryPage), 0, 0);
        grid->addWidget(m_remoteMemDevice, 0, 1);
        grid->addWidget(new QLabel(tr("接口"), m_memoryPage), 0, 2);
        grid->addWidget(m_remoteMemInterface, 0, 3);
        grid->addWidget(new QLabel(tr("速度"), m_memoryPage), 1, 0);
        grid->addWidget(m_remoteMemSpeed, 1, 1);
        grid->addWidget(new QLabel(tr("序列号"), m_memoryPage), 1, 2);
        grid->addWidget(m_remoteMemSerial, 1, 3);
        grid->addWidget(new QLabel(tr("采样间隔"), m_memoryPage), 1, 4);
        grid->addWidget(m_remoteMemInterval, 1, 5);
        grid->setColumnStretch(1, 1);
    }
    m_remoteParamStack->addWidget(m_memoryPage);

    // 13. 测试数据（Simulated）参数页
    m_simulatedPage = new QWidget(m_remoteParamStack);
    {
        auto *grid = new QGridLayout(m_simulatedPage);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(6);
        m_remoteSimPerf = new QCheckBox(tr("性能压测"), m_simulatedPage);
        m_remoteSimRate = new QSpinBox(m_simulatedPage);
        m_remoteSimRate->setRange(100, 100000);
        m_remoteSimRate->setSuffix(tr(" 帧/s"));
        m_remoteSimRate->setValue(5000);
        m_remoteSimChannels = new QSpinBox(m_simulatedPage);
        m_remoteSimChannels->setRange(1, 64);
        m_remoteSimChannels->setValue(8);
        m_remoteSimArray = new QCheckBox(tr("数组"), m_simulatedPage);
        m_remoteSimImage = new QCheckBox(tr("图像"), m_simulatedPage);
        m_remoteSimFreq = new QCheckBox(tr("扫频"), m_simulatedPage);
        grid->addWidget(m_remoteSimPerf, 0, 0);
        grid->addWidget(new QLabel(tr("速率"), m_simulatedPage), 0, 1);
        grid->addWidget(m_remoteSimRate, 0, 2);
        grid->addWidget(new QLabel(tr("通道数"), m_simulatedPage), 0, 3);
        grid->addWidget(m_remoteSimChannels, 0, 4);
        grid->addWidget(m_remoteSimArray, 1, 0);
        grid->addWidget(m_remoteSimImage, 1, 1, 1, 2);
        grid->addWidget(m_remoteSimFreq, 1, 3, 1, 2);
    }
    m_remoteParamStack->addWidget(m_simulatedPage);

    // 14. 依赖远端本地文件或只读数据源（如回放、CSV）
    m_fallbackPage = new QWidget(m_remoteParamStack);
    {
        auto *row = new QHBoxLayout(m_fallbackPage);
        row->setContentsMargins(0, 0, 0, 0);
        m_remoteFallbackLabel = new QLabel(tr("使用远端电脑已保存的连接参数"), m_fallbackPage);
        m_remoteFallbackLabel->setProperty("role", "hint");
        m_remoteFallbackLabel->setWordWrap(true);
        row->addWidget(m_remoteFallbackLabel, 1);
    }
    m_remoteParamStack->addWidget(m_fallbackPage);
    selectRemoteParamPage(QString());

    auto markDirty = [this] {
        if (!m_syncingRemote)
            m_remoteDirty = true;
    };

    connect(m_remoteKindBox, &QComboBox::activated, this, [this](int) {
        if (m_syncingRemote)
            return;
        const QString kind = m_remoteKindBox->currentData().toString();
        m_remoteDirty = true;
        selectRemoteParamPage(kind);
        loadRemoteKindParams(kind, m_remotePanelSettings.value(kind).toObject());
        refreshRemoteControls();
    });
    connect(m_remoteProtocolBox, &QComboBox::activated, this, [this](int) {
        if (!m_syncingRemote)
            submitRemoteProtocol();
    });

    connect(m_remoteSerialPort, &QComboBox::currentTextChanged, this, markDirty);
    connect(m_remoteSerialBaud, &QComboBox::currentTextChanged, this, markDirty);
    for (QComboBox *box : {m_remoteSerialDataBits, m_remoteSerialParity, m_remoteSerialStopBits, m_remoteSerialFlow}) {
        connect(box, &QComboBox::activated, this, [this](int) {
            if (m_syncingRemote)
                return;
            m_remoteDirty = true;
            if (m_remoteConnection.value(QStringLiteral("status")).toString() == QLatin1String("connected")
                && m_remoteKindBox->currentData().toString() == QLatin1String("serial")) {
                submitRemoteSerialOptions();
            }
        });
    }
    connect(m_remoteTcpHost, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteTcpPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteTcpServerPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteUdpLocalPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteUdpHost, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteUdpPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteWsUrl, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteWsFormat, &QComboBox::activated, this, markDirty);
    connect(m_remoteMqttHost, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteMqttPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteMqttSub, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteMqttPub, &QLineEdit::textEdited, this, markDirty);

    connect(m_remoteModbusMode, &QComboBox::activated, this, [this, markDirty](int) {
        updateRemoteModbusModeUi();
        markDirty();
    });
    connect(m_remoteModbusPort, &QComboBox::currentTextChanged, this, markDirty);
    connect(m_remoteModbusBaud, &QComboBox::currentTextChanged, this, markDirty);
    connect(m_remoteModbusParity, &QComboBox::activated, this, markDirty);
    connect(m_remoteModbusStopBits, &QComboBox::activated, this, markDirty);
    connect(m_remoteModbusHost, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteModbusTcpPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteModbusSlave, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteModbusInterval, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteModbusTimeout, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteModbusBase, &QComboBox::activated, this, markDirty);

    connect(m_remoteSshHost, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteSshPort, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteSshUser, &QLineEdit::textEdited, this, markDirty);

    connect(m_remoteCanPort, &QComboBox::currentTextChanged, this, markDirty);
    connect(m_remoteCanSerialBaud, &QComboBox::currentTextChanged, this, markDirty);
    connect(m_remoteCanBitrate, &QComboBox::activated, this, markDirty);
    connect(m_remoteCanListenOnly, &QCheckBox::toggled, this, markDirty);
    connect(m_remoteCanShowFrames, &QCheckBox::toggled, this, markDirty);

    connect(m_remoteCanBusPlugin, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteCanBusInterface, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteCanBusBitrate, &QComboBox::activated, this, markDirty);
    connect(m_remoteCanBusFd, &QCheckBox::toggled, this, [this, markDirty](bool on) {
        m_remoteCanBusDataBitrate->setEnabled(on && m_remoteWritable && !m_remotePending);
        markDirty();
    });
    connect(m_remoteCanBusDataBitrate, &QComboBox::activated, this, markDirty);
    connect(m_remoteCanBusListenOnly, &QCheckBox::toggled, this, markDirty);
    connect(m_remoteCanBusShowFrames, &QCheckBox::toggled, this, markDirty);

    connect(m_remoteRttDevice, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteRttInterface, &QComboBox::activated, this, markDirty);
    connect(m_remoteRttSpeed, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteRttSerial, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteRttControlBlock, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteRttUpBuffer, &QSpinBox::valueChanged, this, markDirty);

    connect(m_remoteMemDevice, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteMemInterface, &QComboBox::activated, this, markDirty);
    connect(m_remoteMemSpeed, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteMemSerial, &QLineEdit::textEdited, this, markDirty);
    connect(m_remoteMemInterval, &QSpinBox::valueChanged, this, markDirty);

    connect(m_remoteSimPerf, &QCheckBox::toggled, this, markDirty);
    connect(m_remoteSimRate, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteSimChannels, &QSpinBox::valueChanged, this, markDirty);
    connect(m_remoteSimArray, &QCheckBox::toggled, this, markDirty);
    connect(m_remoteSimImage, &QCheckBox::toggled, this, markDirty);
    connect(m_remoteSimFreq, &QCheckBox::toggled, this, markDirty);
}

DataSource *RemoteVelixPanel::source() const
{
    return m_source;
}

void RemoteVelixPanel::setEndpoint(const QString &url, const QString &authToken, int intervalMs)
{
    m_url->setText(url.trimmed());
    m_token->setText(authToken.trimmed());
    m_intervalMs = qBound(30, intervalMs, 5000);
}

bool RemoteVelixPanel::open(QString *error)
{
    return m_source->open(m_url->text(), m_token->text(), m_intervalMs, error);
}

void RemoteVelixPanel::setConnected(bool connected)
{
    m_url->setEnabled(!connected);
    m_token->setEnabled(!connected);
    if (!connected)
        clearRemoteDeviceState();
}

QJsonObject RemoteVelixPanel::saveSettings() const
{
    // 保留旧版的直连轮询间隔，密钥和非法地址中的凭据不写入配置。
    const auto address = m_url->text().trimmed();
    return {{"url", RemoteVelixSource::normalizeBaseUrl(address).isValid() ? address : QString()},
            {"intervalMs", m_intervalMs}};
}

void RemoteVelixPanel::loadSettings(const QJsonObject &settings)
{
    setEndpoint(settings.value("url").toString(m_url->text()), {}, settings.value("intervalMs").toInt(100));
}

QString RemoteVelixPanel::brief() const
{
    const QUrl url = RemoteVelixSource::normalizeBaseUrl(m_url->text());
    if (!url.isValid()) return {};
    return url.port() > 0 ? QStringLiteral("%1:%2").arg(url.host()).arg(url.port()) : url.host();
}

QString RemoteVelixPanel::summary() const
{
    if (!m_source->online() || m_source->isMirrorMode() || m_remoteConnection.isEmpty())
        return {};
    const QString status = m_remoteConnection.value(QStringLiteral("status")).toString();
    const QString desc = m_remoteConnection.value(QStringLiteral("description")).toString();
    if (status == QLatin1String("connected"))
        return desc.isEmpty() ? tr("远端设备已连接") : tr("远端设备：%1").arg(desc);
    if (status == QLatin1String("connecting"))
        return tr("远端设备正在连接…");
    return tr("远端设备未连接");
}

void RemoteVelixPanel::clearRemoteDeviceState()
{
    const bool wasVisible = m_remoteGroup && m_remoteGroup->isVisible();
    const bool hadState = wasVisible || !m_remoteConnection.isEmpty() || !m_remoteProtocol.isEmpty()
                          || !m_remotePanelSettings.isEmpty() || !m_remoteSerialPorts.isEmpty();
    if (!hadState)
        return;
    m_remoteConnection = {};
    m_remoteProtocol = {};
    setRemoteGroup(false);
    m_remotePanelSettings = {};
    m_remoteSerialPorts = {};
    m_remoteWritable = false;
    m_remotePending = false;
    m_remoteDirty = false;
    if (m_remoteGroup)
        m_remoteGroup->hide();
    if (wasVisible)
        emit layoutSizeChanged();
    emit summaryChanged();
}

void RemoteVelixPanel::selectRemoteParamPage(const QString &kind)
{
    QWidget *target = m_fallbackPage;
    if (kind == QLatin1String("serial"))
        target = m_serialPage;
    else if (kind == QLatin1String("tcpClient"))
        target = m_tcpClientPage;
    else if (kind == QLatin1String("tcpServer"))
        target = m_tcpServerPage;
    else if (kind == QLatin1String("udp"))
        target = m_udpPage;
    else if (kind == QLatin1String("websocket"))
        target = m_wsPage;
    else if (kind == QLatin1String("mqtt"))
        target = m_mqttPage;
    else if (kind == QLatin1String("modbus"))
        target = m_modbusPage;
    else if (kind == QLatin1String("ssh"))
        target = m_sshPage;
    else if (kind == QLatin1String("can"))
        target = m_canPage;
    else if (kind == QLatin1String("canbus"))
        target = m_canBusPage;
    else if (kind == QLatin1String("rtt"))
        target = m_rttPage;
    else if (kind == QLatin1String("memory"))
        target = m_memoryPage;
    else if (kind == QLatin1String("simulated"))
        target = m_simulatedPage;

    const int targetIndex = m_remoteParamStack->indexOf(target);
    const bool changed = m_remoteParamStack->currentIndex() != targetIndex;
    for (int i = 0; i < m_remoteParamStack->count(); ++i) {
        const QSizePolicy::Policy pol = (i == targetIndex) ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        m_remoteParamStack->widget(i)->setSizePolicy(pol, pol);
    }
    m_remoteParamStack->setCurrentIndex(targetIndex);
    m_remoteParamStack->adjustSize();
    if (changed)
        emit layoutSizeChanged();
}

void RemoteVelixPanel::updateRemoteModbusModeUi()
{
    const bool tcp = (m_remoteModbusMode->currentData().toString() == QLatin1String("tcp"));
    m_remoteModbusRtuBox->setVisible(!tcp);
    m_remoteModbusTcpBox->setVisible(tcp);
    m_remoteParamStack->adjustSize();
    emit layoutSizeChanged();
}

void RemoteVelixPanel::fillRemoteSerialPorts(const QJsonArray &ports, const QString &preferred)
{
    fillPortCombo(m_remoteSerialPort, ports, preferred);
}

void RemoteVelixPanel::loadRemoteKindParams(const QString &kind, const QJsonObject &settings)
{
    const QScopedValueRollback<bool> guard(m_syncingRemote, true);
    if (kind == QLatin1String("serial")) {
        fillRemoteSerialPorts(m_remoteSerialPorts, settings.value(QStringLiteral("port")).toString());
        const QString baud = settings.value(QStringLiteral("baud")).toString();
        if (!baud.isEmpty())
            m_remoteSerialBaud->setCurrentText(baud);
        const QJsonObject opts = settings.value(QStringLiteral("options")).toObject();
        selectByData(m_remoteSerialDataBits, opts.value(QStringLiteral("dataBits")).toInt(8));
        selectByData(m_remoteSerialParity, opts.value(QStringLiteral("parity")).toString(QStringLiteral("N")));
        selectByData(m_remoteSerialStopBits, opts.value(QStringLiteral("stopBits")).toInt(1));
        selectByData(m_remoteSerialFlow, opts.value(QStringLiteral("flowControl")).toString(QStringLiteral("none")));
    } else if (kind == QLatin1String("tcpClient")) {
        m_remoteTcpHost->setText(settings.value(QStringLiteral("host")).toString(QStringLiteral("127.0.0.1")));
        m_remoteTcpPort->setValue(qBound(1, settings.value(QStringLiteral("port")).toInt(8080), 65535));
    } else if (kind == QLatin1String("tcpServer")) {
        m_remoteTcpServerPort->setValue(qBound(1, settings.value(QStringLiteral("port")).toInt(8080), 65535));
    } else if (kind == QLatin1String("udp")) {
        m_remoteUdpLocalPort->setValue(qBound(1, settings.value(QStringLiteral("localPort")).toInt(8080), 65535));
        m_remoteUdpHost->setText(settings.value(QStringLiteral("remoteHost")).toString(QStringLiteral("127.0.0.1")));
        m_remoteUdpPort->setValue(qBound(1, settings.value(QStringLiteral("remotePort")).toInt(8081), 65535));
    } else if (kind == QLatin1String("websocket")) {
        m_remoteWsUrl->setText(settings.value(QStringLiteral("url")).toString(QStringLiteral("ws://127.0.0.1:8080")));
        selectByData(m_remoteWsFormat, settings.value(QStringLiteral("sendAsText")).toBool(true));
    } else if (kind == QLatin1String("mqtt")) {
        m_remoteMqttHost->setText(settings.value(QStringLiteral("host")).toString(QStringLiteral("127.0.0.1")));
        m_remoteMqttPort->setValue(qBound(1, settings.value(QStringLiteral("port")).toInt(1883), 65535));
        m_remoteMqttSub->setText(settings.value(QStringLiteral("subscribe")).toString());
        m_remoteMqttPub->setText(settings.value(QStringLiteral("publish")).toString());
    } else if (kind == QLatin1String("modbus")) {
        const QString mode = settings.value(QStringLiteral("mode")).toString() == QLatin1String("tcp")
                                 ? QStringLiteral("tcp") : QStringLiteral("rtu");
        selectByData(m_remoteModbusMode, mode);
        updateRemoteModbusModeUi();
        fillPortCombo(m_remoteModbusPort, m_remoteSerialPorts, settings.value(QStringLiteral("port")).toString());
        m_remoteModbusBaud->setCurrentText(QString::number(settings.value(QStringLiteral("baudRate")).toInt(9600)));
        const QJsonObject ser = settings.value(QStringLiteral("serial")).toObject();
        selectByData(m_remoteModbusParity, ser.value(QStringLiteral("parity")).toString(QStringLiteral("N")));
        selectByData(m_remoteModbusStopBits, ser.value(QStringLiteral("stopBits")).toInt(1) == 2 ? 2 : 1);
        m_remoteModbusHost->setText(settings.value(QStringLiteral("host")).toString(QStringLiteral("127.0.0.1")));
        m_remoteModbusTcpPort->setValue(qBound(1, settings.value(QStringLiteral("tcpPort")).toInt(502), 65535));
        m_remoteModbusSlave->setValue(qBound(0, settings.value(QStringLiteral("slave")).toInt(1), 255));
        m_remoteModbusInterval->setValue(qBound(10, settings.value(QStringLiteral("intervalMs")).toInt(100), 3600000));
        m_remoteModbusTimeout->setValue(qBound(20, settings.value(QStringLiteral("timeoutMs")).toInt(500), 60000));
        selectByData(m_remoteModbusBase, settings.value(QStringLiteral("addressBase")).toInt(0) == 1 ? 1 : 0);
    } else if (kind == QLatin1String("ssh")) {
        m_remoteSshHost->setText(settings.value(QStringLiteral("host")).toString());
        m_remoteSshPort->setValue(qBound(1, settings.value(QStringLiteral("port")).toInt(22), 65535));
        m_remoteSshUser->setText(settings.value(QStringLiteral("user")).toString());
    } else if (kind == QLatin1String("can")) {
        fillPortCombo(m_remoteCanPort, m_remoteSerialPorts, settings.value(QStringLiteral("port")).toString());
        m_remoteCanSerialBaud->setCurrentText(QString::number(settings.value(QStringLiteral("serialBaud")).toInt(115200)));
        selectByData(m_remoteCanBitrate, settings.value(QStringLiteral("bitrate")).toInt(500));
        m_remoteCanListenOnly->setChecked(settings.value(QStringLiteral("listenOnly")).toBool(false));
        m_remoteCanShowFrames->setChecked(settings.value(QStringLiteral("showFrames")).toBool(false));
    } else if (kind == QLatin1String("canbus")) {
        m_remoteCanBusPlugin->setText(settings.value(QStringLiteral("plugin")).toString());
        m_remoteCanBusInterface->setText(settings.value(QStringLiteral("interface")).toString());
        selectByData(m_remoteCanBusBitrate, settings.value(QStringLiteral("bitrate")).toInt(500));
        m_remoteCanBusFd->setChecked(settings.value(QStringLiteral("canFd")).toBool(false));
        selectByData(m_remoteCanBusDataBitrate, settings.value(QStringLiteral("dataBitrate")).toInt(2000));
        m_remoteCanBusListenOnly->setChecked(settings.value(QStringLiteral("listenOnly")).toBool(false));
        m_remoteCanBusShowFrames->setChecked(settings.value(QStringLiteral("showFrames")).toBool(false));
    } else if (kind == QLatin1String("rtt")) {
        m_remoteRttDevice->setText(settings.value(QStringLiteral("device")).toString());
        selectByData(m_remoteRttInterface, settings.value(QStringLiteral("interface")).toString() != QLatin1String("jtag"));
        m_remoteRttSpeed->setValue(qBound(5, settings.value(QStringLiteral("speedKHz")).toInt(4000), 100000));
        m_remoteRttSerial->setText(settings.value(QStringLiteral("serialNumber")).toString());
        m_remoteRttControlBlock->setText(settings.value(QStringLiteral("controlBlock")).toString());
        m_remoteRttUpBuffer->setValue(qBound(0, settings.value(QStringLiteral("upBuffer")).toInt(0), 31));
    } else if (kind == QLatin1String("memory")) {
        m_remoteMemDevice->setText(settings.value(QStringLiteral("device")).toString());
        selectByData(m_remoteMemInterface, settings.value(QStringLiteral("interface")).toString() != QLatin1String("jtag"));
        m_remoteMemSpeed->setValue(qBound(5, settings.value(QStringLiteral("speedKHz")).toInt(4000), 100000));
        m_remoteMemSerial->setText(settings.value(QStringLiteral("serialNumber")).toString());
        m_remoteMemInterval->setValue(qBound(1, settings.value(QStringLiteral("intervalMs")).toInt(10), 60000));
    } else if (kind == QLatin1String("simulated")) {
        m_remoteSimPerf->setChecked(settings.value(QStringLiteral("performance")).toBool(false));
        m_remoteSimRate->setValue(qBound(100, settings.value(QStringLiteral("performanceRate")).toInt(5000), 100000));
        m_remoteSimChannels->setValue(qBound(1, settings.value(QStringLiteral("performanceChannels")).toInt(8), 64));
        m_remoteSimArray->setChecked(settings.value(QStringLiteral("array")).toBool(false));
        m_remoteSimImage->setChecked(settings.value(QStringLiteral("image")).toBool(false));
        m_remoteSimFreq->setChecked(settings.value(QStringLiteral("frequencyResponse")).toBool(false));
    } else {
        const QString remoteBrief = (kind == m_remoteConnection.value(QStringLiteral("currentKind")).toString())
                                        ? m_remoteConnection.value(QStringLiteral("brief")).toString()
                                        : QString();
        m_remoteFallbackLabel->setText(remoteBrief.isEmpty()
                                           ? tr("使用远端电脑已保存的连接参数")
                                           : tr("使用远端电脑已保存的参数（%1）").arg(remoteBrief));
    }
}

QJsonObject RemoteVelixPanel::collectRemoteKindParams(const QString &kind) const
{
    if (kind == QLatin1String("serial")) {
        return {
            {QStringLiteral("port"), selectedPortOf(m_remoteSerialPort)},
            {QStringLiteral("baud"), m_remoteSerialBaud->currentText().trimmed()},
            {QStringLiteral("options"), QJsonObject{
                {QStringLiteral("dataBits"), m_remoteSerialDataBits->currentData().toInt()},
                {QStringLiteral("parity"), m_remoteSerialParity->currentData().toString()},
                {QStringLiteral("stopBits"), m_remoteSerialStopBits->currentData().toInt()},
                {QStringLiteral("flowControl"), m_remoteSerialFlow->currentData().toString()},
            }},
        };
    }
    if (kind == QLatin1String("tcpClient")) {
        return {
            {QStringLiteral("host"), m_remoteTcpHost->text().trimmed()},
            {QStringLiteral("port"), m_remoteTcpPort->value()},
        };
    }
    if (kind == QLatin1String("tcpServer"))
        return {{QStringLiteral("port"), m_remoteTcpServerPort->value()}};
    if (kind == QLatin1String("udp")) {
        return {
            {QStringLiteral("localPort"), m_remoteUdpLocalPort->value()},
            {QStringLiteral("remoteHost"), m_remoteUdpHost->text().trimmed()},
            {QStringLiteral("remotePort"), m_remoteUdpPort->value()},
        };
    }
    if (kind == QLatin1String("websocket")) {
        return {
            {QStringLiteral("url"), m_remoteWsUrl->text().trimmed()},
            {QStringLiteral("sendAsText"), m_remoteWsFormat->currentData().toBool()},
        };
    }
    if (kind == QLatin1String("mqtt")) {
        return {
            {QStringLiteral("host"), m_remoteMqttHost->text().trimmed()},
            {QStringLiteral("port"), m_remoteMqttPort->value()},
            {QStringLiteral("subscribe"), m_remoteMqttSub->text().trimmed()},
            {QStringLiteral("publish"), m_remoteMqttPub->text().trimmed()},
        };
    }
    if (kind == QLatin1String("modbus")) {
        QJsonObject serial = m_remotePanelSettings.value(QStringLiteral("modbus")).toObject()
                                 .value(QStringLiteral("serial")).toObject();
        serial.insert(QStringLiteral("parity"), m_remoteModbusParity->currentData().toString());
        serial.insert(QStringLiteral("stopBits"), m_remoteModbusStopBits->currentData().toInt());
        bool ok = false;
        const int baud = m_remoteModbusBaud->currentText().trimmed().toInt(&ok);
        return {
            {QStringLiteral("mode"), m_remoteModbusMode->currentData().toString()},
            {QStringLiteral("port"), selectedPortOf(m_remoteModbusPort)},
            {QStringLiteral("baudRate"), ok && baud > 0 ? baud : 9600},
            {QStringLiteral("serial"), serial},
            {QStringLiteral("host"), m_remoteModbusHost->text().trimmed()},
            {QStringLiteral("tcpPort"), m_remoteModbusTcpPort->value()},
            {QStringLiteral("slave"), m_remoteModbusSlave->value()},
            {QStringLiteral("addressBase"), m_remoteModbusBase->currentData().toInt()},
            {QStringLiteral("intervalMs"), m_remoteModbusInterval->value()},
            {QStringLiteral("timeoutMs"), m_remoteModbusTimeout->value()},
        };
    }
    if (kind == QLatin1String("ssh")) {
        return {
            {QStringLiteral("host"), m_remoteSshHost->text().trimmed()},
            {QStringLiteral("port"), m_remoteSshPort->value()},
            {QStringLiteral("user"), m_remoteSshUser->text().trimmed()},
        };
    }
    if (kind == QLatin1String("can")) {
        bool ok = false;
        const int serialBaud = m_remoteCanSerialBaud->currentText().trimmed().toInt(&ok);
        return {
            {QStringLiteral("port"), selectedPortOf(m_remoteCanPort)},
            {QStringLiteral("serialBaud"), ok && serialBaud > 0 ? serialBaud : 115200},
            {QStringLiteral("bitrate"), m_remoteCanBitrate->currentData().toInt()},
            {QStringLiteral("listenOnly"), m_remoteCanListenOnly->isChecked()},
            {QStringLiteral("showFrames"), m_remoteCanShowFrames->isChecked()},
        };
    }
    if (kind == QLatin1String("canbus")) {
        return {
            {QStringLiteral("plugin"), m_remoteCanBusPlugin->text().trimmed()},
            {QStringLiteral("interface"), m_remoteCanBusInterface->text().trimmed()},
            {QStringLiteral("bitrate"), m_remoteCanBusBitrate->currentData().toInt()},
            {QStringLiteral("canFd"), m_remoteCanBusFd->isChecked()},
            {QStringLiteral("dataBitrate"), m_remoteCanBusDataBitrate->currentData().toInt()},
            {QStringLiteral("listenOnly"), m_remoteCanBusListenOnly->isChecked()},
            {QStringLiteral("showFrames"), m_remoteCanBusShowFrames->isChecked()},
        };
    }
    if (kind == QLatin1String("rtt")) {
        return {
            {QStringLiteral("device"), m_remoteRttDevice->text().trimmed()},
            {QStringLiteral("interface"), m_remoteRttInterface->currentData().toBool()
                                              ? QStringLiteral("swd") : QStringLiteral("jtag")},
            {QStringLiteral("speedKHz"), m_remoteRttSpeed->value()},
            {QStringLiteral("serialNumber"), m_remoteRttSerial->text().trimmed()},
            {QStringLiteral("controlBlock"), m_remoteRttControlBlock->text().trimmed()},
            {QStringLiteral("upBuffer"), m_remoteRttUpBuffer->value()},
        };
    }
    if (kind == QLatin1String("memory")) {
        return {
            {QStringLiteral("device"), m_remoteMemDevice->text().trimmed()},
            {QStringLiteral("interface"), m_remoteMemInterface->currentData().toBool()
                                              ? QStringLiteral("swd") : QStringLiteral("jtag")},
            {QStringLiteral("speedKHz"), m_remoteMemSpeed->value()},
            {QStringLiteral("serialNumber"), m_remoteMemSerial->text().trimmed()},
            {QStringLiteral("intervalMs"), m_remoteMemInterval->value()},
        };
    }
    if (kind == QLatin1String("simulated")) {
        return {
            {QStringLiteral("performance"), m_remoteSimPerf->isChecked()},
            {QStringLiteral("performanceRate"), m_remoteSimRate->value()},
            {QStringLiteral("performanceChannels"), m_remoteSimChannels->value()},
            {QStringLiteral("array"), m_remoteSimArray->isChecked()},
            {QStringLiteral("image"), m_remoteSimImage->isChecked()},
            {QStringLiteral("frequencyResponse"), m_remoteSimFreq->isChecked()},
        };
    }
    return {};
}

void RemoteVelixPanel::handleSnapshot(const QJsonObject &snapshot)
{
    if (!m_source->online() || m_source->isMirrorMode())
        return;

    const QJsonObject state = snapshot.value(QStringLiteral("state")).toObject();
    const QJsonObject connection = state.value(QStringLiteral("connection")).toObject();
    const QJsonObject protocol = state.value(QStringLiteral("protocol")).toObject();
    if (connection.isEmpty())
        return;

    const bool wasVisible = m_remoteGroup->isVisible();
    if (!wasVisible)
        m_remoteGroup->show();

    const QString prevStatus = m_remoteConnection.value(QStringLiteral("status")).toString();
    const QString prevSession = m_remoteConnection.value(QStringLiteral("session")).toString();
    const QString prevDesc = m_remoteConnection.value(QStringLiteral("description")).toString();
    const QString nextStatus = connection.value(QStringLiteral("status")).toString();
    const QString nextSession = connection.value(QStringLiteral("session")).toString();
    const QString nextDesc = connection.value(QStringLiteral("description")).toString();
    const bool statusChanged = (prevStatus != nextStatus || prevSession != nextSession || prevDesc != nextDesc);

    const bool writable = m_source->writable();
    const bool permissionChanged = (writable != m_remoteWritable);
    m_remoteWritable = writable;

    // 远端串口热插拔列表始终更新，保留用户当前选中或输入的串口路径
    const QJsonArray ports = connection.value(QStringLiteral("serialPorts")).toArray();
    if (ports != m_remoteSerialPorts || m_remoteConnection.isEmpty()) {
        m_remoteSerialPorts = ports;
        const QJsonObject ps = connection.value(QStringLiteral("panelSettings")).toObject();
        auto portFor = [&](const QString &k, const QComboBox *box) {
            return (m_remoteDirty && m_remoteKindBox->currentData().toString() == k)
                       ? selectedPortOf(box)
                       : ps.value(k).toObject().value(QStringLiteral("port")).toString();
        };
        fillPortCombo(m_remoteSerialPort, ports, portFor(QStringLiteral("serial"), m_remoteSerialPort));
        fillPortCombo(m_remoteModbusPort, ports, portFor(QStringLiteral("modbus"), m_remoteModbusPort));
        fillPortCombo(m_remoteCanPort, ports, portFor(QStringLiteral("can"), m_remoteCanPort));
    }

    // 远端可用连接方式列表
    const QJsonArray kinds = connection.value(QStringLiteral("availableKinds")).toArray();
    if (kinds != m_remoteConnection.value(QStringLiteral("availableKinds")).toArray() || m_remoteKindBox->count() == 0) {
        const QScopedValueRollback<bool> guard(m_syncingRemote, true);
        const QString prevKind = m_remoteKindBox->currentData().toString();
        m_remoteKindBox->clear();
        for (const QJsonValue &v : kinds) {
            const QJsonObject item = v.toObject();
            const QString key = item.value(QStringLiteral("kind")).toString();
            if (key.isEmpty() || key == QLatin1String("remoteVelix"))
                continue;
            m_remoteKindBox->addItem(item.value(QStringLiteral("title")).toString(key), key);
        }
        const int idx = m_remoteKindBox->findData(prevKind);
        if (idx >= 0)
            m_remoteKindBox->setCurrentIndex(idx);
    }

    // 远端解码协议下拉框
    if (!m_remotePending && protocol != m_remoteProtocol) {
        const QScopedValueRollback<bool> guard(m_syncingRemote, true);
        m_remoteProtocolBox->clear();
        for (const QJsonValue &v : protocol.value(QStringLiteral("available")).toArray()) {
            const QJsonObject item = v.toObject();
            m_remoteProtocolBox->addItem(item.value(QStringLiteral("label")).toString(),
                                         item.value(QStringLiteral("key")).toString());
        }
        selectByData(m_remoteProtocolBox, protocol.value(QStringLiteral("current")).toString());
        m_remoteProtocol = protocol;
    }

    const QJsonObject panelSettings = connection.value(QStringLiteral("panelSettings")).toObject();
    const bool firstLoad = m_remoteConnection.isEmpty();
    m_remoteConnection = connection;
    if (m_remoteGroupSelected && (prevSession != nextSession || prevStatus != nextStatus || permissionChanged))
        ++m_registerGeneration;
    m_remotePanelSettings = panelSettings;

    // 当远端状态切换或用户没有正在编辑时，将界面同步到远端当前连接方式与参数
    const bool editingIdle = isVisible() && m_remoteDirty && nextStatus == QLatin1String("disconnected")
                             && !statusChanged && !permissionChanged;
    if (!m_remotePending && (firstLoad || statusChanged || !editingIdle)) {
        m_remoteDirty = false;
        const QString remoteKind = connection.value(QStringLiteral("currentKind")).toString();
        {
            const QScopedValueRollback<bool> guard(m_syncingRemote, true);
            const int idx = m_remoteKindBox->findData(remoteKind);
            if (idx >= 0)
                m_remoteKindBox->setCurrentIndex(idx);
        }
        const QString shownKind = m_remoteKindBox->currentData().toString();
        selectRemoteParamPage(shownKind);
        loadRemoteKindParams(shownKind, panelSettings.value(shownKind).toObject());
    }

    refreshRemoteControls();
    syncRegisterPresetBox();
    if (!wasVisible)
        emit layoutSizeChanged();
    if (firstLoad || statusChanged)
        emit summaryChanged();
}

void RemoteVelixPanel::refreshRemoteControls()
{
    const QString status = m_remoteConnection.value(QStringLiteral("status")).toString();
    const bool connected = (status == QLatin1String("connected"));
    const bool connecting = (status == QLatin1String("connecting"));
    const bool idle = !connected && !connecting;
    const bool editable = m_remoteWritable && !m_remotePending;

    const QString desc = m_remoteConnection.value(QStringLiteral("description")).toString();
    const QString briefText = m_remoteConnection.value(QStringLiteral("brief")).toString();
    QString statusText;
    if (connected)
        statusText = desc.isEmpty() ? tr("已连接") : tr("已连接 · %1").arg(desc);
    else if (connecting)
        statusText = tr("正在连接…");
    else
        statusText = briefText.isEmpty() ? tr("未连接") : tr("未连接 · %1").arg(briefText);
    if (!m_remoteWritable)
        statusText += tr("（仅只读）");
    m_remoteStatusLabel->setText(statusText);

    const char *btnState = connected ? "connected" : (connecting ? "connecting" : "idle");
    m_remoteConnectButton->setText(connected ? tr("断开远端设备")
                                             : (connecting ? tr("取消连接") : tr("连接远端设备")));
    m_remoteConnectButton->setProperty("state", QString::fromLatin1(btnState));
    m_remoteConnectButton->setEnabled(editable && (connected || connecting || m_remoteKindBox->count() > 0));
    m_remoteConnectButton->setToolTip(
        m_remoteWritable ? tr("控制远端电脑连接或断开下位机")
                         : tr("远端 Velix 未开启「允许写入配置与控制设备」，当前仅支持查看"));
    Theme::repolish(m_remoteConnectButton);

    m_remoteKindBox->setEnabled(editable && idle);
    m_remoteProtocolBox->setEnabled(editable && m_remoteProtocolBox->count() > 0);

    // 串口端口与波特率连接后锁定，数据位/校验/停止位/流控连着也能即时修改
    m_remoteSerialPort->setEnabled(editable && idle);
    m_remoteSerialBaud->setEnabled(editable && idle);
    for (QComboBox *box : {m_remoteSerialDataBits, m_remoteSerialParity, m_remoteSerialStopBits, m_remoteSerialFlow})
        box->setEnabled(editable && (idle || connected));

    m_tcpClientPage->setEnabled(editable && idle);
    m_tcpServerPage->setEnabled(editable && idle);
    m_udpPage->setEnabled(editable && idle);
    m_wsPage->setEnabled(editable && idle);
    m_mqttPage->setEnabled(editable && idle);
    const bool modbusEditable = editable && idle;
    m_remoteModbusMode->setEnabled(modbusEditable);
    m_remoteModbusSlave->setEnabled(modbusEditable);
    m_remoteModbusBase->setEnabled(modbusEditable);
    m_remoteModbusRtuBox->setEnabled(modbusEditable);
    m_remoteModbusTcpBox->setEnabled(modbusEditable);
    m_remoteModbusInterval->setEnabled(modbusEditable);
    m_remoteModbusTimeout->setEnabled(modbusEditable);
    const bool regEnabled = !m_remoteGroupSelected || (editable && idle
                                 && remoteModbusSettings().value("points").isArray());
    m_registerButton->setEnabled(regEnabled);
    if (m_registerPresetBox)
        m_registerPresetBox->setEnabled(regEnabled);
    m_sshPage->setEnabled(editable && idle);
    m_canPage->setEnabled(editable && idle);
    m_canBusPage->setEnabled(editable && idle);
    m_remoteCanBusDataBitrate->setEnabled(editable && idle && m_remoteCanBusFd->isChecked());
    m_rttPage->setEnabled(editable && idle);
    m_memoryPage->setEnabled(editable && idle);
    m_simulatedPage->setEnabled(editable && idle);
}

void RemoteVelixPanel::setLocalModbusPresets(const QStringList &names, int activeIndex)
{
    m_localPresetNames = names;
    m_localPresetActive = activeIndex;
    if (!m_remoteGroupSelected)
        syncRegisterPresetBox();
}

void RemoteVelixPanel::syncRegisterPresetBox()
{
    if (!m_registerPresetBox)
        return;
    QStringList names;
    int active = 0;
    if (m_remoteGroupSelected) {
        const QJsonObject settings = remoteModbusSettings();
        const QJsonArray presets = settings.value(QStringLiteral("pointPresets")).toArray();
        for (const QJsonValue &entry : presets) {
            const QString n = entry.toObject().value(QStringLiteral("name")).toString().trimmed();
            if (!n.isEmpty())
                names.append(n);
        }
        if (names.isEmpty())
            names.append(tr("默认点表"));
        active = qBound(0, settings.value(QStringLiteral("activePointPreset")).toInt(0), names.size() - 1);
    } else {
        names = m_localPresetNames.isEmpty() ? QStringList{tr("默认点表")} : m_localPresetNames;
        active = qBound(0, m_localPresetActive, names.size() - 1);
    }
    const QSignalBlocker blocker(m_registerPresetBox);
    m_registerPresetBox->clear();
    for (int i = 0; i < names.size(); ++i)
        m_registerPresetBox->addItem(names.at(i), i);
    m_registerPresetBox->insertSeparator(m_registerPresetBox->count());
    m_registerPresetBox->addItem(tr("＋ 新建点表…"), -1);
    m_registerPresetBox->addItem(tr("复制当前点表…"), -2);
    m_registerPresetBox->addItem(tr("重命名…"), -3);
    const int deleteIdx = m_registerPresetBox->count();
    m_registerPresetBox->addItem(tr("删除当前点表"), -4);
    if (auto *model = qobject_cast<QStandardItemModel *>(m_registerPresetBox->model())) {
        if (auto *item = model->item(deleteIdx))
            item->setEnabled(names.size() > 1);
    }
    m_registerPresetBox->setCurrentIndex(active);
}

void RemoteVelixPanel::setRemoteGroup(bool remote)
{
    ++m_registerGeneration;
    m_remoteGroupSelected = remote;
    m_registerButton->setToolTip(remote ? tr("编辑服务端测点，需断开远端设备并允许写入")
                                        : tr("仅修改本机测点，不会发送到服务端"));
    m_registerButton->setText(remote ? tr("远端点表…") : tr("本地点表…"));
    syncRegisterPresetBox();
    refreshRemoteControls();
}

void RemoteVelixPanel::saveRemoteModbusPresets(const QJsonArray &presets, int activeIndex, const QJsonArray &activePoints)
{
    if (!m_remoteGroupSelected || !m_source->online() || !m_source->writable() || m_remotePending
        || m_remoteConnection.value("status").toString() != "disconnected") {
        emit message(tr("远端连接状态已变化，未保存点表"));
        syncRegisterPresetBox();
        return;
    }
    const QJsonObject original = remoteModbusSettings();
    QJsonObject expected;
    for (const char *key : {"session", "currentKind", "status"})
        expected.insert(key, m_remoteConnection.value(key));
    expected.insert("modbusPoints", original.value("points"));
    expected.insert("modbusBase", original.value("addressBase"));
    const QJsonObject modbusPatch{
        {"points", activePoints},
        {"pointPresets", presets},
        {"activePointPreset", activeIndex},
    };
    const QJsonObject args{{"action", "configure"}, {"kind", "modbus"},
                           {"settings", modbusPatch}, {"expected", expected}};
    m_remotePending = true;
    refreshRemoteControls();
    m_source->callTool("control_connection", args, [this](bool ok, const QString &output) {
        m_remotePending = false;
        emit message(ok ? tr("远端点表已更新") : tr("远端点表保存失败：%1").arg(output));
        refreshRemoteControls();
    });
}

void RemoteVelixPanel::saveRemotePoints(const QJsonArray &points, const QJsonObject &original, int generation)
{
    if (generation != m_registerGeneration || !m_remoteGroupSelected || !m_source->online()
        || !m_source->writable() || m_remotePending || original != remoteModbusSettings()
        || m_remoteConnection.value("status").toString() != "disconnected") {
        emit message(tr("远端连接或测点已变化，未保存，请重新打开点表"));
        return;
    }
    QJsonObject expected;
    for (const char *key : {"session", "currentKind", "status"})
        expected.insert(key, m_remoteConnection.value(key));
    expected.insert("modbusPoints", original.value("points"));
    expected.insert("modbusBase", original.value("addressBase"));
    QJsonArray presets = original.value(QStringLiteral("pointPresets")).toArray();
    const int active = qBound(0, original.value(QStringLiteral("activePointPreset")).toInt(0), qMax(0, presets.size() - 1));
    QJsonObject settingsPatch{{"points", points}};
    if (!presets.isEmpty()) {
        QJsonObject obj = presets.at(active).toObject();
        obj.insert(QStringLiteral("points"), points);
        presets[active] = obj;
        settingsPatch.insert(QStringLiteral("pointPresets"), presets);
        settingsPatch.insert(QStringLiteral("activePointPreset"), active);
    }
    const QJsonObject args{{"action", "configure"}, {"kind", "modbus"},
                           {"settings", settingsPatch}, {"expected", expected}};
    m_remotePending = true;
    refreshRemoteControls();
    m_source->callTool("control_connection", args, [this](bool ok, const QString &output) {
        m_remotePending = false;
        emit message(ok ? tr("远端点表已保存") : tr("远端点表保存失败：%1").arg(output));
        refreshRemoteControls();
    });
}

void RemoteVelixPanel::submitRemoteConnectionToggle()
{
    if (!m_source->writable() || m_remotePending || m_remoteConnection.isEmpty())
        return;

    const QString status = m_remoteConnection.value(QStringLiteral("status")).toString();
    const bool idle = (status != QLatin1String("connected") && status != QLatin1String("connecting"));

    QJsonObject args;
    if (!idle) {
        args.insert(QStringLiteral("action"), QStringLiteral("disconnect"));
    } else {
        const QString kind = m_remoteKindBox->currentData().toString();
        const QJsonObject current = collectRemoteKindParams(kind);
        const QJsonObject baseline = m_remotePanelSettings.value(kind).toObject();
        const QJsonObject patch = diffObject(current, baseline);
        args.insert(QStringLiteral("action"), QStringLiteral("connect"));
        args.insert(QStringLiteral("kind"), kind);
        if (!patch.isEmpty())
            args.insert(QStringLiteral("settings"), patch);
        const QString proto = m_remoteProtocolBox->currentData().toString();
        if (!proto.isEmpty() && proto != m_remoteProtocol.value(QStringLiteral("current")).toString())
            args.insert(QStringLiteral("protocol"), proto);
    }

    QJsonObject expected;
    for (const char *k : {"session", "currentKind", "status"})
        expected.insert(QLatin1String(k), m_remoteConnection.value(QLatin1String(k)));
    args.insert(QStringLiteral("expected"), expected);

    m_remotePending = true;
    m_remoteDirty = false;
    refreshRemoteControls();
    m_source->callTool(QStringLiteral("control_connection"), args, [this](bool ok, const QString &output) {
        m_remotePending = false;
        if (!ok && !output.isEmpty())
            emit message(tr("控制远端设备失败：%1").arg(output));
        refreshRemoteControls();
    });
}

void RemoteVelixPanel::submitRemoteSerialOptions()
{
    if (!m_source->writable() || m_remotePending || m_remoteConnection.isEmpty())
        return;
    const QJsonObject opts = collectRemoteKindParams(QStringLiteral("serial")).value(QStringLiteral("options")).toObject();
    QJsonObject args{
        {QStringLiteral("action"), QStringLiteral("configure")},
        {QStringLiteral("kind"), QStringLiteral("serial")},
        {QStringLiteral("settings"), QJsonObject{{QStringLiteral("options"), opts}}},
    };
    m_remotePending = true;
    refreshRemoteControls();
    m_source->callTool(QStringLiteral("control_connection"), args, [this](bool ok, const QString &output) {
        m_remotePending = false;
        m_remoteDirty = false;
        if (!ok && !output.isEmpty())
            emit message(tr("修改远端串口参数失败：%1").arg(output));
        refreshRemoteControls();
    });
}

void RemoteVelixPanel::submitRemoteProtocol()
{
    if (!m_source->writable() || m_remotePending || m_remoteConnection.isEmpty())
        return;
    const QString proto = m_remoteProtocolBox->currentData().toString();
    if (proto.isEmpty())
        return;
    m_remotePending = true;
    refreshRemoteControls();
    m_source->callTool(QStringLiteral("control_connection"),
                       QJsonObject{{QStringLiteral("action"), QStringLiteral("set_protocol")},
                                   {QStringLiteral("protocol"), proto}},
                       [this](bool ok, const QString &output) {
                           m_remotePending = false;
                           m_remoteProtocol = {};
                           if (!ok && !output.isEmpty())
                               emit message(tr("切换远端协议失败：%1").arg(output));
                           refreshRemoteControls();
                       });
}
