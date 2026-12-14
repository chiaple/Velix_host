#include "ui/modbuscommandeditor.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSpinBox>

namespace {

bool isTypeName(const QString &text)
{
    static const QStringList names = {QStringLiteral("uint16"), QStringLiteral("int16"), QStringLiteral("uint32"),
                                      QStringLiteral("int32"), QStringLiteral("float32"), QStringLiteral("hex")};
    return names.contains(text);
}

bool isOrderName(const QString &text)
{
    return text == QLatin1String("abcd") || text == QLatin1String("cdab");
}

}  // namespace

bool ModbusCommandEditor::split(const QString &command, Parts *out)
{
    QStringList tokens = command.trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    static const QStringList ops = {QStringLiteral("W"), QStringLiteral("W05"), QStringLiteral("W06"),
                                    QStringLiteral("W15"), QStringLiteral("W16"), QStringLiteral("R01"),
                                    QStringLiteral("R02"), QStringLiteral("R03"), QStringLiteral("R04")};
    if (tokens.isEmpty())
        return false;
    Parts parts;
    QString op = tokens.takeFirst().toUpper();
    if (op == QLatin1String("R"))
        op = QStringLiteral("R03");  // R 不写功能码按保持寄存器读
    if (!ops.contains(op))
        return false;
    parts.op = op;
    if (!tokens.isEmpty() && tokens.first().startsWith(QLatin1Char('@'))) {
        bool ok = false;
        parts.slave = tokens.takeFirst().mid(1).toInt(&ok);
        if (!ok || parts.slave < 0 || parts.slave > 247)
            return false;
    }
    if (tokens.isEmpty())
        return false;
    parts.target = tokens.takeFirst();
    const bool write = op.startsWith(QLatin1Char('W'));
    if (write) {
        if (tokens.isEmpty())
            return false;
        parts.value = tokens.takeFirst();
    } else if (!tokens.isEmpty()) {
        bool ok = false;
        const int count = tokens.first().toInt(&ok);
        if (ok) {
            parts.count = count;
            tokens.removeFirst();
        }
    }
    for (const QString &token : std::as_const(tokens)) {
        const QString lower = token.toLower();
        if (isTypeName(lower) && parts.type.isEmpty())
            parts.type = lower;
        else if (isOrderName(lower) && parts.order.isEmpty())
            parts.order = lower;
        else
            return false;
    }
    *out = parts;
    return true;
}

QString ModbusCommandEditor::join(const Parts &parts)
{
    QStringList tokens = {parts.op};
    if (parts.slave >= 0)
        tokens << QStringLiteral("@%1").arg(parts.slave);
    tokens << (parts.target.isEmpty() ? QStringLiteral("40001") : parts.target);
    if (parts.op.startsWith(QLatin1Char('W')))
        tokens << (parts.value.isEmpty() ? QStringLiteral("${value}") : parts.value);
    else if (parts.count > 1)
        tokens << QString::number(parts.count);
    if (!parts.type.isEmpty())
        tokens << parts.type;
    if (!parts.order.isEmpty())
        tokens << parts.order;
    return tokens.join(QLatin1Char(' '));
}

ModbusCommandEditor::ModbusCommandEditor(QWidget *parent)
    : QWidget(parent)
    , m_op(new QComboBox(this))
    , m_slave(new QSpinBox(this))
    , m_target(new QComboBox(this))
    , m_value(new QLineEdit(this))
    , m_count(new QSpinBox(this))
    , m_type(new QComboBox(this))
    , m_order(new QComboBox(this))
{
    m_op->setObjectName(QStringLiteral("modbusOp"));
    m_op->addItem(tr("写入(自动选择功能码)"), QStringLiteral("W"));
    m_op->addItem(tr("写单个寄存器 (06)"), QStringLiteral("W06"));
    m_op->addItem(tr("写多个寄存器 (16)"), QStringLiteral("W16"));
    m_op->addItem(tr("写单个线圈 (05)"), QStringLiteral("W05"));
    m_op->addItem(tr("写多个线圈 (15)"), QStringLiteral("W15"));
    m_op->addItem(tr("读保持寄存器 (03)"), QStringLiteral("R03"));
    m_op->addItem(tr("读输入寄存器 (04)"), QStringLiteral("R04"));
    m_op->addItem(tr("读线圈 (01)"), QStringLiteral("R01"));
    m_op->addItem(tr("读离散输入 (02)"), QStringLiteral("R02"));

    m_slave->setObjectName(QStringLiteral("modbusSlave"));
    m_slave->setRange(-1, 247);
    m_slave->setValue(-1);
    m_slave->setSpecialValueText(tr("连接设置"));
    m_slave->setPrefix(tr("站号 "));
    m_slave->setToolTip(tr("「连接设置」表示使用 Modbus 连接中设置的站号；0 为广播，只能写入"));

    m_target->setObjectName(QStringLiteral("modbusTarget"));
    m_target->setEditable(true);
    setPoints({});
    m_target->setMinimumWidth(180);

    m_value->setObjectName(QStringLiteral("modbusValue"));
    m_value->setText(QStringLiteral("${value}"));
    m_value->setPlaceholderText(tr("例如 5、1,2,3 或 ${value}"));
    m_value->setToolTip(tr("写入的值，多个值用逗号分隔。${value} 在发送时由滑条、旋钮、开关、数值输入、通道发送或流程填入"));

    m_count->setObjectName(QStringLiteral("modbusCount"));
    m_count->setRange(1, 125);
    m_count->setPrefix(tr("个数 "));

    m_type->setObjectName(QStringLiteral("modbusType"));
    m_type->addItem(tr("默认类型"), QString());
    for (const char *name : {"uint16", "int16", "uint32", "int32", "float32", "hex"})
        m_type->addItem(QString::fromLatin1(name), QString::fromLatin1(name));
    m_type->setToolTip(tr("默认：测点按测点设置；地址按 16 位整数(负数按 int16)。hex 读出后以十六进制显示"));

    m_order->setObjectName(QStringLiteral("modbusOrder"));
    m_order->addItem(tr("默认字节序"), QString());
    m_order->addItem(QStringLiteral("ABCD"), QStringLiteral("abcd"));
    m_order->addItem(QStringLiteral("CDAB"), QStringLiteral("cdab"));
    m_order->setToolTip(tr("32 位类型两个寄存器的顺序：ABCD 高位寄存器在前，CDAB 低位寄存器在前"));

    auto *top = new QHBoxLayout;
    top->setContentsMargins(0, 0, 0, 0);
    top->addWidget(m_op, 1);
    top->addWidget(m_slave);
    auto *middle = new QHBoxLayout;
    middle->setContentsMargins(0, 0, 0, 0);
    middle->addWidget(m_target, 1);
    middle->addWidget(m_value, 1);
    middle->addWidget(m_count);
    auto *bottom = new QHBoxLayout;
    bottom->setContentsMargins(0, 0, 0, 0);
    bottom->addWidget(m_type, 1);
    bottom->addWidget(m_order, 1);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addLayout(top);
    layout->addLayout(middle);
    layout->addLayout(bottom);

    connect(m_op, &QComboBox::currentIndexChanged, this, [this] {
        updateVisibility();
        emitEdited();
    });
    connect(m_slave, &QSpinBox::valueChanged, this, &ModbusCommandEditor::emitEdited);
    connect(m_target, &QComboBox::currentTextChanged, this, &ModbusCommandEditor::emitEdited);
    connect(m_value, &QLineEdit::textChanged, this, &ModbusCommandEditor::emitEdited);
    connect(m_count, &QSpinBox::valueChanged, this, &ModbusCommandEditor::emitEdited);
    connect(m_type, &QComboBox::currentIndexChanged, this, &ModbusCommandEditor::emitEdited);
    connect(m_order, &QComboBox::currentIndexChanged, this, &ModbusCommandEditor::emitEdited);
    updateVisibility();
}

void ModbusCommandEditor::setPoints(const QList<Modbus::Point> &points, int base)
{
    m_target->lineEdit()->setPlaceholderText(tr("测点名或地址（从 %1 开始）").arg(base));
    m_target->setToolTip(tr("可选择读取列表中的测点(功能码、类型、字节序、倍率随测点)，\n"
                            "也可填写 Modscan 地址(00001 线圈、10001 离散输入、30001 输入寄存器、40001 保持寄存器)\n"
                            "普通十进制地址从 %1 开始，0x 十六进制始终是协议地址。").arg(base));
    const QString current = m_target->currentText();
    m_loading = true;
    m_target->clear();
    for (const Modbus::Point &point : points) {
        if (!point.name.isEmpty())
            m_target->addItem(point.name);
    }
    m_target->setCurrentText(current);
    m_loading = false;
}

bool ModbusCommandEditor::setCommand(const QString &command)
{
    Parts parts;
    if (!split(command, &parts))
        return false;
    m_loading = true;
    m_op->setCurrentIndex(qMax(0, m_op->findData(parts.op)));
    m_slave->setValue(parts.slave);
    m_target->setCurrentText(parts.target);
    if (parts.op.startsWith(QLatin1Char('W')))
        m_value->setText(parts.value);
    m_count->setValue(parts.count);
    m_type->setCurrentIndex(qMax(0, m_type->findData(parts.type)));
    m_order->setCurrentIndex(qMax(0, m_order->findData(parts.order)));
    updateVisibility();
    m_loading = false;
    return true;
}

QString ModbusCommandEditor::command() const
{
    Parts parts;
    parts.op = m_op->currentData().toString();
    parts.slave = m_slave->value();
    parts.target = m_target->currentText().trimmed();
    parts.value = m_value->text().trimmed();
    parts.count = m_count->value();
    parts.type = m_type->currentData().toString();
    parts.order = m_order->currentData().toString();
    return join(parts);
}

void ModbusCommandEditor::updateVisibility()
{
    const bool write = m_op->currentData().toString().startsWith(QLatin1Char('W'));
    m_value->setVisible(write);
    m_count->setVisible(!write);
}

void ModbusCommandEditor::emitEdited()
{
    if (!m_loading)
        emit edited();
}
