#include "ui/parametertile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QEvent>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QVBoxLayout>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "ui/helptext.h"
#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

enum Column { NameColumn, AddressColumn, NoteColumn, ValueColumn, UnitColumn, NewColumn, WriteColumn, ColumnCount };
} // namespace

ParameterTile::ParameterTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_table(new QTableWidget(this))
    , m_status(new QLabel(this))
    , m_timer(new QTimer(this))
{
    m_table->setColumnCount(ColumnCount);
    // 名称：设备给的或用户起的；通道：这一路在设备里的位置(Modbus 寄存器地址 40001，别的连接方式 CH0)
    m_table->setHorizontalHeaderLabels({tr("名称"), tr("通道"), tr("备注"), tr("当前值"), tr("单位"), tr("新值"), QString()});
    m_table->verticalHeader()->hide();
    m_table->setSelectionMode(QAbstractItemView::NoSelection);
    // 只有「备注」那一格能改(别的格子去掉了可编辑的标记)：双击写
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    // 列宽跟资源管理器一样自己拖：按住表头两列之间的分隔线拖动，双击分隔线按内容自动调宽。拖过的存进布局
    QHeaderView *header = m_table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(false);
    header->setMinimumSectionSize(36);
    connect(header, &QHeaderView::sectionResized, this, [this, header] {
        if (m_applyingWidths)
            return;  // 程序自己调的(备注占剩下的地方)，不算用户拖的
        m_columnWidths.clear();
        for (int column = 0; column < ColumnCount; ++column)
            m_columnWidths.append(header->sectionSize(column));
    });
    connect(header, &QHeaderView::sectionHandleDoubleClicked, m_table, &QTableView::resizeColumnToContents);
    // 右键表头：调乱了一下恢复(「备注」重新占剩下的地方)
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QWidget::customContextMenuRequested, this, [this, header](const QPoint &pos) {
        QMenu menu;
        fillHeaderMenu(&menu);
        menu.exec(header->mapToGlobal(pos));
    });
    m_table->viewport()->installEventFilter(this);
    applyColumnWidths();
    m_table->verticalHeader()->setDefaultSectionSize(30);

    m_status->setProperty("role", "hint");
    m_status->setWordWrap(true);

    m_content = new QWidget(this);
    auto *layout = new QVBoxLayout(m_content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(m_table, 1);

    // 写其他参数：要写的不在表里(Modbus：只写不读、没加进读取列表的寄存器)，填名字或地址直接写
    m_direct = new QWidget(this);
    auto *direct = new QHBoxLayout(m_direct);
    direct->setContentsMargins(0, 0, 0, 0);
    direct->setSpacing(8);
    m_directAddress = new QLineEdit(m_direct);
    m_directValue = new QLineEdit(m_direct);
    m_directValue->setPlaceholderText(tr("值"));
    auto *directWrite = new QPushButton(tr("写入"), m_direct);
    directWrite->setProperty("size", "small");
    connect(directWrite, &QPushButton::clicked, this, &ParameterTile::writeDirect);
    connect(m_directValue, &QLineEdit::returnPressed, this, &ParameterTile::writeDirect);
    // 名字填完按回车跳到值
    connect(m_directAddress, &QLineEdit::returnPressed, m_directValue, qOverload<>(&QWidget::setFocus));
    direct->addWidget(m_directAddress, 1);
    direct->addWidget(m_directValue, 1);
    direct->addWidget(directWrite);
    layout->addWidget(m_direct);
    layout->addWidget(m_status);
    enableSettings();
    setContent(m_content);
    titleSizeChanged(titleSize());

    // 改了备注：按设备给的名字记下来(rebuild 里填表时信号是挡住的，到这里的都是用户改的)
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item->column() != NoteColumn || item->row() >= m_listed.size())
            return;
        const QString name = deviceName(m_listed.at(item->row()));
        const QString text = item->text().trimmed();
        if (text.isEmpty())
            m_notes.remove(name);
        else
            m_notes.insert(name, text);
    });
    connect(m_store, &ChannelStore::channelsChanged, this, &ParameterTile::refresh);
    connect(m_timer, &QTimer::timeout, this, &ParameterTile::refresh);
    // 显示时才启动刷新；隐藏页面保留数据与配置，不重建表格。
    m_timer->setInterval(200);  // 当前值每秒刷新 5 次，够看了，也不会闪
    refresh();
}

void ParameterTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    m_timer->start();
}
void ParameterTile::hideEvent(QHideEvent *event)
{
    m_timer->stop();
    Tile::hideEvent(event);
}

void ParameterTile::titleSizeChanged(const QSize &size)
{
    if (m_content)  // 表格从名字下面开始
        m_content->layout()->setContentsMargins(0, size.height() + 4, 0, 0);
}

QList<int> ParameterTile::rows() const
{
    QList<int> result;
    if (m_showAll) {
        for (int i = 0; i < m_store->count(); ++i)
            result.append(i);
        return result;
    }
    for (int channel : m_channels) {
        if (channel >= 0 && channel < m_store->count())
            result.append(channel);
    }
    return result;
}

QString ParameterTile::deviceName(int channel) const
{
    const ChannelStore::Channel &c = m_store->channel(channel);
    return c.deviceName.isEmpty() ? c.name : c.deviceName;
}

void ParameterTile::fillHeaderMenu(QMenu *menu)
{
    menu->addAction(tr("恢复默认列宽"), this, [this] {
        m_columnWidths.clear();
        applyColumnWidths();
    });
}

void ParameterTile::applyColumnWidths()
{
    m_applyingWidths = true;
    if (m_columnWidths.size() == ColumnCount) {
        for (int column = 0; column < ColumnCount; ++column)
            m_table->setColumnWidth(column, qMax(36, m_columnWidths.at(column)));
    } else {
        // 没拖过：别的列用默认宽度，「备注」占剩下的地方
        const int defaults[] = {80, 60, 0, 80, 56, 90, 50};
        int used = 0;
        for (int column = 0; column < ColumnCount; ++column) {
            if (column == NoteColumn)
                continue;
            m_table->setColumnWidth(column, defaults[column]);
            used += defaults[column];
        }
        m_table->setColumnWidth(NoteColumn, qMax(36, m_table->viewport()->width() - used));
    }
    m_applyingWidths = false;
}

bool ParameterTile::eventFilter(QObject *watched, QEvent *event)
{
    // 看的是表格本身的大小：控件刚建好、布局还没排完时，控件的大小跟表格最后的大小对不上
    if (watched == m_table->viewport() && event->type() == QEvent::Resize && m_columnWidths.isEmpty())
        applyColumnWidths();
    return Tile::eventFilter(watched, event);
}

QString ParameterTile::nameText(const ChannelStore::Channel &channel) const
{
    // 名字就是地址(还没起名)：不在两列里重复写地址，跟侧边栏一样写「未命名」
    return channel.unnamed() ? tr("未命名") : channel.name;
}

QString ParameterTile::commandFor(const QString &name, const QString &value) const
{
    QString command = m_template;
    command.replace(QStringLiteral("${name}"), name);
    command.replace(QStringLiteral("${value}"), value);
    return command;
}

void ParameterTile::refresh()
{
    const QList<int> listed = rows();
    QStringList names;
    for (int channel : listed)
        names.append(deviceName(channel));
    if (listed != m_listed || names != m_listedNames)
        rebuild();
    refreshOtherRow();
    for (int row = 0; row < m_listed.size() && row < m_table->rowCount(); ++row) {
        const ChannelStore::Channel &channel = m_store->channel(m_listed.at(row));
        const float value = m_store->valueBefore(m_listed.at(row), displayLag());  // 暂停时跟示波器停在同一刻
        QTableWidgetItem *item = m_table->item(row, ValueColumn);
        const QString text = formatValue(double(value), m_format, m_decimals);
        if (item && item->text() != text)
            item->setText(text);
        if (QTableWidgetItem *name = m_table->item(row, NameColumn)) {
            const QString shown = nameText(channel);
            if (name->text() != shown) {
                name->setText(shown);
                name->setForeground(channel.unnamed() ? Theme::color(QStringLiteral("mutedText"))
                                                      : Theme::color(QStringLiteral("text")));
            }
        }
        if (QTableWidgetItem *address = m_table->item(row, AddressColumn); address && address->text() != channel.address)
            address->setText(channel.address);
        if (QTableWidgetItem *unit = m_table->item(row, UnitColumn); unit && unit->text() != channel.unit)
            unit->setText(channel.unit);
    }
    if (m_listed.isEmpty())
        m_status->setText(tr("尚无通道：连接设备后此处列出各通道的当前值。Modbus 连接中配置的每个点对应一行"));
    else if (m_status->text().startsWith(tr("尚无通道")))
        m_status->clear();
}

QString ParameterTile::formatValue(double value, Format format, int decimals)
{
    if (!std::isfinite(value))
        return QStringLiteral("—");
    const bool integer = value == std::floor(value) && std::abs(value) < 4294967296.0;
    if (format == Format::Decimal || !integer)
        return QString::number(value, 'f', decimals);
    // 负数按补码：16 位放得下就按 16 位，不然按 32 位
    const bool wide = value > 65535.0 || value < -32768.0;
    const quint32 bits = wide ? quint32(qint64(value)) : quint32(quint16(qint32(value)));
    const int width = wide ? 32 : 16;
    if (format == Format::Hex)
        return QStringLiteral("0x%1").arg(bits, width / 4, 16, QLatin1Char('0')).toUpper().replace(QStringLiteral("0X"), QStringLiteral("0x"));
    QString binary = QStringLiteral("%1").arg(bits, width, 2, QLatin1Char('0'));
    for (int i = width - 4; i > 0; i -= 4)
        binary.insert(i, QLatin1Char(' '));  // 四位一组，好数
    return binary;
}

void ParameterTile::rebuild()
{
    // 换通道时，已经填了但还没写的新值按通道留着，不然设备一发 #CH 就把用户填了一半的清掉
    QHash<int, QString> typed;
    for (int row = 0; row < m_listed.size() && row < m_table->rowCount(); ++row) {
        if (auto *edit = qobject_cast<QLineEdit *>(m_table->cellWidget(row, NewColumn)))
            typed.insert(m_listed.at(row), edit->text());
    }

    m_listed = rows();
    m_listedNames.clear();
    for (int channel : std::as_const(m_listed))
        m_listedNames.append(deviceName(channel));
    const QSignalBlocker blocker(m_table);  // 填表不算用户改备注
    m_table->setRowCount(0);
    m_table->setRowCount(int(m_listed.size()));
    for (int row = 0; row < m_listed.size(); ++row) {
        const int channel = m_listed.at(row);
        const Qt::ItemFlags readOnly = Qt::ItemIsEnabled;
        auto *name = new QTableWidgetItem(nameText(m_store->channel(channel)));
        if (m_store->channel(channel).unnamed())
            name->setForeground(Theme::color(QStringLiteral("mutedText")));
        name->setToolTip(m_store->channel(channel).unnamed()
                             ? tr("尚未命名：在侧边栏通道列表中双击命名。发送时 ${name} 替换为「%1」").arg(deviceName(channel))
                             : tr("发送时 ${name} 换成「%1」").arg(deviceName(channel)));
        name->setFlags(readOnly);
        m_table->setItem(row, NameColumn, name);
        auto *address = new QTableWidgetItem(m_store->channel(channel).address);
        address->setFlags(readOnly);
        address->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_table->setItem(row, AddressColumn, address);
        auto *note = new QTableWidgetItem(m_notes.value(deviceName(channel)));
        note->setToolTip(tr("双击填写备注，例如该地址的含义、正常范围等"));
        note->setFlags(Qt::ItemIsEnabled | Qt::ItemIsEditable);
        m_table->setItem(row, NoteColumn, note);
        auto *value = new QTableWidgetItem;
        value->setFlags(readOnly);
        value->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_table->setItem(row, ValueColumn, value);
        auto *unit = new QTableWidgetItem(m_store->channel(channel).unit);
        unit->setFlags(readOnly);
        m_table->setItem(row, UnitColumn, unit);

        auto *edit = new QLineEdit(typed.value(channel), m_table);
        edit->setPlaceholderText(tr("新值"));
        edit->setProperty("role", "cellInput");
        edit->setAlignment(Qt::AlignRight);
        connect(edit, &QLineEdit::returnPressed, this, [this, edit] {
            for (int r = 0; r < m_table->rowCount(); ++r) {
                if (m_table->cellWidget(r, NewColumn) == edit)
                    writeRow(r);
            }
        });
        m_table->setCellWidget(row, NewColumn, edit);
        auto *write = new QPushButton(tr("写入"), m_table);
        write->setProperty("size", "small");
        write->setToolTip(tr("把新值发给设备"));
        connect(write, &QPushButton::clicked, this, [this, write] {
            for (int r = 0; r < m_table->rowCount(); ++r) {
                if (m_table->cellWidget(r, WriteColumn) == write)
                    writeRow(r);
            }
        });
        m_table->setCellWidget(row, WriteColumn, write);
    }
}

void ParameterTile::writeRow(int row)
{
    if (row < 0 || row >= m_listed.size())
        return;
    auto *edit = qobject_cast<QLineEdit *>(m_table->cellWidget(row, NewColumn));
    const QString value = edit ? edit->text().trimmed() : QString();
    if (value.isEmpty()) {
        m_status->setText(tr("「%1」尚未填写新值").arg(m_store->channel(m_listed.at(row)).name));
        return;
    }
    const QString command = commandFor(deviceName(m_listed.at(row)), value);
    emit commandRequested(command.toUtf8() + m_lineEnding);
    m_status->setText(tr("已发送 %1。写没写成看终端，当前值会跟着变").arg(command));
}

void ParameterTile::refreshOtherRow()
{
    if (m_direct->isHidden() == m_showOther)
        m_direct->setVisible(m_showOther);
    if (!m_directAddress->placeholderText().isEmpty())
        return;
    // 填什么都换成写命令模板里的 ${name}：Modbus 填地址(40101)或点名，别的设备填参数名
    m_directAddress->setPlaceholderText(tr("名称或通道"));
    m_directAddress->setToolTip(tr("表里没有的也能写，换成写命令模板里的 ${name}。\n"
                                   "Modbus：通道就是寄存器地址，保持寄存器写 40001 这种，线圈写 00001 这种，或者「寄存器…」里点的名字"));
    m_directValue->setToolTip(tr("换成写命令模板里的 ${value}。Modbus 按地址写只能写整数(-32768 ~ 65535)"));
}

void ParameterTile::writeDirect()
{
    const QString address = m_directAddress->text().trimmed();
    const QString value = m_directValue->text().trimmed();
    if (address.isEmpty() || value.isEmpty()) {
        m_status->setText(tr("写其他参数：名称或通道、值都要填"));
        return;
    }
    const QString command = commandFor(address, value);
    emit commandRequested(command.toUtf8() + m_lineEnding);
    m_status->setText(tr("已发送 %1。写没写成看终端").arg(command));
}

QJsonObject ParameterTile::exportValues() const
{
    QJsonArray params;
    for (int channel : m_listed) {
        const ChannelStore::Channel &c = m_store->channel(channel);
        const float latest = m_store->latestValue(channel);
        if (!std::isfinite(latest))
            continue;  // 没值的不存
        QJsonObject param{{"name", deviceName(channel)}, {"value", double(latest)}};
        if (!c.unit.isEmpty())
            param.insert("unit", c.unit);
        if (m_notes.contains(deviceName(channel)))
            param.insert("note", m_notes.value(deviceName(channel)));  // 只是给人看的，写回去时不用
        params.append(param);
    }
    return {{"velixParams", 1}, {"params", params}};
}

QList<QByteArray> ParameterTile::commandsFromFile(const QJsonObject &file, QString *error) const
{
    QList<QByteArray> commands;
    if (!file.value("params").isArray()) {
        if (error)
            *error = tr("不是参数文件(没有 params)");
        return {};
    }
    const QJsonArray params = file.value("params").toArray();
    for (int i = 0; i < params.size(); ++i) {
        const QJsonObject param = params.at(i).toObject();
        const QString name = param.value("name").toString().trimmed();
        const QJsonValue value = param.value("value");
        if (name.isEmpty() || !(value.isDouble() || value.isString())) {
            if (error)
                *error = tr("第 %1 个参数缺名字或值").arg(i + 1);
            return {};
        }
        const QString text = value.isDouble() ? QString::number(value.toDouble(), 'g', 10) : value.toString().trimmed();
        commands.append(commandFor(name, text).toUtf8() + m_lineEnding);
    }
    return commands;
}

void ParameterTile::exportToFile()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("导出参数"), tr("参数.json"), tr("参数文件 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("导出参数"), tr("写不进去：%1").arg(file.errorString()));
        return;
    }
    const QJsonObject json = exportValues();
    file.write(QJsonDocument(json).toJson());
    m_status->setText(tr("导出了 %1 个参数").arg(json.value("params").toArray().size()));
}

void ParameterTile::writeFromFile()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("从文件写入参数"), QString(), tr("参数文件 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("从文件写入参数"), tr("打不开：%1").arg(file.errorString()));
        return;
    }
    QString error;
    const QList<QByteArray> commands = commandsFromFile(QJsonDocument::fromJson(file.readAll()).object(), &error);
    if (commands.isEmpty()) {
        QMessageBox::warning(this, tr("从文件写入参数"), error.isEmpty() ? tr("文件里没有参数") : error);
        return;
    }
    QStringList preview;
    for (int i = 0; i < commands.size() && i < 8; ++i)
        preview << QString::fromUtf8(commands.at(i)).trimmed();
    if (commands.size() > 8)
        preview << tr("…共 %1 条").arg(commands.size());
    if (QMessageBox::question(this, tr("从文件写入参数"),
                              tr("要给设备发这 %1 条命令：\n\n%2").arg(commands.size()).arg(preview.join(QLatin1Char('\n'))))
        != QMessageBox::Yes)
        return;
    for (const QByteArray &command : commands)
        emit commandRequested(command);
    m_status->setText(tr("从文件发了 %1 条。写没写成看终端").arg(commands.size()));
}

void ParameterTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("导出当前值…"), this, &ParameterTile::exportToFile)->setEnabled(!m_listed.isEmpty());
    menu->addAction(tr("从文件写入…"), this, &ParameterTile::writeFromFile);
}

void ParameterTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("参数表设置"));

    auto *command = new QLineEdit(m_template, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setMinimumWidth(260);
    auto *commandHint = new QLabel(tr("${name} 替换为设备提供的通道名，${value} 替换为填写的新值。\n"
                                      "Modbus 连接使用默认的「W ${name} ${value}」；其他设备请改为其支持的格式"),
                                   &dialog);
    commandHint->setProperty("role", "hint");
    HelpText::attach(commandHint);
    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);
    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 8);
    decimals->setValue(m_decimals);

    auto *format = new QComboBox(&dialog);
    format->addItem(tr("十进制"), int(Format::Decimal));
    format->addItem(tr("十六进制"), int(Format::Hex));
    format->addItem(tr("二进制"), int(Format::Binary));
    format->setToolTip(tr("十六进制和二进制仅适用于整数"));
    format->setCurrentIndex(format->findData(int(m_format)));
    auto *showOther = new QCheckBox(tr("在表格下方显示「写入其他参数」"), &dialog);
    showOther->setChecked(m_showOther);
    auto *showAll = new QCheckBox(tr("显示全部通道"), &dialog);
    showAll->setToolTip(tr("包含后续新增的通道"));
    showAll->setChecked(m_showAll);
    auto *list = new QListWidget(&dialog);
    for (int i = 0; i < m_store->count(); ++i) {
        auto *item = new QListWidgetItem(m_store->channel(i).name, list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(m_showAll || m_channels.contains(i) ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, i);
    }
    list->setEnabled(!m_showAll);
    list->setMinimumHeight(140);
    connect(showAll, &QCheckBox::toggled, list, [list](bool all) { list->setEnabled(!all); });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("写入命令模板"), command);
    form->addRow(QString(), commandHint);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("当前值显示"), format);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(QString(), showOther);
    form->addRow(tr("显示通道"), showAll);
    form->addRow(QString(), list);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_template = command->text().trimmed().isEmpty() ? QStringLiteral("W ${name} ${value}") : command->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    m_decimals = decimals->value();
    m_format = Format(format->currentData().toInt());
    m_showOther = showOther->isChecked();
    m_showAll = showAll->isChecked();
    m_channels.clear();
    for (int row = 0; row < list->count(); ++row) {
        if (list->item(row)->checkState() == Qt::Checked)
            m_channels.append(list->item(row)->data(Qt::UserRole).toInt());
    }
    m_listed.clear();  // 小数位数可能变了：重新列一遍
    refresh();
}

// 保存：{"showAll": true, "channels": [0, 2], "command": "W ${name} ${value}", "lineEnding": "\r\n", "decimals": 3, "format": 0, "notes": {"40001": "电机转速"}, "showOther": true, "columnWidths": [90, 70, 180, 90, 50, 100, 56]}
QJsonObject ParameterTile::saveSettings() const
{
    QJsonArray channels;
    for (int channel : m_channels)
        channels.append(channel);
    QJsonObject notes;
    for (auto it = m_notes.cbegin(); it != m_notes.cend(); ++it)
        notes.insert(it.key(), it.value());
    QJsonArray widths;  // 用户拖过的列宽；没拖过是空的(备注占剩下的地方)
    for (int width : m_columnWidths)
        widths.append(width);
    return {{"showAll", m_showAll}, {"channels", channels}, {"command", m_template},
            {"lineEnding", QString::fromLatin1(m_lineEnding)}, {"decimals", m_decimals}, {"format", int(m_format)},
            {"notes", notes}, {"showOther", m_showOther}, {"columnWidths", widths}};
}

void ParameterTile::loadSettings(const QJsonObject &settings)
{
    m_showAll = settings.value("showAll").toBool(true);
    m_channels.clear();
    for (const QJsonValue &value : settings.value("channels").toArray())
        m_channels.append(value.toInt());
    const QString command = settings.value("command").toString().trimmed();
    m_template = command.isEmpty() ? QStringLiteral("W ${name} ${value}") : command;
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_decimals = qBound(0, settings.value("decimals").toInt(3), 8);
    m_format = Format(qBound(0, settings.value("format").toInt(0), 2));
    m_showOther = settings.value("showOther").toBool(true);
    m_columnWidths.clear();
    const QJsonArray widths = settings.value("columnWidths").toArray();
    if (widths.size() == ColumnCount) {
        for (const QJsonValue &width : widths)
            m_columnWidths.append(width.toInt());
    }
    applyColumnWidths();
    m_notes.clear();
    const QJsonObject notes = settings.value("notes").toObject();
    for (auto it = notes.constBegin(); it != notes.constEnd(); ++it) {
        if (!it.value().toString().trimmed().isEmpty())
            m_notes.insert(it.key(), it.value().toString().trimmed());
    }
    m_listed.clear();
    refresh();
}

void ParameterTile::channelRemoved(int index)
{
    QList<int> kept;
    for (int channel : std::as_const(m_channels)) {
        const int moved = afterRemoval(channel, index, -1);
        if (moved >= 0)
            kept.append(moved);
    }
    m_channels = kept;
}

void ParameterTile::channelInserted(int index)
{
    for (int &channel : m_channels)
        channel = afterInsertion(channel, index);
}
