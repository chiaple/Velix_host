#include "ui/transferoptionseditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QRegularExpressionValidator>
#include <QFormLayout>
#include <QSpinBox>

TransferOptionsEditor::TransferOptionsEditor(QWidget *parent)
    : QWidget(parent)
    , m_form(new QFormLayout(this))
    , m_protocol(new QComboBox(this))
    , m_handshake(new QSpinBox(this))
    , m_chunk(new QSpinBox(this))
    , m_interval(new QSpinBox(this))
    , m_address(new QLineEdit(this))
    , m_erase(new QCheckBox(tr("先整片擦除"), this))
    , m_verify(new QCheckBox(tr("写完读回来校验"), this))
    , m_go(new QCheckBox(tr("最后运行"), this))
{
    m_protocol->addItem(tr("YMODEM"), int(TransferOptions::Protocol::Ymodem));
    m_protocol->addItem(tr("XMODEM-1K"), int(TransferOptions::Protocol::Xmodem1K));
    m_protocol->addItem(tr("XMODEM"), int(TransferOptions::Protocol::Xmodem));
    m_protocol->addItem(tr("原样发送"), int(TransferOptions::Protocol::Raw));
    m_protocol->addItem(tr("STM32 串口 ISP(芯片自带 Bootloader)"), int(TransferOptions::Protocol::Stm32Isp));
    m_protocol->setToolTip(tr("设备进入接收状态后一直发 'C'：用 XMODEM 或 YMODEM\n"
                              "设备直接收原始字节：用原样发送\n"
                              "STM32 芯片里还没有程序 / 没有自己的 Bootloader：BOOT0 拉高复位进系统 Bootloader，"
                              "用 STM32 串口 ISP(串口要设成偶校验 8E1)"));
    m_address->setText(QStringLiteral("0x08000000"));
    m_address->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("0[xX][0-9a-fA-F]{1,8}")), this));
    m_address->setToolTip(tr("固件写到哪：一般是 Flash 开头 0x08000000；带自己 Bootloader 的写到应用区"));
    m_erase->setChecked(true);
    m_verify->setChecked(true);
    m_go->setChecked(true);
    m_erase->setToolTip(tr("写之前把整片 Flash 擦掉(芯片里原来的程序、数据都没了)"));
    m_go->setToolTip(tr("写完从上面的地址开始运行，不用拔 BOOT0 再复位"));
    auto *ispChecks = new QWidget(this);
    auto *ispLayout = new QHBoxLayout(ispChecks);
    ispLayout->setContentsMargins(0, 0, 0, 0);
    ispLayout->addWidget(m_erase);
    ispLayout->addWidget(m_verify);
    ispLayout->addWidget(m_go);
    ispLayout->addStretch();
    m_ispChecks = ispChecks;

    m_handshake->setRange(1, 600);
    m_handshake->setSuffix(tr(" 秒"));
    m_handshake->setToolTip(tr("开始传之前最多等多久接收方发 'C'"));
    m_chunk->setRange(1, 65536);
    m_chunk->setSuffix(tr(" 字节"));
    m_interval->setRange(0, 10000);
    m_interval->setSuffix(QStringLiteral(" ms"));
    m_interval->setToolTip(tr("设备处理不过来(比如要写 Flash)时调大"));

    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->addRow(tr("传输方式"), m_protocol);
    m_form->addRow(tr("等接收方"), m_handshake);
    m_form->addRow(tr("每块"), m_chunk);
    m_form->addRow(tr("块间隔"), m_interval);
    m_form->addRow(tr("写到地址"), m_address);
    m_form->addRow(QString(), m_ispChecks);

    connect(m_protocol, &QComboBox::currentIndexChanged, this, &TransferOptionsEditor::refresh);
    for (QSpinBox *spin : {m_handshake, m_chunk, m_interval})
        connect(spin, &QSpinBox::valueChanged, this, &TransferOptionsEditor::changed);
    connect(m_address, &QLineEdit::textChanged, this, &TransferOptionsEditor::changed);
    for (QCheckBox *box : {m_erase, m_verify, m_go})
        connect(box, &QCheckBox::toggled, this, &TransferOptionsEditor::changed);

    setValue(TransferOptions());
}

void TransferOptionsEditor::setValue(const TransferOptions &options)
{
    m_protocol->setCurrentIndex(qMax(0, m_protocol->findData(int(options.protocol))));
    m_handshake->setValue(qMax(1, options.handshakeTimeoutMs / 1000));
    m_chunk->setValue(options.chunkSize);
    m_interval->setValue(options.intervalMs);
    m_address->setText(QStringLiteral("0x%1").arg(options.address, 8, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")));
    m_erase->setChecked(options.erase);
    m_verify->setChecked(options.verify);
    m_go->setChecked(options.go);
    refresh();
}

TransferOptions TransferOptionsEditor::value() const
{
    TransferOptions options;
    options.protocol = TransferOptions::Protocol(m_protocol->currentData().toInt());
    options.handshakeTimeoutMs = m_handshake->value() * 1000;
    options.chunkSize = m_chunk->value();
    options.intervalMs = m_interval->value();
    bool ok = false;
    const quint32 address = m_address->text().mid(2).toUInt(&ok, 16);
    if (ok)
        options.address = address;
    options.erase = m_erase->isChecked();
    options.verify = m_verify->isChecked();
    options.go = m_go->isChecked();
    return options;
}

void TransferOptionsEditor::refresh()
{
    const auto protocol = TransferOptions::Protocol(m_protocol->currentData().toInt());
    const bool raw = protocol == TransferOptions::Protocol::Raw;
    const bool isp = protocol == TransferOptions::Protocol::Stm32Isp;
    m_form->setRowVisible(m_handshake, !raw);
    m_form->setRowVisible(m_address, isp);
    m_form->setRowVisible(m_ispChecks, isp);
    m_handshake->setToolTip(isp ? tr("最多等多久芯片应答同步字节 0x7F(BOOT0 没拉高时一直不回)")
                                : tr("开始传之前最多等多久接收方发 'C'"));
    m_form->setRowVisible(m_chunk, raw);
    m_form->setRowVisible(m_interval, raw);
    emit changed();
}
