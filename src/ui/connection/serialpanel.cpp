#include "ui/connection/serialpanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QJsonArray>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>

#include "comm/serialsource.h"

namespace {

// 串口排序：数字越小越靠前
//   0  USB 转串口(CH340、CP210x、FTDI 这类，有厂商 ID 或名字里带 usb)，最可能是要连的板子
//   1  其他
//   2  蓝牙虚拟串口、macOS 的 debug-console 这类系统自带的，基本不会是要连的设备
int portRank(const QSerialPortInfo &info)
{
    const QString name = info.portName();
    if (name.contains(QLatin1String("Bluetooth"), Qt::CaseInsensitive)
        || name.contains(QLatin1String("debug-console"), Qt::CaseInsensitive))
        return 2;
    if (info.hasVendorIdentifier() || name.contains(QLatin1String("usb"), Qt::CaseInsensitive))
        return 0;
    return 1;
}

// 下拉框里每一项背后存枚举值(转成 int)，选中哪项一读就知道
void select(QComboBox *box, int value)
{
    box->setCurrentIndex(qMax(0, box->findData(value)));
}

} // namespace

SerialPanel::SerialPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_serial(new SerialSource(this))
    , m_portBox(new QComboBox(this))
    , m_refreshButton(new QPushButton(tr("刷新"), this))
    , m_baudBox(new QComboBox(this))
    , m_dataBits(new QComboBox(this))
    , m_parity(new QComboBox(this))
    , m_stopBits(new QComboBox(this))
    , m_flow(new QComboBox(this))
    , m_dtr(new QCheckBox(tr("DTR"), this))
    , m_rts(new QCheckBox(tr("RTS"), this))
    , m_standard(new QPushButton(tr("恢复 8N1"), this))
{
    m_portBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // 可编辑：列表里没有的串口(socat 建的虚拟串口 /dev/ttys003 这类)可以直接输入路径
    m_portBox->setEditable(true);
    m_portBox->setInsertPolicy(QComboBox::NoInsert);  // 输入的不加进列表，下次刷新照样按系统里有的列
    m_portBox->setToolTip(tr("选择串口，或直接输入串口路径(例如虚拟串口 /dev/ttys003)"));

    // 可编辑：列表外的波特率直接输入
    m_baudBox->setEditable(true);
    m_baudBox->addItems({"2000000", "1000000", "921600", "460800", "115200", "57600", "38400", "19200", "9600"});

    // 除波特率以外的参数：原来在 ⚙ 打开的「串口设置」窗口里，现在直接摆在卡片上
    for (int bits : {8, 7, 6, 5})
        m_dataBits->addItem(QString::number(bits), bits);
    m_parity->addItem(tr("无 (N)"), int(QSerialPort::NoParity));
    m_parity->addItem(tr("偶 (E)"), int(QSerialPort::EvenParity));
    m_parity->addItem(tr("奇 (O)"), int(QSerialPort::OddParity));
    m_parity->addItem(tr("固定 1 (Mark)"), int(QSerialPort::MarkParity));
    m_parity->addItem(tr("固定 0 (Space)"), int(QSerialPort::SpaceParity));
    m_stopBits->addItem(QStringLiteral("1"), int(QSerialPort::OneStop));
    m_stopBits->addItem(QStringLiteral("1.5"), int(QSerialPort::OneAndHalfStop));
    m_stopBits->addItem(QStringLiteral("2"), int(QSerialPort::TwoStop));
    m_flow->addItem(tr("无"), int(QSerialPort::NoFlowControl));
    m_flow->addItem(tr("RTS/CTS"), int(QSerialPort::HardwareControl));
    m_flow->addItem(tr("XON/XOFF"), int(QSerialPort::SoftwareControl));
    m_flow->setToolTip(tr("设备那边没开流控就选「无」，选错了会收发不了"));
    for (QComboBox *box : {m_dataBits, m_parity, m_stopBits, m_flow})
        connect(box, &QComboBox::currentIndexChanged, this, &SerialPanel::optionsEdited);
    m_standard->setProperty("size", "small");
    m_standard->setToolTip(tr("8 个数据位、无校验、1 个停止位、无流控：绝大多数设备都是这个"));
    connect(m_standard, &QPushButton::clicked, this, [this] {
        m_options = SerialOptions();
        showOptions();
        optionsEdited();
    });

    // DTR / RTS：点一下马上改电平。改不了(没连接、虚拟串口、硬件流控时的 RTS)就弹回去
    m_dtr->setToolTip(tr("勾选表示拉高(有效)。部分开发板将 DTR 接至复位引脚，拉高一次即可复位。连接后可用"));
    m_rts->setToolTip(tr("勾选表示拉高(有效)。启用硬件流控时 RTS 由串口自动控制，不可手动修改。连接后可用"));
    connect(m_dtr, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_serial->setDtr(on))
            refreshLines();
    });
    connect(m_rts, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_serial->setRts(on))
            refreshLines();
    });

    // 第一行：端口、刷新、波特率(跟以前一样)；下面两行四个参数，最后一行控制线
    auto *top = new QHBoxLayout;
    top->setSpacing(8);
    top->addWidget(m_portBox, 1);  // 前面的「连接方式」下拉框已经写着「串口」，这里不再重复
    top->addWidget(m_refreshButton);
    top->addSpacing(8);
    top->addWidget(new QLabel(tr("波特率"), this));
    top->addWidget(m_baudBox);

    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);
    grid->addWidget(new QLabel(tr("数据位"), this), 0, 0);
    grid->addWidget(m_dataBits, 0, 1);
    grid->addWidget(new QLabel(tr("校验"), this), 0, 2);
    grid->addWidget(m_parity, 0, 3);
    grid->addWidget(new QLabel(tr("停止位"), this), 1, 0);
    grid->addWidget(m_stopBits, 1, 1);
    grid->addWidget(new QLabel(tr("流控"), this), 1, 2);
    grid->addWidget(m_flow, 1, 3);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);

    auto *lines = new QHBoxLayout;
    lines->setSpacing(12);
    lines->addWidget(new QLabel(tr("控制线"), this));
    lines->addWidget(m_dtr);
    lines->addWidget(m_rts);
    lines->addStretch(1);
    lines->addWidget(m_standard);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    layout->addLayout(top);
    layout->addLayout(grid);
    layout->addLayout(lines);
    layout->addLayout(staticQueryRow());
    connect(m_portBox, &QComboBox::currentTextChanged, this, [this] {
        m_staticQuery->setChecked(false);
    });

    connect(m_refreshButton, &QPushButton::clicked, this, &SerialPanel::refreshPorts);
    // 串口打开 / 关上时控制线的勾跟着变(连上时 DTR / RTS 是串口原来的状态，不去动它)
    connect(m_serial, &DataSource::opened, this, &SerialPanel::refreshLines);
    connect(m_serial, &DataSource::closed, this, &SerialPanel::refreshLines);
    refreshPorts();
    showOptions();
    setConnected(false);
}

void SerialPanel::showOptions()
{
    const QSignalBlocker blockData(m_dataBits);
    const QSignalBlocker blockParity(m_parity);
    const QSignalBlocker blockStop(m_stopBits);
    const QSignalBlocker blockFlow(m_flow);
    select(m_dataBits, int(m_options.dataBits));
    select(m_parity, int(m_options.parity));
    select(m_stopBits, int(m_options.stopBits));
    select(m_flow, int(m_options.flowControl));
}

void SerialPanel::optionsEdited()
{
    m_options.dataBits = QSerialPort::DataBits(m_dataBits->currentData().toInt());
    m_options.parity = QSerialPort::Parity(m_parity->currentData().toInt());
    m_options.stopBits = QSerialPort::StopBits(m_stopBits->currentData().toInt());
    m_options.flowControl = QSerialPort::FlowControl(m_flow->currentData().toInt());
    if (!m_serial->setOptions(m_options))  // 串口开着就当场生效
        emit message(tr("串口参数修改失败，请断开后重新连接"));
    refreshLines();         // 流控换成 / 换掉硬件流控，RTS 能不能点跟着变
    emit summaryChanged();  // 状态栏写着现在的参数
}

void SerialPanel::refreshLines()
{
    const bool open = m_serial->isOpen();
    const bool hardwareFlow = open && m_serial->options().flowControl == QSerialPort::HardwareControl;
    // 按串口现在的状态设勾选框时不触发 toggled，免得又去改一遍电平
    const QSignalBlocker blockDtr(m_dtr);
    const QSignalBlocker blockRts(m_rts);
    m_dtr->setEnabled(open);
    m_rts->setEnabled(open && !hardwareFlow);
    m_dtr->setChecked(open && m_serial->dtr());
    m_rts->setChecked(open && m_serial->rts());
}

DataSource *SerialPanel::source() const
{
    return m_serial;
}

bool SerialPanel::open(QString *error)
{
    const QString port = selectedPort();
    if (port.isEmpty()) {
        *error = tr("没有可用的串口");
        return false;
    }
    bool ok = false;
    const qint32 baud = m_baudBox->currentText().toInt(&ok);
    if (!ok || baud <= 0) {
        *error = tr("波特率无效");
        return false;
    }
    return m_serial->open(port, baud, m_options);  // 打不开时 SerialSource 自己发 errorOccurred 说原因
}

void SerialPanel::setConnected(bool connected)
{
    // 串口连接中不能换串口和波特率；数据位这些连着也能改，当场生效
    m_portBox->setEnabled(!connected);
    m_baudBox->setEnabled(!connected);
    m_refreshButton->setEnabled(!connected);
    setQueryConnected(connected);
    refreshLines();
}

QJsonObject SerialPanel::saveSettings() const
{
    return {{"port", selectedPort()}, {"baud", m_baudBox->currentText()}, {"options", m_options.toJson()},
            {"queryStaticOnConnect", m_staticQuery->isChecked()}, {"staticQueryCommand", m_queryCommand->text()}};
}

void SerialPanel::loadSettings(const QJsonObject &settings)
{
    if (settings.contains("baud"))
        m_baudBox->setCurrentText(settings.value("baud").toString());
    m_options = SerialOptions::fromJson(settings.value("options").toObject());
    showOptions();
    const QString savedPort = settings.value("port").toString();
    const int port = m_portBox->findData(savedPort);
    if (port >= 0)
        m_portBox->setCurrentIndex(port);
    else if (!savedPort.isEmpty())
        m_portBox->setEditText(savedPort);  // 上次手动输入的串口路径
    loadQuerySettings(settings, !savedPort.isEmpty() && selectedPort() == savedPort);
    setConnected(m_serial->isOpen());
    emit summaryChanged();
}

QString SerialPanel::summary() const
{
    return m_options.summary();
}

QString SerialPanel::selectedPort() const
{
    return portOf(m_portBox);
}

QString SerialPanel::portOf(const QComboBox *box)
{
    // 编辑框里的文字跟列表里某一项一样：用那一项背后的端口名(显示的文字带着"(USB-SERIAL CH340)"这类说明)
    const int index = box->findText(box->currentText());
    return index >= 0 ? box->itemData(index).toString() : box->currentText().trimmed();
}

void SerialPanel::refreshPorts()
{
    const auto previous = selectedPort();
    const bool query = m_staticQuery->isChecked();
    fillPorts(m_portBox, previous);
    m_staticQuery->setChecked(query && !previous.isEmpty() && previous == selectedPort());
}

QJsonArray SerialPanel::availablePorts()
{
    QJsonArray result;
    QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    // stable_sort：同一类里保持系统原来的顺序；比较规则用 lambda 现写
    std::stable_sort(ports.begin(), ports.end(), [](const QSerialPortInfo &a, const QSerialPortInfo &b) {
        return portRank(a) < portRank(b);
    });

    for (const QSerialPortInfo &info : ports) {
#ifdef Q_OS_MACOS
        // macOS 上同一个设备会出现 tty.* 和 cu.* 两项，主动连接惯例用 cu.*，只列这个
        if (info.portName().startsWith(QLatin1String("tty.")))
            continue;
#endif
        QString text = info.portName();
        if (!info.description().isEmpty())
            text += QStringLiteral("  (%1)").arg(info.description());

        // 下拉框每一项存两样东西：显示的文字，和背后的数据(真正的端口名)
        result.append(QJsonObject{{"label", text}, {"port", info.portName()}});
    }
    return result;
}

void SerialPanel::fillPorts(QComboBox *box, const QString &previous)
{
    box->setProperty("serialPortSelector", true);
    const QVariant remote = box->property("desktopPorts");
    const auto ports = remote.isValid() ? remote.toJsonArray() : availablePorts();
    box->clear();
    for (const auto &v : ports) {
        const auto port = v.toObject();
        box->addItem(port.value("label").toString(), port.value("port").toString());
    }

    // 刷新前选中的串口还在的话，保持选中它；手动输入的(列表里没有)保留输入的文字；都没有就选排在最前面的
    const int index = box->findData(previous);
    if (index >= 0)
        box->setCurrentIndex(index);
    else if (!previous.isEmpty())
        box->setEditText(previous);
    else
        box->setCurrentIndex(0);
}

QString SerialPanel::brief() const
{
    const QString port = selectedPort();
    return tr("%1 · %2").arg(port.isEmpty() ? tr("没选端口") : port, m_baudBox->currentText().trimmed());
}
