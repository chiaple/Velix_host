#include "ui/connection/remotevelixpanel.h"

#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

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

} // namespace

RemoteVelixPanel::RemoteVelixPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new RemoteVelixSource(this))
    , m_url(new QLineEdit(QStringLiteral("http://192.168.1.100:27410"), this))
    , m_token(new QLineEdit(this))
    , m_interval(new QSpinBox(this))
{
    m_url->setMinimumWidth(240);
    m_url->setPlaceholderText(QStringLiteral("http://192.168.1.100:27410"));
    m_url->setToolTip(tr("远端 Velix 开启「远程控制与 MCP 服务」后的地址"));

    m_token->setEchoMode(QLineEdit::Password);
    m_token->setPlaceholderText(tr("远端访问令牌（仅本机可留空）"));
    m_token->setToolTip(tr("与远端 Velix「设置 → 远程控制」里设置的访问令牌一致"));

    m_interval->setRange(30, 5000);
    m_interval->setSingleStep(50);
    m_interval->setValue(100);
    m_interval->setSuffix(tr(" ms"));
    m_interval->setToolTip(tr("按帧号连续拉取样本和日志的间隔，不改变采样率"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(10);

    auto *topGrid = new QGridLayout;
    topGrid->setHorizontalSpacing(8);
    topGrid->setVerticalSpacing(8);
    topGrid->addWidget(new QLabel(tr("远端地址"), this), 0, 0);
    topGrid->addWidget(m_url, 0, 1, 1, 3);
    topGrid->addWidget(new QLabel(tr("访问令牌"), this), 1, 0);
    topGrid->addWidget(m_token, 1, 1);
    topGrid->addWidget(new QLabel(tr("拉取间隔"), this), 1, 2);
    topGrid->addWidget(m_interval, 1, 3);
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

    // 7. 其余桌面专用连接方式（Modbus / CAN / J-Link / SSH / 模拟数据等）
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
}

DataSource *RemoteVelixPanel::source() const
{
    return m_source;
}

void RemoteVelixPanel::setEndpoint(const QString &url, const QString &authToken, int intervalMs)
{
    m_url->setText(url.trimmed());
    m_token->setText(authToken.trimmed());
    m_interval->setValue(qBound(30, intervalMs, 5000));
}

bool RemoteVelixPanel::open(QString *error)
{
    return m_source->open(m_url->text(), m_token->text(), m_interval->value(), error);
}

void RemoteVelixPanel::setConnected(bool connected)
{
    m_url->setEnabled(!connected);
    m_token->setEnabled(!connected);
    m_interval->setEnabled(!connected);
    if (!connected)
        clearRemoteDeviceState();
}

QJsonObject RemoteVelixPanel::saveSettings() const
{
    // 令牌不写入明文布局/导出，仅保留地址与间隔
    return {
        {QStringLiteral("url"), m_url->text().trimmed()},
        {QStringLiteral("intervalMs"), m_interval->value()},
    };
}

void RemoteVelixPanel::loadSettings(const QJsonObject &settings)
{
    m_url->setText(settings.value(QStringLiteral("url")).toString(m_url->text()));
    m_interval->setValue(qBound(30, settings.value(QStringLiteral("intervalMs")).toInt(100), 5000));
}

QString RemoteVelixPanel::brief() const
{
    const QUrl url = RemoteVelixSource::normalizeBaseUrl(m_url->text());
    if (!url.isValid())
        return m_url->text().trimmed();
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

QString RemoteVelixPanel::selectedRemoteSerialPort() const
{
    const int idx = m_remoteSerialPort->findText(m_remoteSerialPort->currentText());
    return idx >= 0 ? m_remoteSerialPort->itemData(idx).toString() : m_remoteSerialPort->currentText().trimmed();
}

void RemoteVelixPanel::fillRemoteSerialPorts(const QJsonArray &ports, const QString &preferred)
{
    const QSignalBlocker blocker(m_remoteSerialPort);
    m_remoteSerialPort->clear();
    for (const QJsonValue &v : ports) {
        const QJsonObject p = v.toObject();
        m_remoteSerialPort->addItem(p.value(QStringLiteral("label")).toString(),
                                    p.value(QStringLiteral("port")).toString());
    }
    const int idx = m_remoteSerialPort->findData(preferred);
    if (idx >= 0)
        m_remoteSerialPort->setCurrentIndex(idx);
    else if (!preferred.isEmpty())
        m_remoteSerialPort->setEditText(preferred);
    else if (m_remoteSerialPort->count() > 0)
        m_remoteSerialPort->setCurrentIndex(0);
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
            {QStringLiteral("port"), selectedRemoteSerialPort()},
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
        const QString keepPort = m_remoteDirty
                                     ? selectedRemoteSerialPort()
                                     : connection.value(QStringLiteral("panelSettings"))
                                           .toObject()
                                           .value(QStringLiteral("serial"))
                                           .toObject()
                                           .value(QStringLiteral("port"))
                                           .toString();
        fillRemoteSerialPorts(ports, keepPort);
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
