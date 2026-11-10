#include "ui/connection/serialpanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QToolButton>

#include <algorithm>

#include "comm/serialsource.h"
#include "ui/serialsettingsdialog.h"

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

} // namespace

SerialPanel::SerialPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_serial(new SerialSource(this))
    , m_portBox(new QComboBox(this))
    , m_refreshButton(new QPushButton(tr("刷新"), this))
    , m_baudBox(new QComboBox(this))
    , m_settingsButton(new QToolButton(this))
{
    m_portBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // 可编辑：列表里没有的串口(socat 建的虚拟串口 /dev/ttys003 这类)可以直接输入路径
    m_portBox->setEditable(true);
    m_portBox->setInsertPolicy(QComboBox::NoInsert);  // 输入的不加进列表，下次刷新照样按系统里有的列
    m_portBox->setToolTip(tr("选一个串口，或者直接输入串口路径(比如虚拟串口 /dev/ttys003)"));

    // 可编辑：列表外的波特率直接输入
    m_baudBox->setEditable(true);
    m_baudBox->addItems({"2000000", "1000000", "921600", "460800", "115200", "57600", "38400", "19200", "9600"});

    // ⚙：除波特率以外的参数(数据位、校验、停止位、流控)，和 DTR / RTS 两根控制线
    m_settingsButton->setObjectName(QStringLiteral("settingsButton"));
    m_settingsButton->setText(QStringLiteral("⚙"));

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_portBox);  // 前面的「连接方式」下拉框已经写着「串口」，这里不再重复
    layout->addWidget(m_refreshButton);
    layout->addSpacing(8);
    layout->addWidget(new QLabel(tr("波特率"), this));
    layout->addWidget(m_baudBox);
    layout->addWidget(m_settingsButton);
    layout->addStretch();  // 面板比内容宽时，空白留在最右边

    connect(m_refreshButton, &QPushButton::clicked, this, &SerialPanel::refreshPorts);
    connect(m_settingsButton, &QToolButton::clicked, this, &SerialPanel::openSettings);
    refreshPorts();
    setConnected(false);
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
    // 串口连接中不能换串口和波特率
    m_portBox->setEnabled(!connected);
    m_baudBox->setEnabled(!connected);
    m_refreshButton->setEnabled(!connected);
    m_settingsButton->setToolTip(tr("串口设置：数据位、校验、停止位、流控、DTR / RTS\n现在：%1").arg(m_options.summary()));
}

QJsonObject SerialPanel::saveSettings() const
{
    return {{"port", selectedPort()}, {"baud", m_baudBox->currentText()}, {"options", m_options.toJson()}};
}

void SerialPanel::loadSettings(const QJsonObject &settings)
{
    if (settings.contains("baud"))
        m_baudBox->setCurrentText(settings.value("baud").toString());
    m_options = SerialOptions::fromJson(settings.value("options").toObject());
    const QString savedPort = settings.value("port").toString();
    const int port = m_portBox->findData(savedPort);
    if (port >= 0)
        m_portBox->setCurrentIndex(port);
    else if (!savedPort.isEmpty())
        m_portBox->setEditText(savedPort);  // 上次手动输入的串口路径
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
    fillPorts(m_portBox, selectedPort());
}

void SerialPanel::fillPorts(QComboBox *box, const QString &previous)
{
    box->clear();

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
        box->addItem(text, info.portName());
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

void SerialPanel::openSettings()
{
    SerialSettingsDialog dialog(m_options, m_serial, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    m_options = dialog.options();
    if (!m_serial->setOptions(m_options))  // 串口开着就当场生效
        emit message(tr("串口参数没改成功，断开重新连接试试"));
    setConnected(m_serial->isOpen());
    emit summaryChanged();  // 状态栏、⚙ 的提示里写着现在的参数
}

QString SerialPanel::brief() const
{
    const QString port = selectedPort();
    return tr("%1 · %2").arg(port.isEmpty() ? tr("没选端口") : port, m_baudBox->currentText().trimmed());
}
