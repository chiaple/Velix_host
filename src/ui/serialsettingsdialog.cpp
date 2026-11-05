#include "ui/serialsettingsdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>

#include "comm/serialsource.h"
#include "ui/helptext.h"

namespace {

// 下拉框里每一项背后存枚举值(转成 int)，选中哪项一读就知道
void select(QComboBox *box, int value)
{
    box->setCurrentIndex(qMax(0, box->findData(value)));
}

} // namespace

SerialSettingsDialog::SerialSettingsDialog(const SerialOptions &options, SerialSource *serial, QWidget *parent)
    : QDialog(parent)
    , m_serial(serial)
    , m_dataBits(new QComboBox(this))
    , m_parity(new QComboBox(this))
    , m_stopBits(new QComboBox(this))
    , m_flow(new QComboBox(this))
    , m_dtr(new QCheckBox(tr("DTR"), this))
    , m_rts(new QCheckBox(tr("RTS"), this))
    , m_lineHint(new QLabel(this))
{
    setWindowTitle(tr("串口设置"));

    for (int bits : {8, 7, 6, 5})
        m_dataBits->addItem(QString::number(bits), bits);
    m_parity->addItem(tr("无 (N)"), int(QSerialPort::NoParity));
    m_parity->addItem(tr("偶校验 (E)"), int(QSerialPort::EvenParity));
    m_parity->addItem(tr("奇校验 (O)"), int(QSerialPort::OddParity));
    m_parity->addItem(tr("固定 1 (Mark)"), int(QSerialPort::MarkParity));
    m_parity->addItem(tr("固定 0 (Space)"), int(QSerialPort::SpaceParity));
    m_stopBits->addItem(QStringLiteral("1"), int(QSerialPort::OneStop));
    m_stopBits->addItem(QStringLiteral("1.5"), int(QSerialPort::OneAndHalfStop));
    m_stopBits->addItem(QStringLiteral("2"), int(QSerialPort::TwoStop));
    m_flow->addItem(tr("无"), int(QSerialPort::NoFlowControl));
    m_flow->addItem(tr("硬件 (RTS/CTS)"), int(QSerialPort::HardwareControl));
    m_flow->addItem(tr("软件 (XON/XOFF)"), int(QSerialPort::SoftwareControl));
    m_flow->setToolTip(tr("设备那边没开流控就选「无」，选错了会收发不了"));

    select(m_dataBits, int(options.dataBits));
    select(m_parity, int(options.parity));
    select(m_stopBits, int(options.stopBits));
    select(m_flow, int(options.flowControl));

    // DTR / RTS：点一下马上改电平。改不了(没连接、虚拟串口、硬件流控时的 RTS)就弹回去
    m_dtr->setToolTip(tr("勾上是拉高(有效)。有的板子把 DTR 接到复位脚，拉一下就复位"));
    m_rts->setToolTip(tr("勾上是拉高(有效)。硬件流控时 RTS 归串口自己管，不能手动改"));
    connect(m_dtr, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_serial->setDtr(on))
            refreshLines();
    });
    connect(m_rts, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_serial->setRts(on))
            refreshLines();
    });
    m_lineHint->setProperty("role", "note");
    m_lineHint->setWordWrap(true);
    HelpText::attach(m_lineHint);

    auto *lines = new QHBoxLayout;
    lines->addWidget(m_dtr);
    lines->addWidget(m_rts);
    lines->addStretch();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel
                                             | QDialogButtonBox::RestoreDefaults, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    QPushButton *defaults = buttons->button(QDialogButtonBox::RestoreDefaults);
    defaults->setText(tr("恢复 8N1"));
    connect(defaults, &QPushButton::clicked, this, [this] {
        const SerialOptions standard;
        select(m_dataBits, int(standard.dataBits));
        select(m_parity, int(standard.parity));
        select(m_stopBits, int(standard.stopBits));
        select(m_flow, int(standard.flowControl));
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *form = new QFormLayout(this);
    form->addRow(tr("数据位"), m_dataBits);
    form->addRow(tr("校验"), m_parity);
    form->addRow(tr("停止位"), m_stopBits);
    form->addRow(tr("流控"), m_flow);
    form->addRow(tr("控制线"), lines);
    form->addRow(m_lineHint);
    form->addRow(buttons);
    setMinimumWidth(360);

    refreshLines();
}

SerialOptions SerialSettingsDialog::options() const
{
    SerialOptions options;
    options.dataBits = QSerialPort::DataBits(m_dataBits->currentData().toInt());
    options.parity = QSerialPort::Parity(m_parity->currentData().toInt());
    options.stopBits = QSerialPort::StopBits(m_stopBits->currentData().toInt());
    options.flowControl = QSerialPort::FlowControl(m_flow->currentData().toInt());
    return options;
}

void SerialSettingsDialog::refreshLines()
{
    const bool open = m_serial->isOpen();
    const bool hardwareFlow = open && m_serial->options().flowControl == QSerialPort::HardwareControl;
    // QSignalBlocker：按串口现在的状态设勾选框时不触发 toggled，免得又去改一遍电平
    const QSignalBlocker blockDtr(m_dtr);
    const QSignalBlocker blockRts(m_rts);
    m_dtr->setEnabled(open);
    m_rts->setEnabled(open && !hardwareFlow);
    m_dtr->setChecked(m_serial->dtr());
    m_rts->setChecked(m_serial->rts());
    m_lineHint->setText(open ? tr("DTR / RTS 点一下马上生效，不用保存。虚拟串口(socat)没有这两根线，点了会弹回去")
                             : tr("连上串口后才能改 DTR / RTS"));
}
