#include "ui/connection/modbuspanel.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "ui/connection/serialpanel.h"
#include "ui/helptext.h"

namespace {

using Modbus::Function;
using Modbus::ValueType;
using Modbus::WordOrder;

enum Column { ColName, ColUnit, ColFunction, ColAddress, ColType, ColOrder, ColScale, ColOffset, ColCount };

QComboBox *functionBox(QWidget *parent, Function current)
{
    auto *box = new QComboBox(parent);
    for (Function f : {Function::HoldingRegisters, Function::InputRegisters, Function::Coils, Function::DiscreteInputs})
        box->addItem(Modbus::functionName(f), int(f));
    box->setCurrentIndex(qMax(0, box->findData(int(current))));
    return box;
}

QComboBox *typeBox(QWidget *parent, ValueType current)
{
    auto *box = new QComboBox(parent);
    for (ValueType t : {ValueType::UInt16, ValueType::Int16, ValueType::UInt32, ValueType::Int32, ValueType::Float32})
        box->addItem(Modbus::typeName(t), int(t));
    box->setCurrentIndex(qMax(0, box->findData(int(current))));
    return box;
}

QComboBox *orderBox(QWidget *parent, WordOrder current)
{
    auto *box = new QComboBox(parent);
    box->addItem(QStringLiteral("ABCD"), int(WordOrder::ABCD));
    box->addItem(QStringLiteral("CDAB"), int(WordOrder::CDAB));
    box->setCurrentIndex(current == WordOrder::CDAB ? 1 : 0);
    box->setToolTip(QObject::tr("32 位的值两个寄存器谁在前：ABCD 高位在前(标准)，CDAB 低位在前(不少 PLC、仪表)"));
    return box;
}

QSpinBox *spin(QWidget *parent, int min, int max, int value, const QString &suffix = {})
{
    auto *box = new QSpinBox(parent);
    box->setRange(min, max);
    box->setValue(value);
    box->setSuffix(suffix);
    return box;
}

QDoubleSpinBox *number(QWidget *parent, double value)
{
    auto *box = new QDoubleSpinBox(parent);
    box->setRange(-1e9, 1e9);
    box->setDecimals(6);
    box->setValue(value);
    return box;
}

// 一行 = 一个点
void addRow(QTableWidget *table, const Modbus::Point &point, int base)
{
    const int row = table->rowCount();
    table->insertRow(row);
    auto *name = new QTableWidgetItem(point.name.isEmpty() ? QString() : point.displayName(base));
    name->setData(Qt::UserRole, point.name);
    name->setData(Qt::UserRole + 2, point.generatedName);
    name->setData(Qt::UserRole + 1, name->text());
    table->setItem(row, ColName, name);
    table->setItem(row, ColUnit, new QTableWidgetItem(point.unit));
    auto *function = functionBox(table, point.function);
    auto *type = typeBox(table, point.type);
    auto *order = orderBox(table, point.order);
    table->setCellWidget(row, ColFunction, function);
    table->setCellWidget(row, ColAddress, spin(table, base, 65535 + base, point.address + base));
    table->setCellWidget(row, ColType, type);
    table->setCellWidget(row, ColOrder, order);
    table->setCellWidget(row, ColScale, number(table, point.scale));
    table->setCellWidget(row, ColOffset, number(table, point.offset));
    // 开关量没有数据类型、字序；16 位没有字序
    auto sync = [function, type, order] {
        const bool bit = Function(function->currentData().toInt()) == Function::Coils
                         || Function(function->currentData().toInt()) == Function::DiscreteInputs;
        type->setEnabled(!bit);
        const ValueType t = ValueType(type->currentData().toInt());
        order->setEnabled(!bit && t != ValueType::UInt16 && t != ValueType::Int16);
    };
    QObject::connect(function, &QComboBox::currentIndexChanged, table, sync);
    QObject::connect(type, &QComboBox::currentIndexChanged, table, sync);
    sync();
}

Modbus::Point pointAt(QTableWidget *table, int row)
{
    Modbus::Point point;
    point.name = table->item(row, ColName) ? table->item(row, ColName)->text().trimmed() : QString();
    point.unit = table->item(row, ColUnit) ? table->item(row, ColUnit)->text().trimmed() : QString();
    point.function = Function(qobject_cast<QComboBox *>(table->cellWidget(row, ColFunction))->currentData().toInt());
    const auto *address = qobject_cast<QSpinBox *>(table->cellWidget(row, ColAddress));
    point.address = address->value() - address->minimum();
    point.type = ValueType(qobject_cast<QComboBox *>(table->cellWidget(row, ColType))->currentData().toInt());
    point.order = WordOrder(qobject_cast<QComboBox *>(table->cellWidget(row, ColOrder))->currentData().toInt());
    point.scale = qobject_cast<QDoubleSpinBox *>(table->cellWidget(row, ColScale))->value();
    point.offset = qobject_cast<QDoubleSpinBox *>(table->cellWidget(row, ColOffset))->value();
    if (const auto *item = table->item(row, ColName); item && item->text() == item->data(Qt::UserRole + 1).toString()) {
        point.name = item->data(Qt::UserRole).toString();
        point.generatedName = item->data(Qt::UserRole + 2).toBool();
    }
    if (point.name.isEmpty()) {
        point.generatedName = true;
        point.name = point.displayName(address->minimum());
    }
    return point;
}

}  // namespace

ModbusPanel::ModbusPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new ModbusSource(this))
    , m_mode(new QComboBox(this))
    , m_transport(new QStackedWidget(this))
    , m_port(new QComboBox(this))
    , m_refresh(new QPushButton(tr("刷新"), this))
    , m_baud(new QComboBox(this))
    , m_parity(new QComboBox(this))
    , m_stopBits(new QComboBox(this))
    , m_host(new QLineEdit(QStringLiteral("192.168.1.10"), this))
    , m_tcpPort(spin(this, 1, 65535, 502))
    , m_slave(spin(this, 0, 255, 1))
    , m_base(new QComboBox(this))
    , m_interval(spin(this, 10, 3600000, 100, QStringLiteral(" ms")))
    , m_timeout(spin(this, 20, 60000, 500, QStringLiteral(" ms")))
    , m_pointsButton(new QPushButton(tr("寄存器…"), this))
    , m_pointsLabel(new QLabel(this))
{
    m_mode->addItem(tr("RTU(串口)"), int(ModbusConfig::Mode::Rtu));
    m_mode->addItem(tr("TCP(网络)"), int(ModbusConfig::Mode::Tcp));

    m_port->setEditable(true);
    m_port->setInsertPolicy(QComboBox::NoInsert);
    m_port->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_baud->setEditable(true);
    m_baud->addItems({"115200", "57600", "38400", "19200", "9600", "4800", "2400"});
    m_baud->setCurrentText(QStringLiteral("9600"));
    m_parity->addItem(tr("无校验"), int(QSerialPort::NoParity));
    m_parity->addItem(tr("偶校验"), int(QSerialPort::EvenParity));
    m_parity->addItem(tr("奇校验"), int(QSerialPort::OddParity));
    m_parity->setToolTip(tr("Modbus 标准是偶校验(8E1)，很多设备出厂是无校验(8N1)，按设备手册选"));
    m_stopBits->addItem(tr("1 停止位"), int(QSerialPort::OneStop));
    m_stopBits->addItem(tr("2 停止位"), int(QSerialPort::TwoStop));
    SerialPanel::fillPorts(m_port, {});
    connect(m_refresh, &QPushButton::clicked, this, [this] { SerialPanel::fillPorts(m_port, SerialPanel::portOf(m_port)); });

    auto *rtu = new QWidget(m_transport);
    auto *rtuLayout = new QHBoxLayout(rtu);
    rtuLayout->setContentsMargins(0, 0, 0, 0);
    rtuLayout->addWidget(m_port);
    rtuLayout->addWidget(m_refresh);
    rtuLayout->addWidget(m_baud);
    rtuLayout->addWidget(m_parity);
    rtuLayout->addWidget(m_stopBits);
    rtuLayout->addStretch(1);
    auto *tcp = new QWidget(m_transport);
    auto *tcpLayout = new QHBoxLayout(tcp);
    tcpLayout->setContentsMargins(0, 0, 0, 0);
    tcpLayout->addWidget(new QLabel(tr("地址"), tcp));
    m_host->setMinimumWidth(160);
    tcpLayout->addWidget(m_host);
    tcpLayout->addWidget(new QLabel(tr("端口"), tcp));
    tcpLayout->addWidget(m_tcpPort);
    tcpLayout->addStretch(1);
    m_transport->addWidget(rtu);
    m_transport->addWidget(tcp);

    m_slave->setToolTip(tr("设备的站号(从站地址)。TCP 里叫单元号，直连设备一般填 1，有的填 255"));
    m_interval->setToolTip(tr("每隔多久读一轮所有的点。同时也是示波器横轴每一点的间隔"));
    m_timeout->setToolTip(tr("一条请求等多久没应答算超时"));
    m_pointsButton->setToolTip(tr("要读哪些寄存器、线圈，每个点就是一个通道"));
    m_pointsLabel->setProperty("role", "note");
    connect(m_pointsButton, &QPushButton::clicked, this, &ModbusPanel::editPoints);
    connect(m_mode, &QComboBox::currentIndexChanged, this, &ModbusPanel::updateMode);

    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);
    auto *first = new QHBoxLayout;
    first->addWidget(m_mode);
    first->addWidget(m_transport, 1);
    grid->addLayout(first, 0, 0);
    auto *second = new QHBoxLayout;
    second->addWidget(new QLabel(tr("站号"), this));
    second->addWidget(m_slave);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("轮询间隔"), this));
    second->addWidget(m_interval);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("超时"), this));
    second->addWidget(m_timeout);
    second->addStretch(1);
    grid->addLayout(second, 1, 0);
    m_base->setObjectName("modbusAddressBase");
    m_base->addItem(tr("零基寻址（0-based）"));
    m_base->addItem(tr("一基寻址（1-based）"));
    m_base->setToolTip(tr("零基寻址从 0 开始，与 Modbus 报文地址一致。\n一基寻址从 1 开始，与 ModScan 的编号习惯一致。\n仅影响普通十进制读写地址。测点名、完整区号地址、0x 协议地址和 RAW 不变。"));
    connect(m_base, &QComboBox::currentIndexChanged, this, [this](int base) {
        // 寻址方式不影响 brief()，无需刷新所有连接面板和工作台。
        updatePointsLabel();
        emit addressBaseChanged(1 - base, base);
    });
    auto *third = new QHBoxLayout;
    third->addWidget(new QLabel(tr("寻址方式"), this));
    third->addWidget(m_base);
    third->addWidget(m_pointsButton);
    m_pointsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    third->addWidget(m_pointsLabel, 1);
    grid->addLayout(third, 2, 0);
    auto *baseNote = new QLabel(tr("切换时自动换算测点和 Modbus 预设指令中的固定地址。流程和文本命令中的十进制地址按当前基准执行，请核对后再运行。"), this);
    baseNote->setWordWrap(true);
    baseNote->setProperty("role", "note");
    grid->addWidget(baseNote, 3, 0);

    // 默认给一个点，打开就能看到怎么填
    Modbus::Point example;
    example.generatedName = true;
    example.name = example.displayName(0);
    m_points = {example};
    updateMode();
    updatePointsLabel();
}

DataSource *ModbusPanel::source() const
{
    return m_source;
}

void ModbusPanel::setAddressBase(int base)
{
    m_base->setCurrentIndex(base == 1 ? 1 : 0);
}

int ModbusPanel::addressBase() const
{
    return m_base->currentIndex();
}

ModbusConfig ModbusPanel::config() const
{
    ModbusConfig config;
    config.mode = ModbusConfig::Mode(m_mode->currentData().toInt());
    config.addressBase = addressBase();
    config.port = SerialPanel::portOf(m_port);
    config.baudRate = m_baud->currentText().toInt();
    config.serial.parity = QSerialPort::Parity(m_parity->currentData().toInt());
    config.serial.stopBits = QSerialPort::StopBits(m_stopBits->currentData().toInt());
    config.host = m_host->text().trimmed();
    config.tcpPort = quint16(m_tcpPort->value());
    config.slave = quint8(m_slave->value());
    config.intervalMs = m_interval->value();
    config.timeoutMs = m_timeout->value();
    config.points = m_points;
    return config;
}

bool ModbusPanel::open(QString *error)
{
    const ModbusConfig current = config();
    if (current.mode == ModbusConfig::Mode::Rtu && current.baudRate <= 0) {
        *error = tr("波特率无效");
        return false;
    }
    if (current.mode == ModbusConfig::Mode::Tcp && current.host.isEmpty()) {
        *error = tr("请填设备地址");
        return false;
    }
    return m_source->open(current, error);
}

void ModbusPanel::setConnected(bool connected)
{
    for (QWidget *widget : {static_cast<QWidget *>(m_mode), static_cast<QWidget *>(m_transport),
                            static_cast<QWidget *>(m_slave), static_cast<QWidget *>(m_interval),
                            static_cast<QWidget *>(m_timeout), static_cast<QWidget *>(m_base), static_cast<QWidget *>(m_pointsButton)})
        widget->setEnabled(!connected);
}

QJsonObject ModbusPanel::saveSettings() const
{
    return config().toJson();
}

void ModbusPanel::loadSettings(const QJsonObject &settings)
{
    const ModbusConfig loaded = ModbusConfig::fromJson(settings);
    {
        const QSignalBlocker blocker(m_base); // 加载布局时指令已使用保存时的基准
        m_base->setCurrentIndex(loaded.addressBase);
    }
    m_mode->setCurrentIndex(loaded.mode == ModbusConfig::Mode::Tcp ? 1 : 0);
    const int port = m_port->findData(loaded.port);
    if (port >= 0)
        m_port->setCurrentIndex(port);
    else if (!loaded.port.isEmpty())
        m_port->setEditText(loaded.port);
    m_baud->setCurrentText(QString::number(loaded.baudRate));
    m_parity->setCurrentIndex(qMax(0, m_parity->findData(int(loaded.serial.parity))));
    m_stopBits->setCurrentIndex(qMax(0, m_stopBits->findData(int(loaded.serial.stopBits))));
    m_host->setText(loaded.host);
    m_tcpPort->setValue(loaded.tcpPort);
    m_slave->setValue(loaded.slave);
    m_interval->setValue(loaded.intervalMs);
    m_timeout->setValue(loaded.timeoutMs);
    if (!loaded.points.isEmpty())
        m_points = loaded.points;
    updatePointsLabel();
}

QString ModbusPanel::brief() const
{
    const ModbusConfig current = config();
    const QString where = current.mode == ModbusConfig::Mode::Tcp
                              ? QStringLiteral("TCP %1:%2").arg(current.host).arg(current.tcpPort)
                              : QStringLiteral("RTU %1 · %2").arg(current.port.isEmpty() ? tr("没选端口") : current.port)
                                    .arg(current.baudRate);
    return tr("%1 · 站 %2").arg(where).arg(current.slave);
}

void ModbusPanel::updateMode()
{
    const bool tcp = ModbusConfig::Mode(m_mode->currentData().toInt()) == ModbusConfig::Mode::Tcp;
    m_transport->setCurrentIndex(tcp ? 1 : 0);
    // 两页宽度不同：只按当前这页算大小
    for (int i = 0; i < m_transport->count(); ++i) {
        const QSizePolicy::Policy policy = i == m_transport->currentIndex() ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        m_transport->widget(i)->setSizePolicy(policy, policy);
    }
    m_transport->adjustSize();
    adjustSize();
    emit summaryChanged();
}

void ModbusPanel::updatePointsLabel()
{
    QStringList names;
    for (const Modbus::Point &point : std::as_const(m_points))
        names << point.displayName(addressBase());
    const QString list = names.size() > 4 ? names.mid(0, 4).join(tr("、")) + tr("……") : names.join(tr("、"));
    m_pointsLabel->setText(tr("%1 个点：%2").arg(m_points.size()).arg(list));
    m_pointsLabel->setToolTip(names.join(QLatin1Char('\n')));
}

void ModbusPanel::editPoints()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Modbus 寄存器"));
    dialog.resize(900, 420);

    const int base = addressBase();
    auto *note = new QLabel(tr("每一行是一个点(一个通道)，连上后每轮都读。地址从 %1 开始，保持寄存器 40001 填 %1。"
                               "通道值 = 原始值 × 系数 + 偏移。\n"
                               "终端、指令、按钮、流程可发送 Modbus 命令：「W 名字 值」按点的类型写入，"
                               "「W 40101 5」按地址写入，「W 00001 1,0,1」批量写线圈，「W16 @2 40001 1.5 float32」指定功能码、站号和类型；"
                               "「R 30001 2」单次读取；「RAW 03 00 00 00 02」发送原始 PDU。").arg(base),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *table = new QTableWidget(0, ColCount, &dialog);
    table->setHorizontalHeaderLabels({tr("名称"), tr("单位"), tr("区域"), tr("地址"), tr("数据类型"), tr("字序"),
                                      tr("系数"), tr("偏移")});
    table->horizontalHeaderItem(ColAddress)->setText(tr("地址（从 %1）").arg(base));
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    for (const Modbus::Point &point : std::as_const(m_points))
        addRow(table, point, base);

    auto *add = new QPushButton(tr("＋ 添加"), &dialog);
    connect(add, &QPushButton::clicked, &dialog, [table, base] {
        Modbus::Point point;
        // 接着上一行往后排
        if (table->rowCount() > 0) {
            const Modbus::Point last = pointAt(table, table->rowCount() - 1);
            point.function = last.function;
            point.type = last.type;
            point.order = last.order;
            point.address = qMin(65535, last.address + last.registers());
        }
        point.name = QString();
        addRow(table, point, base);
        table->scrollToBottom();
    });
    // 跟 Modscan 一样一次读一段地址：选区域、起始地址、数量，每个地址生成一个点，名字 40001、40002……
    auto *range = new QPushButton(tr("按地址范围添加…"), &dialog);
    range->setToolTip(tr("一次加一段连续地址，名字按 Modscan 的写法(保持寄存器 40001、输入寄存器 30001、线圈 00001……)"));
    connect(range, &QPushButton::clicked, &dialog, [&dialog, table, base] {
        QDialog ask(&dialog);
        ask.setWindowTitle(tr("按地址范围添加"));
        auto *area = functionBox(&ask, Function::HoldingRegisters);
        auto *start = spin(&ask, base, 65535 + base, base);
        start->setToolTip(tr("保持寄存器 40001 填 %1").arg(base));
        auto *count = spin(&ask, 1, Modbus::kMaxPoints, 10);
        auto *type = typeBox(&ask, ValueType::UInt16);
        auto *preview = new QLabel(&ask);
        preview->setProperty("role", "hint");
        auto refresh = [=] {
            const QList<Modbus::Point> points = Modbus::rangePoints(Function(area->currentData().toInt()), start->value() - base,
                                                                    count->value(), ValueType(type->currentData().toInt()));
            preview->setText(points.isEmpty() ? tr("超出地址范围")
                                              : tr("加 %1 个点：%2 ~ %3").arg(points.size())
                                                    .arg(points.first().name, points.last().name));
            const bool bit = Function(area->currentData().toInt()) == Function::Coils
                             || Function(area->currentData().toInt()) == Function::DiscreteInputs;
            type->setEnabled(!bit);
        };
        for (QComboBox *box : {area, type})
            connect(box, &QComboBox::currentIndexChanged, &ask, refresh);
        for (QSpinBox *box : {start, count})
            connect(box, &QSpinBox::valueChanged, &ask, refresh);
        refresh();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &ask);
        connect(buttons, &QDialogButtonBox::accepted, &ask, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &ask, &QDialog::reject);
        auto *form = new QFormLayout(&ask);
        form->addRow(tr("区域"), area);
        form->addRow(tr("起始地址"), start);
        form->addRow(tr("数量"), count);
        form->addRow(tr("数据类型"), type);
        form->addRow(preview);
        form->addRow(buttons);
        if (ask.exec() != QDialog::Accepted)
            return;
        // 已经有同名的点不重复加
        QStringList existing;
        for (int row = 0; row < table->rowCount(); ++row)
            existing << pointAt(table, row).name;
        for (const Modbus::Point &point : Modbus::rangePoints(Function(area->currentData().toInt()), start->value() - base,
                                                              count->value(), ValueType(type->currentData().toInt()))) {
            if (!existing.contains(point.name))
                addRow(table, point, base);
        }
        table->scrollToBottom();
    });
    auto *remove = new QPushButton(tr("删除选中"), &dialog);
    connect(remove, &QPushButton::clicked, &dialog, [table] {
        QList<int> rows;
        for (const QModelIndex &index : table->selectionModel()->selectedRows())
            rows << index.row();
        if (rows.isEmpty() && table->currentRow() >= 0)
            rows << table->currentRow();
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int row : rows)
            table->removeRow(row);
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hintError");
    error->hide();
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, table, error] {
        // 读到的值打包成一帧 JustFloat，通道最多 64 个：多了设备那边的数据就认不出来了
        if (table->rowCount() > Modbus::kMaxPoints) {
            error->setText(tr("最多 %1 个点，现在有 %2 个。分几次读，或者删掉用不着的")
                               .arg(Modbus::kMaxPoints).arg(table->rowCount()));
            error->show();
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *bottom = new QHBoxLayout;
    bottom->addWidget(add);
    bottom->addWidget(range);
    bottom->addWidget(remove);
    bottom->addStretch(1);
    bottom->addWidget(buttons);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(note);
    layout->addWidget(table, 1);
    layout->addWidget(error);
    layout->addLayout(bottom);

    if (dialog.exec() != QDialog::Accepted)
        return;
    QList<Modbus::Point> points;
    for (int row = 0; row < table->rowCount(); ++row)
        points << pointAt(table, row);
    m_points = points;
    updatePointsLabel();
    emit summaryChanged();
}

QString ModbusPanel::channelLayout() const
{
    return QString::fromUtf8(QJsonDocument(Modbus::pointsToJson(m_points)).toJson(QJsonDocument::Compact));
}

QStringList ModbusPanel::generatedNames() const
{
    QStringList names;
    for (const auto &point : m_points)
        names << (point.generatedName || point.name.isEmpty() ? point.displayName(addressBase()) : QString());
    return names;
}

QHash<QString, QString> ModbusPanel::addressLabels() const
{
    QHash<QString, QString> labels;
    for (const auto &point : m_points)
        labels.insert(Modbus::modscanName(point.function, point.address), QString::number(point.address + addressBase()));
    return labels;
}

QStringList ModbusPanel::channelAddresses() const
{
    QStringList addresses;
    for (const Modbus::Point &point : m_points)
        addresses.append(Modbus::modscanName(point.function, point.address));
    return addresses;
}
