#include "ui/transferoptionseditor.h"

#include "comm/programmer.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QDir>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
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
    , m_erase(new QCheckBox(tr("整片擦除"), this))
    , m_verify(new QCheckBox(tr("写入后校验"), this))
    , m_go(new QCheckBox(tr("写入后运行"), this))
    , m_tool(new QComboBox(this))
    , m_programRow(new QWidget(this))
    , m_program(new QLineEdit(this))
    , m_device(new QLineEdit(this))
    , m_interface(new QLineEdit(this))
    , m_speed(new QSpinBox(this))
    , m_arguments(new QLineEdit(this))
    , m_toolHint(new QLabel(this))
{
    m_protocol->addItem(tr("YMODEM"), int(TransferOptions::Protocol::Ymodem));
    m_protocol->addItem(tr("XMODEM-1K"), int(TransferOptions::Protocol::Xmodem1K));
    m_protocol->addItem(tr("XMODEM"), int(TransferOptions::Protocol::Xmodem));
    m_protocol->addItem(tr("原样发送"), int(TransferOptions::Protocol::Raw));
    m_protocol->addItem(tr("STM32 串口 ISP(芯片自带 Bootloader)"), int(TransferOptions::Protocol::Stm32Isp));
    m_protocol->addItem(tr("外部烧录工具(J-Link / ST-Link / OpenOCD / USB DFU)"), int(TransferOptions::Protocol::Programmer));

    // 外部烧录工具：调厂家 / 开源工具的命令行，不走串口
    m_tool->addItem(tr("J-Link(SEGGER J-Link Commander)"), int(TransferOptions::Tool::JLink));
    m_tool->addItem(tr("ST-Link(STM32CubeProgrammer)"), int(TransferOptions::Tool::StLink));
    m_tool->addItem(tr("OpenOCD"), int(TransferOptions::Tool::OpenOcd));
    m_tool->addItem(tr("USB DFU(dfu-util)"), int(TransferOptions::Tool::Dfu));
    m_tool->addItem(tr("自定义命令"), int(TransferOptions::Tool::Custom));
    m_program->setPlaceholderText(tr("空着：在常见安装位置和 PATH 里找"));
    auto *browse = new QPushButton(tr("选择…"), m_programRow);
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择烧录工具"), m_program->text());
        if (!path.isEmpty())
            m_program->setText(path);
    });
    auto *programLayout = new QHBoxLayout(m_programRow);
    programLayout->setContentsMargins(0, 0, 0, 0);
    programLayout->addWidget(m_program, 1);
    programLayout->addWidget(browse);
    m_speed->setRange(1, 100000);
    m_speed->setSuffix(QStringLiteral(" kHz"));
    m_speed->setValue(4000);
    m_arguments->setPlaceholderText(QStringLiteral("write \"${file}\" ${address}"));
    m_arguments->setToolTip(tr("${file} 换成固件文件的路径，${address} 换成上面的地址"));
    m_toolHint->setProperty("role", "hint");
    m_toolHint->setWordWrap(true);
    connect(m_tool, &QComboBox::currentIndexChanged, this, &TransferOptionsEditor::refresh);
    for (QLineEdit *edit : {m_program, m_device, m_interface, m_arguments})
        connect(edit, &QLineEdit::textChanged, this, &TransferOptionsEditor::changed);
    connect(m_speed, &QSpinBox::valueChanged, this, &TransferOptionsEditor::changed);
    m_protocol->setToolTip(tr("设备进入接收状态后持续发送 'C'：使用 XMODEM 或 YMODEM\n"
                              "设备直接接收原始字节：使用原样发送\n"
                              "STM32 芯片中尚无程序或无自有 Bootloader：将 BOOT0 拉高后复位进入系统 Bootloader，"
                              "使用 STM32 串口 ISP(串口须设为偶校验 8E1)"));
    m_address->setText(QStringLiteral("0x08000000"));
    m_address->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("0[xX][0-9a-fA-F]{1,8}")), this));
    m_address->setToolTip(tr("固件写到哪：一般是 Flash 开头 0x08000000；带自己 Bootloader 的写到应用区"));
    m_erase->setChecked(true);
    m_verify->setChecked(true);
    m_go->setChecked(true);
    m_erase->setToolTip(tr("写入前擦除整片 Flash(芯片中原有的程序和数据将全部清除)"));
    m_go->setToolTip(tr("写入完成后从上述地址开始运行，无需拔除 BOOT0 再复位"));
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
    m_interval->setToolTip(tr("设备处理速度不足(例如需写入 Flash)时调大"));

    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->addRow(tr("传输协议"), m_protocol);
    m_form->addRow(tr("握手超时"), m_handshake);
    m_form->addRow(tr("块大小"), m_chunk);
    m_form->addRow(tr("块间隔"), m_interval);
    m_form->addRow(tr("工具"), m_tool);
    m_form->addRow(tr("工具路径"), m_programRow);
    m_form->addRow(tr("芯片 / 目标"), m_device);
    m_form->addRow(tr("接口"), m_interface);
    m_form->addRow(tr("速度"), m_speed);
    m_form->addRow(tr("参数"), m_arguments);
    m_form->addRow(QString(), m_toolHint);
    m_form->addRow(tr("起始地址"), m_address);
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
    m_tool->setCurrentIndex(qMax(0, m_tool->findData(int(options.tool))));
    m_program->setText(options.program);
    m_device->setText(options.device);
    m_interface->setText(options.interfaceName);
    m_speed->setValue(options.speedKHz);
    m_arguments->setText(options.arguments);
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
    options.tool = TransferOptions::Tool(m_tool->currentData().toInt());
    options.program = m_program->text().trimmed();
    options.device = m_device->text().trimmed();
    options.interfaceName = m_interface->text().trimmed();
    options.speedKHz = m_speed->value();
    options.arguments = m_arguments->text();
    return options;
}

void TransferOptionsEditor::refresh()
{
    const auto protocol = TransferOptions::Protocol(m_protocol->currentData().toInt());
    const bool raw = protocol == TransferOptions::Protocol::Raw;
    const bool isp = protocol == TransferOptions::Protocol::Stm32Isp;
    const bool programmer = protocol == TransferOptions::Protocol::Programmer;
    const auto tool = TransferOptions::Tool(m_tool->currentData().toInt());
    m_form->setRowVisible(m_handshake, !raw && !programmer);
    m_form->setRowVisible(m_address, isp || programmer);
    m_form->setRowVisible(m_ispChecks, isp || programmer);
    m_form->setRowVisible(m_tool, programmer);
    m_form->setRowVisible(m_programRow, programmer);
    const bool needsDevice = tool == TransferOptions::Tool::JLink || tool == TransferOptions::Tool::OpenOcd
                             || tool == TransferOptions::Tool::Dfu;
    const bool needsInterface = tool != TransferOptions::Tool::Dfu && tool != TransferOptions::Tool::Custom;
    m_form->setRowVisible(m_device, programmer && needsDevice);
    m_form->setRowVisible(m_interface, programmer && needsInterface);
    m_form->setRowVisible(m_speed, programmer && (tool == TransferOptions::Tool::JLink || tool == TransferOptions::Tool::StLink));
    m_form->setRowVisible(m_arguments, programmer && tool == TransferOptions::Tool::Custom);
    m_form->setRowVisible(m_toolHint, programmer);
    m_go->setText(programmer ? tr("写入后复位运行") : tr("写入后运行"));
    if (programmer) {
        switch (tool) {
        case TransferOptions::Tool::JLink:
            m_device->setPlaceholderText(tr("芯片型号，例如 STM32F407VG(跟 J-Flash 里选的一样)"));
            m_interface->setPlaceholderText(QStringLiteral("SWD"));
            break;
        case TransferOptions::Tool::StLink:
            m_interface->setPlaceholderText(QStringLiteral("SWD"));
            break;
        case TransferOptions::Tool::OpenOcd:
            m_device->setPlaceholderText(QStringLiteral("target/stm32f4x.cfg"));
            m_interface->setPlaceholderText(QStringLiteral("interface/stlink.cfg"));
            break;
        case TransferOptions::Tool::Dfu:
            m_device->setPlaceholderText(tr("VID:PID，例如 0483:df11(仅连接一个设备时可留空)"));
            break;
        case TransferOptions::Tool::Custom:
            break;
        }
        const QString found = tool == TransferOptions::Tool::Custom || !m_program->text().trimmed().isEmpty()
                                  ? QString()
                                  : ProgrammerTransfer::findProgram(tool);
        static const char *const installs[] = {
            QT_TR_NOOP("SEGGER「J-Link Software and Documentation Pack」"),
            QT_TR_NOOP("ST 的 STM32CubeProgrammer"),
            QT_TR_NOOP("OpenOCD(macOS：brew install open-ocd)"),
            QT_TR_NOOP("dfu-util(macOS：brew install dfu-util)"),
        };
        QString hint;
        if (tool == TransferOptions::Tool::Custom)
            hint = tr("支持任意命令行烧录工具：在上方「工具路径」中选择程序，参数中的 ${file}、${address} 会自动替换为实际值。");
        else if (!m_program->text().trimmed().isEmpty())
            hint = tr("使用上方指定的工具路径。");
        else if (found.isEmpty())
            hint = tr("未找到工具：请先安装 %1，或在「工具路径」中手动选择。").arg(tr(installs[int(tool)]));
        else
            hint = tr("已找到：%1").arg(QDir::toNativeSeparators(found));
        m_toolHint->setText(hint + tr("\n无需串口连接即可烧录。.hex / .elf 文件自带地址信息，无需填写起始地址。"));
    }
    m_handshake->setToolTip(isp ? tr("最多等多久芯片应答同步字节 0x7F(BOOT0 没拉高时一直不回)")
                                : tr("开始传之前最多等多久接收方发 'C'"));
    m_form->setRowVisible(m_chunk, raw);
    m_form->setRowVisible(m_interval, raw);
    emit changed();
}
