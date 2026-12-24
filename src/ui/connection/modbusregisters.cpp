#include "ui/connection/modbuspanel.h"

#include <QAbstractTableModel>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "ui/helptext.h"
#include "ui/theme.h"

namespace {

using Modbus::Function;
using Modbus::ValueType;
using Modbus::WordOrder;

enum Column { Area, Address, Type, Order, Scale, Offset, ColumnCount };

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

QSpinBox *spin(QWidget *parent, int min, int max, int value)
{
    auto *box = new QSpinBox(parent);
    box->setRange(min, max);
    box->setValue(value);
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

// 直接编辑测点副本，取消时丢弃。旧配置的单位、自动名称和精度不经过表格文本转换。
class PointModel final : public QAbstractTableModel
{
public:
    PointModel(const QList<Modbus::Point> &points, int base, QObject *parent)
        : QAbstractTableModel(parent), points(points), base(base) {}

    QList<Modbus::Point> points;
    const int base;
    QHash<int, QString> warnings;

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(points.size()); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : ColumnCount; }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation == Qt::Vertical)
            return QAbstractTableModel::headerData(section, orientation, role);
        if (role == Qt::TextAlignmentRole)
            return int(Qt::AlignLeft | Qt::AlignVCenter);
        if (role != Qt::DisplayRole) return {};
        switch (section) {
        case Area: return tr("区域");
        case Address: return tr("地址（从 %1）").arg(base);
        case Type: return tr("数据类型");
        case Order: return tr("字序");
        case Scale: return tr("系数");
        case Offset: return tr("偏移");
        }
        return {};
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override
    {
        if (!index.isValid()) return Qt::NoItemFlags;
        const auto &p = points.at(index.row());
        const bool unused = (index.column() == Type && p.isBit()) || (index.column() == Order && p.registers() == 1);
        auto flags = QAbstractTableModel::flags(index);
        return unused ? flags : flags | Qt::ItemIsEditable;
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid()) return {};
        const auto &p = points.at(index.row());
        const int col = index.column();
        const bool unused = !flags(index).testFlag(Qt::ItemIsEditable);
        if (role == Qt::ForegroundRole) {
            if (col == Address && warnings.contains(index.row())) return Theme::color("danger");
            if (unused)
                return Theme::color("mutedText");
        }
        if (role == Qt::ToolTipRole) {
            if (col == Address) return warnings.value(index.row());
            if (col == Area) return Modbus::functionName(p.function);
            if (col == Order && unused) return tr("只有 32 位数据需要设置字序");
        }
        if (role != Qt::DisplayRole && role != Qt::EditRole) return {};
        const bool edit = role == Qt::EditRole;
        if (unused && !edit) return QStringLiteral("—");
        switch (col) {
        case Area: return edit ? QVariant(int(p.function)) : QVariant(Modbus::functionName(p.function));
        case Address: return p.address + base;
        case Type: return edit ? QVariant(int(p.type)) : QVariant(Modbus::typeName(p.type));
        case Order: return edit ? QVariant(int(p.order)) : QVariant(p.order == WordOrder::ABCD ? "ABCD" : "CDAB");
        case Scale:
        case Offset: {
            const double value = col == Scale ? p.scale : p.offset;
            return edit ? QVariant(value) : QVariant(QString::number(value, 'g', 12));
        }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override
    {
        if (role != Qt::EditRole || !flags(index).testFlag(Qt::ItemIsEditable)) return false;
        auto &p = points[index.row()];
        switch (index.column()) {
        case Area: p.function = Function(value.toInt()); break;
        case Address: p.address = value.toInt() - base; break;
        case Type: p.type = ValueType(value.toInt()); break;
        case Order: p.order = WordOrder(value.toInt()); break;
        case Scale: p.scale = value.toDouble(); break;
        case Offset: p.offset = value.toDouble(); break;
        default: return false;
        }
        emit dataChanged(this->index(index.row(), 0), this->index(index.row(), ColumnCount - 1));
        return true;
    }

    void append(const QList<Modbus::Point> &added)
    {
        if (added.isEmpty()) return;
        beginInsertRows({}, rowCount(), rowCount() + int(added.size()) - 1);
        points.append(added);
        endInsertRows();
    }

    void remove(int row)
    {
        beginRemoveRows({}, row, row);
        points.removeAt(row);
        endRemoveRows();
    }

    // 同一位置可以有不同解释，重叠只提示，越界才阻止保存。
    bool validate()
    {
        warnings.clear();
        bool valid = true;
        QHash<QPair<int, int>, int> used;
        for (int row = 0; row < rowCount(); ++row) {
            const auto &p = points.at(row);
            if (p.address + p.registers() > 65536) {
                warnings[row] = tr("第 %1 行超出地址范围").arg(row + 1);
                valid = false;
                continue;
            }
            for (int i = 0; i < p.registers(); ++i) {
                const auto key = qMakePair(int(p.function), p.address + i);
                if (used.contains(key)) {
                    const int other = used.value(key);
                    warnings[row] = warnings[other] = tr("第 %1、%2 行地址重叠").arg(other + 1).arg(row + 1);
                } else {
                    used.insert(key, row);
                }
            }
        }
        return valid;
    }
};

class PointDelegate final : public QStyledItemDelegate
{
public:
    explicit PointDelegate(QTableView *table, int base) : QStyledItemDelegate(table), base(base) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &idx) const override
    {
        QComboBox *box = nullptr;
        switch (idx.column()) {
        case Area: box = functionBox(parent, Function::HoldingRegisters); break;
        case Type: box = typeBox(parent, ValueType::UInt16); break;
        case Order: box = orderBox(parent, WordOrder::ABCD); break;
        case Address: return spin(parent, base, 65535 + base, base);
        case Scale:
        case Offset: return number(parent, 0);
        default: return QStyledItemDelegate::createEditor(parent, option, idx);
        }
        auto *delegate = const_cast<PointDelegate *>(this);
        connect(box, &QComboBox::activated, delegate, [delegate, box] {
            emit delegate->commitData(box);
            emit delegate->closeEditor(box);
        });
        QTimer::singleShot(0, box, [box] { if (box->isVisible()) box->showPopup(); });
        return box;
    }

    void setEditorData(QWidget *editor, const QModelIndex &idx) const override
    {
        if (auto *box = qobject_cast<QComboBox *>(editor))
            box->setCurrentIndex(box->findData(idx.data(Qt::EditRole)));
        else
            QStyledItemDelegate::setEditorData(editor, idx);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &idx) const override
    {
        if (auto *box = qobject_cast<QComboBox *>(editor))
            model->setData(idx, box->currentData());
        else
            QStyledItemDelegate::setModelData(editor, model, idx);
    }

private:
    int base;
};

// 从电子表格追加完整的测点行。先检查整批，避免格式错误时只添加一部分。
QString parseRows(const QString &text, int base, QList<Modbus::Point> &points)
{
    const QStringList lines = text.split('\n', Qt::SkipEmptyParts);
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].trimmed().isEmpty()) continue;
        QStringList cells = lines[i].split('\t');
        for (auto &cell : cells) cell = cell.trimmed();
        if (i == 0 && cells.value(Area) == QObject::tr("区域")
            && cells.value(Address).startsWith(QObject::tr("地址"))) continue;
        auto error = [i](const QString &field) { return QObject::tr("粘贴第 %1 行的%2无效").arg(i + 1).arg(field); };
        if (cells.size() < 2 || cells.size() > ColumnCount) return error(QObject::tr("列数"));
        Modbus::Point p;
        bool matched = false;
        for (Function f : {Function::HoldingRegisters, Function::InputRegisters, Function::Coils, Function::DiscreteInputs}) {
            if (cells[Area] == Modbus::functionName(f) || cells[Area] == QString::number(int(f))) {
                p.function = f;
                matched = true;
                break;
            }
        }
        if (!matched) return error(QObject::tr("区域"));
        bool ok = false;
        const int address = cells[Address].toInt(&ok);
        if (!ok || address < base || address > 65535 + base) return error(QObject::tr("地址"));
        p.address = address - base;
        const QString type = cells.value(Type);
        if (!type.isEmpty() && !(p.isBit() && type == "—") && !Modbus::typeFromName(type, &p.type))
            return error(QObject::tr("数据类型"));
        const QString order = cells.value(Order).toUpper();
        if (order == "CDAB") p.order = WordOrder::CDAB;
        else if (!order.isEmpty() && order != "ABCD" && order != "—") return error(QObject::tr("字序"));
        for (int c : {Scale, Offset}) {
            if (cells.value(c).isEmpty()) continue;
            const double value = cells[c].toDouble(&ok);
            if (!ok || !std::isfinite(value) || std::abs(value) > 1e9) return error(QObject::tr("换算数值"));
            (c == Scale ? p.scale : p.offset) = value;
        }
        if (p.address + p.registers() > 65536) return error(QObject::tr("地址范围"));
        points.append(p);
        if (points.size() > Modbus::kMaxPoints) return QObject::tr("最多支持 %1 个测点").arg(Modbus::kMaxPoints);
    }
    return points.isEmpty() ? QObject::tr("请先从表格复制测点行") : QString();
}

bool hasConversion(const QList<Modbus::Point> &points)
{
    return std::any_of(points.begin(), points.end(), [](const auto &p) { return p.scale != 1 || p.offset != 0; });
}

void batchEdit(QWidget *parent, PointModel *model, const QList<int> &rows)
{
    if (rows.isEmpty()) return;
    QDialog ask(parent);
    ask.setWindowTitle(QObject::tr("批量修改 %1 个测点").arg(rows.size()));
    auto *form = new QFormLayout(&ask);
    auto *area = functionBox(&ask, Function::HoldingRegisters);
    auto *type = typeBox(&ask, ValueType::UInt16);
    auto *order = orderBox(&ask, WordOrder::ABCD);
    for (auto *box : {area, type, order}) {
        box->insertItem(0, QObject::tr("保持不变"));
        box->setCurrentIndex(0);
    }
    form->addRow(QObject::tr("区域"), area);
    form->addRow(QObject::tr("数据类型"), type);
    form->addRow(QObject::tr("字序"), order);
    auto *scale = number(&ask, 1);
    auto *offset = number(&ask, 0);
    auto *useScale = new QCheckBox(QObject::tr("系数"), &ask);
    auto *useOffset = new QCheckBox(QObject::tr("偏移"), &ask);
    scale->setEnabled(false);
    offset->setEnabled(false);
    QObject::connect(useScale, &QCheckBox::toggled, scale, &QWidget::setEnabled);
    QObject::connect(useOffset, &QCheckBox::toggled, offset, &QWidget::setEnabled);
    form->addRow(useScale, scale);
    form->addRow(useOffset, offset);
    auto sync = [=] {
        const auto f = Function(area->currentData().toInt());
        const bool bit = f == Function::Coils || f == Function::DiscreteInputs;
        type->setEnabled(!bit);
        const auto t = ValueType(type->currentData().toInt());
        order->setEnabled(!bit && (!type->currentIndex() || (t != ValueType::UInt16 && t != ValueType::Int16)));
    };
    QObject::connect(area, &QComboBox::currentIndexChanged, &ask, sync);
    QObject::connect(type, &QComboBox::currentIndexChanged, &ask, sync);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &ask);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &ask, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &ask, &QDialog::reject);
    form->addRow(buttons);
    if (ask.exec() != QDialog::Accepted) return;
    for (int row : rows) {
        auto &p = model->points[row];
        if (area->currentIndex()) p.function = Function(area->currentData().toInt());
        if (type->currentIndex() && !p.isBit()) p.type = ValueType(type->currentData().toInt());
        if (order->currentIndex() && p.registers() == 2) p.order = WordOrder(order->currentData().toInt());
        if (useScale->isChecked()) p.scale = scale->value();
        if (useOffset->isChecked()) p.offset = offset->value();
    }
    emit model->dataChanged(model->index(0, 0), model->index(model->rowCount() - 1, ColumnCount - 1));
}

} // namespace

void ModbusPanel::editPoints()
{
    auto draft = m_points;
    if (editPointTable(this, draft, addressBase(), tr("Modbus 点表")))
        setPoints(draft);
}

void ModbusPanel::setPoints(const QList<Modbus::Point> &points)
{
    m_points = points;
    if (m_activePreset >= 0 && m_activePreset < m_presets.size())
        m_presets[m_activePreset].points = points;
    updatePointsLabel();
    emit summaryChanged();
    emit pointsEdited();
}

bool ModbusPanel::editPointTable(QWidget *parent, QList<Modbus::Point> &initial, int base, const QString &title)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.resize(800, 520);
    auto *model = new PointModel(initial, base, &dialog);
    auto *search = new QLineEdit(&dialog);
    search->setObjectName("registerSearch");
    search->setPlaceholderText(tr("搜索区域或地址"));
    search->setClearButtonEnabled(true);
    connect(search, &QLineEdit::returnPressed, &dialog, [search] { search->selectAll(); });
    auto *advanced = new QCheckBox(tr("系数与偏移"), &dialog);
    advanced->setObjectName("registerAdvanced");
    advanced->setToolTip(tr("显示系数和偏移。通道值 = 原始值 × 系数 + 偏移"));
    auto *summary = new QLabel(&dialog);
    summary->setProperty("role", "note");
    auto *table = new QTableView(&dialog);
    table->setObjectName("registerTable");
    table->setModel(model);
    table->setItemDelegate(new PointDelegate(table, base));
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->setMouseTracking(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::SelectedClicked
                           | QAbstractItemView::EditKeyPressed | QAbstractItemView::AnyKeyPressed);
    table->verticalHeader()->setDefaultSectionSize(qMax(34, table->fontMetrics().height() + 16));
    table->verticalHeader()->setMinimumWidth(42);
    table->verticalHeader()->setDefaultAlignment(Qt::AlignCenter);
    auto *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Stretch);
    header->setMinimumSectionSize(88);
    auto showAdvanced = [table](bool on) {
        table->setColumnHidden(Scale, !on);
        table->setColumnHidden(Offset, !on);
    };
    connect(advanced, &QCheckBox::toggled, table, showAdvanced);
    advanced->setChecked(hasConversion(initial));
    showAdvanced(advanced->isChecked());

    auto *add = new QPushButton(tr("＋ 添加"), &dialog);
    auto *paste = new QPushButton(tr("粘贴追加"), &dialog);
    auto *batch = new QPushButton(tr("批量修改…"), &dialog);
    auto *remove = new QPushButton(tr("删除选中"), &dialog);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *save = buttons->button(QDialogButtonBox::Ok);
    save->setText(tr("保存"));
    save->setAutoDefault(false);
    save->setDefault(false);
    save->setProperty("role", "primary");
    Theme::repolish(save);
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *status = new QLabel(&dialog);
    status->setProperty("role", "hintError");
    status->setTextFormat(Qt::PlainText);
    auto message = [status](const QString &text) {
        status->setText(text);
        status->setVisible(!text.isEmpty());
    };
    auto selected = [table] {
        QList<int> rows;
        for (const auto &index : table->selectionModel()->selectedRows())
            if (!table->isRowHidden(index.row())) rows.append(index.row());
        return rows;
    };
    auto refresh = [=] {
        const QString filter = search->text().trimmed();
        int visible = 0;
        for (int i = 0; i < model->rowCount(); ++i) {
            const auto &p = model->points.at(i);
            const bool show = filter.isEmpty() || QString::number(p.address + base).contains(filter)
                || Modbus::functionName(p.function).contains(filter, Qt::CaseInsensitive);
            table->setRowHidden(i, !show);
            visible += show;
        }
        const int n = int(selected().size());
        const QString count = filter.isEmpty() ? tr("%1 个测点").arg(visible) : tr("匹配 %1 / %2").arg(visible).arg(model->rowCount());
        summary->setText(n ? tr("%1  ·  已选 %2").arg(count).arg(n) : count);
        remove->setEnabled(n > 0);
        batch->setEnabled(n > 0);
        add->setEnabled(model->rowCount() < Modbus::kMaxPoints);
    };
    auto validate = [=] {
        const bool valid = model->validate();
        save->setEnabled(model->rowCount() > 0 && valid && model->rowCount() <= Modbus::kMaxPoints);
        if (!model->rowCount())
            message(tr("请至少保留一个测点"));
        else if (model->rowCount() > Modbus::kMaxPoints)
            message(tr("最多支持 %1 个测点").arg(Modbus::kMaxPoints));
        else if (!valid)
            message(tr("红色地址超出范围，32 位数据需要两个连续寄存器。"));
        else if (!model->warnings.isEmpty())
            message(tr("有 %1 个测点的地址重叠，悬停红色地址可查看行号。").arg(model->warnings.size()));
        else
            message({});
        table->viewport()->update();
        refresh();
    };
    connect(search, &QLineEdit::textChanged, table, [=] { table->clearSelection(); refresh(); });
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, table, refresh);
    connect(model, &QAbstractItemModel::dataChanged, table, validate);
    auto append = [=](const QList<Modbus::Point> &points) {
        if (points.isEmpty()) { message(tr("没有可添加的新测点")); return; }
        if (model->rowCount() + points.size() > Modbus::kMaxPoints) {
            message(tr("最多支持 %1 个测点，还可添加 %2 个").arg(Modbus::kMaxPoints).arg(Modbus::kMaxPoints - model->rowCount()));
            return;
        }
        search->clear();
        model->append(points);
        if (hasConversion(points)) advanced->setChecked(true);
        table->scrollToBottom();
        validate();
    };
    connect(add, &QPushButton::clicked, table, [=] {
        Modbus::Point p;
        if (!model->points.isEmpty()) {
            const auto &last = model->points.last();
            p.function = last.function;
            p.type = last.type;
            p.order = last.order;
            p.address = qMin(65535, last.address + last.registers());
        }
        append({p});
        const auto cell = model->index(model->rowCount() - 1, Address);
        table->setCurrentIndex(cell);
        table->edit(cell);
    });
    // 按区域和实际地址去重，不依赖历史测点名称。
    auto *range = new QPushButton(tr("批量添加…"), &dialog);
    range->setToolTip(tr("按地址范围添加测点，跳过同一区域内已存在的起始地址。"));
    connect(range, &QPushButton::clicked, &dialog, [&dialog, model, base, append] {
        QDialog ask(&dialog);
        ask.setWindowTitle(tr("按地址范围添加"));
        auto *area = functionBox(&ask, Function::HoldingRegisters);
        auto *start = spin(&ask, base, 65535 + base, base);
        start->setToolTip(tr("首个寄存器的地址为 %1").arg(base));
        auto *count = spin(&ask, 1, Modbus::kMaxPoints, 10);
        auto *type = typeBox(&ask, ValueType::UInt16);
        auto *preview = new QLabel(&ask);
        preview->setProperty("role", "hint");
        auto refresh = [=] {
            const QList<Modbus::Point> points = Modbus::rangePoints(Function(area->currentData().toInt()), start->value() - base,
                                                                    count->value(), ValueType(type->currentData().toInt()));
            preview->setText(points.isEmpty() ? tr("超出地址范围")
                                              : tr("%1 个测点，地址范围 %2 ~ %3").arg(points.size())
                                                    .arg(points.first().address + base)
                                                    .arg(points.last().address + base + points.last().registers() - 1));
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
        const auto function = Function(area->currentData().toInt());
        QSet<int> existing;
        for (const auto &p : std::as_const(model->points))
            if (p.function == function) existing.insert(p.address);
        QList<Modbus::Point> added;
        for (auto p : Modbus::rangePoints(function, start->value() - base, count->value(),
                                          ValueType(type->currentData().toInt()))) {
            if (existing.contains(p.address)) continue;
            p.name.clear();  // 新测点与单个添加一致，沿用区域和地址作为默认显示名。
            added.append(p);
        }
        append(added);
    });
    connect(remove, &QPushButton::clicked, table, [=] {
        auto rows = selected();
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int row : rows) model->remove(row);
        validate();
    });
    connect(batch, &QPushButton::clicked, table, [=, &dialog] {
        batchEdit(&dialog, model, selected());
        if (hasConversion(model->points)) advanced->setChecked(true);
    });
    paste->setToolTip(tr("从 Excel 复制多行后追加，列顺序为区域、地址、数据类型、字序、系数、偏移。"));
    auto pasteRows = [=] {
        QList<Modbus::Point> added;
        const QString error = parseRows(QApplication::clipboard()->text(), base, added);
        if (error.isEmpty()) append(added);
        else message(error);
    };
    connect(paste, &QPushButton::clicked, table, pasteRows);
    auto *shortcut = new QShortcut(QKeySequence::Paste, table);
    shortcut->setContext(Qt::WidgetShortcut);
    connect(shortcut, &QShortcut::activated, table, pasteRows);

    auto *top = new QHBoxLayout;
    top->addWidget(search, 1);
    top->addSpacing(8);
    top->addWidget(summary);
    top->addSpacing(12);
    top->addWidget(advanced);
    auto *note = new QLabel(tr("双击单元格编辑，按住 Shift 连选多行。名称和单位在通道侧栏修改。"), &dialog);
    note->setProperty("role", "note");
    note->setToolTip(tr("首个寄存器的地址为 %1。通道值 = 原始值 × 系数 + 偏移。\n"
                        "侧栏改名不会更改原有指令目标。").arg(base));
    HelpText::attach(note);
    auto *bottom = new QHBoxLayout;
    for (auto *button : {add, range, paste, batch, remove}) {
        button->setAutoDefault(false);
        bottom->addWidget(button);
    }
    bottom->addStretch(1);
    bottom->addWidget(buttons);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    layout->addLayout(top);
    layout->addWidget(table, 1);
    layout->addWidget(status);
    layout->addWidget(note);
    layout->addLayout(bottom);
    validate();
    if (dialog.exec() != QDialog::Accepted) return false;
    initial = model->points;
    return true;
}
