#include "ui/connection/canpanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

#include "ui/connection/serialpanel.h"

CanPanel::CanPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new SlcanSource(this))
    , m_port(new QComboBox(this))
    , m_refresh(new QPushButton(tr("刷新"), this))
    , m_serialBaud(new QComboBox(this))
    , m_bitrate(new QComboBox(this))
    , m_listenOnly(new QCheckBox(tr("仅监听"), this))
    , m_showFrames(new QCheckBox(tr("终端列出每帧"), this))
    , m_layer(new QComboBox(this))
    , m_dbc(new QLabel(this))
    , m_chooseDbc(new QPushButton(tr("选择 .dbc…"), this))
    , m_clearDbc(new QPushButton(tr("清除"), this))
{
    m_port->setEditable(true);
    m_port->setMinimumWidth(170);
    m_port->setToolTip(tr("USB-CAN 适配器的虚拟串口(CANable、USBtin 这类走 SLCAN 协议的)"));
    for (int baud : {115200, 230400, 460800, 921600, 1000000, 2000000})
        m_serialBaud->addItem(QString::number(baud), baud);
    m_serialBaud->setToolTip(tr("适配器串口的波特率。CANable 等 USB 虚拟串口不使用此项，可任选；"
                                "经 USB 转串口连接的 SLCAN 模块请按模块说明填写"));
    for (int kbps : {10, 20, 50, 100, 125, 250, 500, 800, 1000})
        m_bitrate->addItem(tr("%1 kbps").arg(kbps), kbps);
    m_bitrate->setCurrentIndex(m_bitrate->findData(500));
    m_bitrate->setToolTip(tr("CAN 总线波特率，要跟总线上的设备一样"));
    m_listenOnly->setToolTip(tr("只听不发：不应答 ACK，接到正在跑的车 / 设备上不影响总线。只听时不能发报文"));
    m_showFrames->setToolTip(tr("选择 .dbc 后信号转换为通道，终端默认不显示原始报文(总线繁忙时会大量刷屏)。勾选后同时显示"));
    m_layer->addItem(tr("不解析"), QStringLiteral("none"));
    m_layer->addItem(QStringLiteral("CANopen"), QStringLiteral("canopen"));
    m_layer->addItem(QStringLiteral("J1939"), QStringLiteral("j1939"));
    m_layer->setToolTip(tr("终端列出的每帧后面写上它在这种协议里是什么：CANopen 的 NMT / PDO / SDO / 心跳 / EMCY，"
                           "J1939 的 PGN、源地址，转速、车速、水温这些直接算出来"));
    m_dbc->setProperty("role", "note");
    m_dbc->setWordWrap(true);
    m_chooseDbc->setToolTip(tr("选 CAN 数据库(.dbc)：报文里的信号按它换算成物理值，变成通道画波形"));
    connect(m_refresh, &QPushButton::clicked, this, [this] { SerialPanel::fillPorts(m_port, m_port->currentData().toString()); });
    connect(m_chooseDbc, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 .dbc 文件"), m_dbcPath,
                                                          tr("CAN 数据库 (*.dbc);;所有文件 (*)"));
        if (!path.isEmpty()) {
            m_dbcPath = path;
            updateDbcLabel();
            emit summaryChanged();
        }
    });
    connect(m_clearDbc, &QPushButton::clicked, this, [this] {
        m_dbcPath.clear();
        updateDbcLabel();
        emit summaryChanged();
    });
    connect(m_port, &QComboBox::currentIndexChanged, this, &ConnectionPanel::summaryChanged);
    connect(m_bitrate, &QComboBox::currentIndexChanged, this, &ConnectionPanel::summaryChanged);

    auto *first = new QHBoxLayout;
    first->setSpacing(8);
    first->addWidget(new QLabel(tr("串口"), this));
    first->addWidget(m_port, 1);
    first->addWidget(m_refresh);
    first->addWidget(m_serialBaud);
    auto *second = new QHBoxLayout;
    second->setSpacing(8);
    second->addWidget(new QLabel(tr("CAN"), this));
    second->addWidget(m_bitrate);
    second->addWidget(m_listenOnly);
    second->addWidget(m_showFrames);
    second->addWidget(m_layer);
    second->addStretch(1);
    auto *third = new QHBoxLayout;
    third->setSpacing(8);
    third->addWidget(m_dbc, 1);
    third->addWidget(m_clearDbc);
    third->addWidget(m_chooseDbc);
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setVerticalSpacing(8);
    grid->addLayout(first, 0, 0);
    grid->addLayout(second, 1, 0);
    grid->addLayout(third, 2, 0);

    SerialPanel::fillPorts(m_port, QString());
    updateDbcLabel();
}

DataSource *CanPanel::source() const
{
    return m_source;
}

SlcanSource::Config CanPanel::config() const
{
    SlcanSource::Config config;
    config.port = m_port->currentData().toString().isEmpty() ? m_port->currentText().trimmed() : m_port->currentData().toString();
    config.serialBaud = m_serialBaud->currentData().toInt();
    config.bitrateKbps = m_bitrate->currentData().toInt();
    config.listenOnly = m_listenOnly->isChecked();
    config.dbcPath = m_dbcPath;
    config.showFrames = m_showFrames->isChecked();
    config.layer = m_layer->currentData().toString();
    return config;
}

bool CanPanel::open(QString *error)
{
    const SlcanSource::Config current = config();
    if (current.port.isEmpty()) {
        *error = tr("先选适配器的串口");
        return false;
    }
    return m_source->open(current, error);
}

void CanPanel::setConnected(bool connected)
{
    for (QWidget *widget : std::initializer_list<QWidget *>{m_port, m_refresh, m_serialBaud, m_bitrate, m_listenOnly,
                                                            m_showFrames, m_layer, m_chooseDbc, m_clearDbc})
        widget->setEnabled(!connected);
}

QJsonObject CanPanel::saveSettings() const
{
    const SlcanSource::Config c = config();
    return {{"port", c.port}, {"serialBaud", c.serialBaud}, {"bitrate", c.bitrateKbps},
            {"listenOnly", c.listenOnly}, {"dbc", c.dbcPath}, {"showFrames", c.showFrames}, {"layer", c.layer}};
}

void CanPanel::loadSettings(const QJsonObject &settings)
{
    SerialPanel::fillPorts(m_port, settings.value("port").toString());
    const int baud = m_serialBaud->findData(settings.value("serialBaud").toInt(115200));
    m_serialBaud->setCurrentIndex(baud >= 0 ? baud : 0);
    const int bitrate = m_bitrate->findData(settings.value("bitrate").toInt(500));
    m_bitrate->setCurrentIndex(bitrate >= 0 ? bitrate : m_bitrate->findData(500));
    m_listenOnly->setChecked(settings.value("listenOnly").toBool(false));
    m_showFrames->setChecked(settings.value("showFrames").toBool(false));
    m_layer->setCurrentIndex(qMax(0, m_layer->findData(settings.value("layer").toString(QStringLiteral("none")))));
    m_dbcPath = settings.value("dbc").toString();
    updateDbcLabel();
}

QString CanPanel::brief() const
{
    const SlcanSource::Config c = config();
    return tr("%1 · %2 kbps").arg(c.port.isEmpty() ? tr("没选端口") : c.port).arg(c.bitrateKbps);
}

QString CanPanel::channelLayout() const
{
    return m_dbcPath;
}

void CanPanel::updateDbcLabel()
{
    if (m_dbcPath.isEmpty()) {
        m_dbc->setText(tr("没选 .dbc：每帧一行「123#DEADBEEF」显示在终端；发报文也这么写"));
        m_clearDbc->hide();
        return;
    }
    m_clearDbc->show();
    m_dbc->setText(QFileInfo::exists(m_dbcPath)
                       ? tr(".dbc：%1(信号按它变成通道)").arg(QDir::toNativeSeparators(m_dbcPath))
                       : tr(".dbc：%1 不存在了，重新选").arg(QDir::toNativeSeparators(m_dbcPath)));
}
