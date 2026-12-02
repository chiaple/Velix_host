#include "ui/connection/memorypanel.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include "comm/elfsymbols.h"
#include "ui/helptext.h"

namespace {

QString hexAddress(quint64 address)
{
    return QStringLiteral("0x%1").arg(address, 8, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x"));
}

QComboBox *typeBox(QWidget *parent, MemoryVariable::Type type)
{
    auto *box = new QComboBox(parent);
    const std::pair<MemoryVariable::Type, const char *> items[] = {
        {MemoryVariable::Type::F32, "float (f32)"}, {MemoryVariable::Type::F64, "double (f64)"},
        {MemoryVariable::Type::I8, "int8"},         {MemoryVariable::Type::U8, "uint8"},
        {MemoryVariable::Type::I16, "int16"},       {MemoryVariable::Type::U16, "uint16"},
        {MemoryVariable::Type::I32, "int32"},       {MemoryVariable::Type::U32, "uint32"}};
    for (const auto &[value, label] : items)
        box->addItem(QString::fromLatin1(label), int(value));
    box->setCurrentIndex(box->findData(int(type)));
    return box;
}

} // namespace

MemoryPanel::MemoryPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new MemorySource(this))
    , m_device(new QLineEdit(this))
    , m_interface(new QComboBox(this))
    , m_speed(new QSpinBox(this))
    , m_serial(new QLineEdit(this))
    , m_interval(new QSpinBox(this))
    , m_summary(new QLabel(this))
    , m_editVariables(new QPushButton(tr("变量…"), this))
    , m_chooseElf(new QPushButton(tr("选择 ELF…"), this))
    , m_library(new QLabel(this))
    , m_chooseLibrary(new QPushButton(tr("选择…"), this))
    , m_autoLibrary(new QPushButton(tr("自动查找"), this))
{
    m_device->setPlaceholderText(tr("例如 STM32F407VG"));
    m_device->setToolTip(tr("芯片型号，写法与 J-Link 芯片列表一致；不确定具体型号时可填写内核，例如 Cortex-M4"));
    m_device->setMinimumWidth(150);
    m_interface->addItem(QStringLiteral("SWD"), true);
    m_interface->addItem(QStringLiteral("JTAG"), false);
    m_speed->setRange(5, 100000);
    m_speed->setValue(4000);
    m_speed->setSuffix(QStringLiteral(" kHz"));
    m_serial->setPlaceholderText(tr("默认"));
    m_serial->setToolTip(tr("连接多个 J-Link 时，填写要使用的序列号"));
    m_serial->setMaximumWidth(100);
    m_interval->setRange(1, 60000);
    m_interval->setValue(10);
    m_interval->setSuffix(QStringLiteral(" ms"));
    m_interval->setToolTip(tr("多久读一次。变量多、调试口慢时读一轮要好几毫秒，实际间隔看「采样时间」那一路"));
    m_summary->setProperty("role", "note");
    m_summary->setWordWrap(true);
    m_editVariables->setToolTip(tr("选要看的变量：从 ELF 的符号表里挑，或者手填地址；每个变量选类型、系数、单位"));
    m_chooseElf->setToolTip(tr("编译生成的 .elf / .axf(含符号表，非 .hex / .bin)：可从中选择变量，无需查阅 map 文件"));
    m_library->setProperty("role", "note");
    m_library->setWordWrap(true);

    connect(m_editVariables, &QPushButton::clicked, this, &MemoryPanel::editVariables);
    connect(m_chooseElf, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 ELF 文件"), m_elfPath,
                                                          tr("ELF 程序 (*.elf *.axf *.out);;所有文件 (*)"));
        if (path.isEmpty())
            return;
        m_elfPath = path;
        updateLabels();
        if (m_variables.isEmpty())
            editVariables();
    });
    connect(m_chooseLibrary, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 J-Link 库"), m_libraryPath);
        if (!path.isEmpty()) {
            m_libraryPath = path;
            updateLabels();
        }
    });
    connect(m_autoLibrary, &QPushButton::clicked, this, [this] {
        m_libraryPath.clear();
        updateLabels();
    });

    auto *first = new QHBoxLayout;
    first->setSpacing(8);
    first->addWidget(new QLabel(tr("芯片"), this));
    first->addWidget(m_device, 1);
    first->addWidget(m_interface);
    first->addWidget(m_speed);
    first->addWidget(new QLabel(tr("序列号"), this));
    first->addWidget(m_serial);
    auto *second = new QHBoxLayout;
    second->setSpacing(8);
    second->addWidget(m_summary, 1);
    second->addWidget(new QLabel(tr("每"), this));
    second->addWidget(m_interval);
    second->addWidget(m_chooseElf);
    second->addWidget(m_editVariables);
    auto *third = new QHBoxLayout;
    third->setSpacing(8);
    third->addWidget(m_library, 1);
    third->addWidget(m_autoLibrary);
    third->addWidget(m_chooseLibrary);
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setVerticalSpacing(8);
    grid->addLayout(first, 0, 0);
    grid->addLayout(second, 1, 0);
    grid->addLayout(third, 2, 0);
    updateLabels();
}

DataSource *MemoryPanel::source() const
{
    return m_source;
}

MemoryConfig MemoryPanel::config() const
{
    MemoryConfig config;
    config.link.libraryPath = m_libraryPath;
    config.link.device = m_device->text().trimmed();
    config.link.swd = m_interface->currentData().toBool();
    config.link.speedKHz = m_speed->value();
    config.link.serialNumber = m_serial->text().trimmed();
    config.link.startRtt = false;
    config.elfPath = m_elfPath;
    config.variables = m_variables;
    config.intervalMs = m_interval->value();
    return config;
}

bool MemoryPanel::open(QString *error)
{
    const MemoryConfig current = config();
    if (current.link.device.isEmpty()) {
        *error = tr("请先填写芯片型号(不确定时可填写内核，例如 Cortex-M4)");
        return false;
    }
    if (current.variables.isEmpty()) {
        *error = tr("尚未选择变量：单击「变量…」从 ELF 中选择，或手动填写地址");
        return false;
    }
    m_source->open(current);
    return true;
}

void MemoryPanel::setConnected(bool connected)
{
    for (QWidget *widget : std::initializer_list<QWidget *>{m_device, m_interface, m_speed, m_serial, m_interval,
                                                            m_editVariables, m_chooseElf, m_chooseLibrary, m_autoLibrary})
        widget->setEnabled(!connected);
}

QJsonObject MemoryPanel::saveSettings() const
{
    return config().toJson();
}

void MemoryPanel::loadSettings(const QJsonObject &settings)
{
    const MemoryConfig loaded = MemoryConfig::fromJson(settings);
    m_libraryPath = loaded.link.libraryPath;
    m_device->setText(loaded.link.device);
    m_interface->setCurrentIndex(loaded.link.swd ? 0 : 1);
    m_speed->setValue(loaded.link.speedKHz);
    m_serial->setText(loaded.link.serialNumber);
    m_elfPath = loaded.elfPath;
    m_variables = loaded.variables;
    m_interval->setValue(loaded.intervalMs);
    updateLabels();
}

QString MemoryPanel::brief() const
{
    const QString device = m_device->text().trimmed();
    return tr("%1 · %2 个变量").arg(device.isEmpty() ? tr("没填芯片") : device).arg(m_variables.size());
}

QString MemoryPanel::channelLayout() const
{
    QStringList names;
    for (const MemoryVariable &variable : m_variables)
        names << variable.name;
    return names.join(QLatin1Char(','));
}

void MemoryPanel::updateLabels()
{
    QStringList names;
    for (const MemoryVariable &variable : std::as_const(m_variables))
        names << variable.name;
    const QString elf = m_elfPath.isEmpty() ? tr("未选择 ELF") : QFileInfo(m_elfPath).fileName();
    m_summary->setText(m_variables.isEmpty() ? tr("%1 · 未选择变量").arg(elf)
                                             : tr("%1 · %2 个变量：%3").arg(elf).arg(m_variables.size()).arg(names.join(QStringLiteral("、"))));
    if (!m_libraryPath.isEmpty()) {
        m_library->setText(tr("J-Link 库：%1(手动选的)").arg(QDir::toNativeSeparators(m_libraryPath)));
        m_autoLibrary->show();
    } else {
        const QString found = JLinkRttBackend::findLibrary();
        m_library->setText(found.isEmpty() ? tr("没找到 J-Link 库：先装 SEGGER「J-Link Software and Documentation Pack」，或者点「选择…」")
                                           : tr("J-Link 库：%1(自动找到的)").arg(QDir::toNativeSeparators(found)));
        m_autoLibrary->hide();
    }
    emit summaryChanged();
}

// 「变量…」：表格里一行一个变量(名字、地址、类型、系数、单位)，可以从 ELF 里挑、手填、删
void MemoryPanel::editVariables()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("调试器变量"));
    auto *note = new QLabel(tr("J-Link 在芯片跑着的时候按间隔读这些地址，读到的值变成通道。地址挨得近的会合成一次读，"
                               "结构体成员、数组元素在「地址」里填变量地址加偏移"),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    auto *table = new QTableWidget(0, 5, &dialog);
    table->setHorizontalHeaderLabels({tr("名字"), tr("地址"), tr("类型"), tr("系数"), tr("单位")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto addRow = [table, &dialog](const MemoryVariable &variable) {
        const int row = table->rowCount();
        table->insertRow(row);
        table->setItem(row, 0, new QTableWidgetItem(variable.name));
        table->setItem(row, 1, new QTableWidgetItem(hexAddress(variable.address)));
        table->setCellWidget(row, 2, typeBox(&dialog, variable.type));
        auto *scale = new QDoubleSpinBox(&dialog);
        scale->setRange(-1e9, 1e9);
        scale->setDecimals(6);
        scale->setValue(variable.scale);
        table->setCellWidget(row, 3, scale);
        table->setItem(row, 4, new QTableWidgetItem(variable.unit));
    };
    for (const MemoryVariable &variable : std::as_const(m_variables))
        addRow(variable);

    auto *fromElf = new QPushButton(tr("从 ELF 添加…"), &dialog);
    fromElf->setEnabled(!m_elfPath.isEmpty());
    fromElf->setToolTip(m_elfPath.isEmpty() ? tr("先在连接卡片里「选 ELF…」") : QDir::toNativeSeparators(m_elfPath));
    auto *manual = new QPushButton(tr("手动添加地址"), &dialog);
    auto *remove = new QPushButton(tr("删除选中"), &dialog);
    remove->setProperty("role", "danger");
    connect(manual, &QPushButton::clicked, &dialog, [&] {
        MemoryVariable variable;
        variable.name = tr("变量%1").arg(table->rowCount() + 1);
        variable.address = 0x20000000;
        addRow(variable);
        table->editItem(table->item(table->rowCount() - 1, 0));
    });
    connect(remove, &QPushButton::clicked, &dialog, [table] {
        QList<int> rows;
        for (const QModelIndex &index : table->selectionModel()->selectedRows())
            rows << index.row();
        std::sort(rows.rbegin(), rows.rend());
        for (int row : rows)
            table->removeRow(row);
    });
    connect(fromElf, &QPushButton::clicked, &dialog, [&] {
        QList<ElfSymbols::Symbol> symbols;
        QString error;
        if (!ElfSymbols::read(m_elfPath, &symbols, &error)) {
            QMessageBox::warning(&dialog, tr("调试器变量"), tr("读不了 ELF：%1").arg(error));
            return;
        }
        QDialog picker(&dialog);
        picker.setWindowTitle(tr("从 ELF 选择变量"));
        auto *search = new QLineEdit(&picker);
        search->setPlaceholderText(tr("搜索变量名"));
        search->setClearButtonEnabled(true);
        auto *list = new QListWidget(&picker);
        for (const ElfSymbols::Symbol &symbol : std::as_const(symbols)) {
            auto *item = new QListWidgetItem(tr("%1    %2 · %3 字节").arg(symbol.name, hexAddress(symbol.address)).arg(symbol.size), list);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Unchecked);
            item->setData(Qt::UserRole, int(&symbol - symbols.constData()));
        }
        connect(search, &QLineEdit::textChanged, &picker, [list, &symbols](const QString &text) {
            for (int i = 0; i < list->count(); ++i)
                list->item(i)->setHidden(!symbols.at(list->item(i)->data(Qt::UserRole).toInt()).name.contains(text, Qt::CaseInsensitive));
        });
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &picker);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("添加勾选的"));
        buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
        connect(buttons, &QDialogButtonBox::accepted, &picker, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &picker, &QDialog::reject);
        auto *layout = new QVBoxLayout(&picker);
        layout->addWidget(new QLabel(tr("%1 里有 %2 个变量；4 字节变量默认视为 float，整数变量添加后可在表中修改类型")
                                         .arg(QFileInfo(m_elfPath).fileName())
                                         .arg(symbols.size()),
                                     &picker));
        layout->addWidget(search);
        layout->addWidget(list, 1);
        layout->addWidget(buttons);
        picker.resize(460, 520);
        if (picker.exec() != QDialog::Accepted)
            return;
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->checkState() != Qt::Checked)
                continue;
            const ElfSymbols::Symbol &symbol = symbols.at(list->item(i)->data(Qt::UserRole).toInt());
            MemoryVariable variable;
            variable.name = symbol.name;
            variable.address = quint32(symbol.address);
            variable.type = MemoryVariable::typeForSize(symbol.size);
            addRow(variable);
        }
    });

    auto *rowButtons = new QHBoxLayout;
    rowButtons->addWidget(fromElf);
    rowButtons->addWidget(manual);
    rowButtons->addStretch(1);
    rowButtons->addWidget(remove);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QList<MemoryVariable> result;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        result.clear();
        for (int row = 0; row < table->rowCount(); ++row) {
            MemoryVariable variable;
            variable.name = table->item(row, 0) ? table->item(row, 0)->text().trimmed() : QString();
            bool ok = false;
            variable.address = table->item(row, 1) ? table->item(row, 1)->text().trimmed().toUInt(&ok, 0) : 0;
            if (variable.name.isEmpty() || !ok) {
                QMessageBox::warning(&dialog, tr("调试器变量"),
                                     tr("第 %1 行：名字不能空，地址写成 0x20000010 这样").arg(row + 1));
                return;
            }
            variable.type = MemoryVariable::Type(static_cast<QComboBox *>(table->cellWidget(row, 2))->currentData().toInt());
            variable.scale = static_cast<QDoubleSpinBox *>(table->cellWidget(row, 3))->value();
            variable.unit = table->item(row, 4) ? table->item(row, 4)->text().trimmed() : QString();
            result.append(variable);
        }
        dialog.accept();
    });
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(note);
    layout->addWidget(table, 1);
    layout->addLayout(rowButtons);
    layout->addWidget(buttons);
    dialog.resize(640, 420);
    if (dialog.exec() != QDialog::Accepted)
        return;
    m_variables = result;
    updateLabels();
}
