#include "ui/connection/canbuspanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QHash>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

namespace {

// 驱动插件的名字 → 给人看的
QString pluginLabel(const QString &plugin)
{
    static const QHash<QString, QString> names{
        {QStringLiteral("peakcan"), QStringLiteral("PEAK PCAN")},
        {QStringLiteral("vectorcan"), QStringLiteral("Vector")},
        {QStringLiteral("socketcan"), QStringLiteral("SocketCAN (Linux)")},
        {QStringLiteral("systeccan"), QStringLiteral("SYS TEC")},
        {QStringLiteral("tinycan"), QStringLiteral("MHS TinyCAN")},
        {QStringLiteral("passthrucan"), QStringLiteral("J2534 PassThru")},
        {QStringLiteral("virtualcan"), QCoreApplication::translate("CanBusPanel", "虚拟 CAN(本机试用)")},
    };
    return names.value(plugin, plugin);
}

} // namespace

CanBusPanel::CanBusPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new CanBusSource(this))
    , m_plugin(new QComboBox(this))
    , m_interface(new QComboBox(this))
    , m_refresh(new QPushButton(tr("刷新"), this))
    , m_bitrate(new QComboBox(this))
    , m_canFd(new QCheckBox(QStringLiteral("CAN FD"), this))
    , m_dataBitrate(new QComboBox(this))
    , m_listenOnly(new QCheckBox(tr("仅监听"), this))
    , m_showFrames(new QCheckBox(tr("终端列出每帧"), this))
    , m_layer(new QComboBox(this))
    , m_dbc(new QLabel(this))
    , m_chooseDbc(new QPushButton(tr("选择 .dbc…"), this))
    , m_clearDbc(new QPushButton(tr("清除"), this))
{
    for (const QString &plugin : CanBusSource::plugins())
        m_plugin->addItem(pluginLabel(plugin), plugin);
    m_plugin->setToolTip(tr("CAN 卡的驱动。厂家的驱动要先装好(PCAN-Basic、Vector XL Driver Library……)；"
                            "「虚拟 CAN」是本机几个程序之间互发，没有硬件时试用"));
    m_interface->setEditable(true);
    m_interface->setMinimumWidth(110);
    m_interface->setToolTip(tr("通道：PCAN 为 usb0、usb1……，SocketCAN 为 can0，虚拟 CAN 可任意填写(两端一致即可互通)"));
    for (int kbps : {10, 20, 50, 100, 125, 250, 500, 800, 1000})
        m_bitrate->addItem(tr("%1 kbps").arg(kbps), kbps);
    m_bitrate->setCurrentIndex(m_bitrate->findData(500));
    for (int kbps : {1000, 2000, 4000, 5000, 8000})
        m_dataBitrate->addItem(tr("数据段 %1 kbps").arg(kbps), kbps);
    m_dataBitrate->setCurrentIndex(m_dataBitrate->findData(2000));
    m_canFd->setToolTip(tr("CAN FD：一帧最多 64 字节，数据段可以更快。卡和总线都要支持"));
    m_listenOnly->setToolTip(tr("只听不发：接到正在跑的车 / 设备上，上位机不往总线上发报文"));
    m_showFrames->setToolTip(tr("选择 .dbc 后终端默认不显示原始报文(总线繁忙时会大量刷屏)。勾选后同时显示"));
    m_layer->addItem(tr("不解析"), QStringLiteral("none"));
    m_layer->addItem(QStringLiteral("CANopen"), QStringLiteral("canopen"));
    m_layer->addItem(QStringLiteral("J1939"), QStringLiteral("j1939"));
    m_layer->setToolTip(tr("终端列出的每帧后面写上它在这种协议里是什么"));
    m_dbc->setProperty("role", "note");
    m_dbc->setWordWrap(true);

    connect(m_plugin, &QComboBox::currentIndexChanged, this, [this] {
        refreshInterfaces(QString());
        emit summaryChanged();
    });
    connect(m_refresh, &QPushButton::clicked, this, [this] { refreshInterfaces(m_interface->currentText()); });
    connect(m_interface, &QComboBox::currentTextChanged, this, &ConnectionPanel::summaryChanged);
    connect(m_bitrate, &QComboBox::currentIndexChanged, this, &ConnectionPanel::summaryChanged);
    connect(m_canFd, &QCheckBox::toggled, m_dataBitrate, &QWidget::setEnabled);
    connect(m_chooseDbc, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 .dbc 文件"), m_dbcPath, tr("CAN 数据库 (*.dbc);;所有文件 (*)"));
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

    auto *first = new QHBoxLayout;
    first->setSpacing(8);
    first->addWidget(new QLabel(tr("驱动"), this));
    first->addWidget(m_plugin, 1);
    first->addWidget(m_interface);
    first->addWidget(m_refresh);
    auto *second = new QHBoxLayout;
    second->setSpacing(8);
    second->addWidget(m_bitrate);
    second->addWidget(m_canFd);
    second->addWidget(m_dataBitrate);
    second->addWidget(m_listenOnly);
    second->addStretch(1);
    auto *third = new QHBoxLayout;
    third->setSpacing(8);
    third->addWidget(m_showFrames);
    third->addWidget(m_layer);
    third->addStretch(1);
    auto *fourth = new QHBoxLayout;
    fourth->setSpacing(8);
    fourth->addWidget(m_dbc, 1);
    fourth->addWidget(m_clearDbc);
    fourth->addWidget(m_chooseDbc);
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setVerticalSpacing(8);
    grid->addLayout(first, 0, 0);
    grid->addLayout(second, 1, 0);
    grid->addLayout(third, 2, 0);
    grid->addLayout(fourth, 3, 0);

    m_dataBitrate->setEnabled(false);
    refreshInterfaces(QString());
    updateDbcLabel();
}

DataSource *CanBusPanel::source() const
{
    return m_source;
}

void CanBusPanel::refreshInterfaces(const QString &keep)
{
    const QSignalBlocker blocker(m_interface);
    m_interface->clear();
    for (const QString &name : CanBusSource::interfaces(m_plugin->currentData().toString()))
        m_interface->addItem(name);
    if (!keep.isEmpty() && m_interface->findText(keep) < 0)
        m_interface->addItem(keep);
    if (!keep.isEmpty())
        m_interface->setCurrentText(keep);
    else if (m_interface->count() == 0 && m_plugin->currentData().toString() == QLatin1String("virtualcan"))
        m_interface->setCurrentText(QStringLiteral("can0"));
}

CanBusSource::Config CanBusPanel::config() const
{
    CanBusSource::Config config;
    config.plugin = m_plugin->currentData().toString();
    config.interfaceName = m_interface->currentText().trimmed();
    config.bitrateKbps = m_bitrate->currentData().toInt();
    config.canFd = m_canFd->isChecked();
    config.dataBitrateKbps = m_dataBitrate->currentData().toInt();
    config.listenOnly = m_listenOnly->isChecked();
    config.dbcPath = m_dbcPath;
    config.showFrames = m_showFrames->isChecked();
    config.layer = m_layer->currentData().toString();
    return config;
}

bool CanBusPanel::open(QString *error)
{
    const CanBusSource::Config current = config();
    if (current.plugin.isEmpty()) {
        *error = tr("没有可用的 CAN 驱动插件");
        return false;
    }
    if (current.interfaceName.isEmpty()) {
        *error = tr("先选通道(没看到的话插好卡、装好驱动后点「刷新」)");
        return false;
    }
    return m_source->open(current, error);
}

void CanBusPanel::setConnected(bool connected)
{
    for (QWidget *widget : std::initializer_list<QWidget *>{m_plugin, m_interface, m_refresh, m_bitrate, m_canFd, m_listenOnly,
                                                            m_showFrames, m_layer, m_chooseDbc, m_clearDbc})
        widget->setEnabled(!connected);
    m_dataBitrate->setEnabled(!connected && m_canFd->isChecked());
}

QJsonObject CanBusPanel::saveSettings() const
{
    return config().toJson();
}

void CanBusPanel::loadSettings(const QJsonObject &settings)
{
    const CanBusSource::Config c = CanBusSource::Config::fromJson(settings);
    const int plugin = m_plugin->findData(c.plugin);
    if (plugin >= 0)
        m_plugin->setCurrentIndex(plugin);
    refreshInterfaces(c.interfaceName);
    m_bitrate->setCurrentIndex(qMax(0, m_bitrate->findData(c.bitrateKbps)));
    m_canFd->setChecked(c.canFd);
    m_dataBitrate->setCurrentIndex(qMax(0, m_dataBitrate->findData(c.dataBitrateKbps)));
    m_listenOnly->setChecked(c.listenOnly);
    m_showFrames->setChecked(c.showFrames);
    m_layer->setCurrentIndex(qMax(0, m_layer->findData(c.layer)));
    m_dbcPath = c.dbcPath;
    updateDbcLabel();
}

QString CanBusPanel::brief() const
{
    const CanBusSource::Config c = config();
    return tr("%1 %2 · %3 kbps").arg(pluginLabel(c.plugin), c.interfaceName).arg(c.bitrateKbps);
}

void CanBusPanel::updateDbcLabel()
{
    if (m_dbcPath.isEmpty()) {
        m_dbc->setText(tr("没选 .dbc：每帧一行「123#DEADBEEF」显示在终端；发报文也这么写"));
        m_clearDbc->hide();
        return;
    }
    m_clearDbc->show();
    m_dbc->setText(QFileInfo::exists(m_dbcPath) ? tr(".dbc：%1(信号按它变成通道)").arg(QDir::toNativeSeparators(m_dbcPath))
                                                : tr(".dbc：%1 不存在了，重新选").arg(QDir::toNativeSeparators(m_dbcPath)));
}
