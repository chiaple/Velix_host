#include "ui/customprotocoldialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidgetItem>

#include "comm/customprotocolexamples.h"
#include "comm/customprotocolstore.h"
#include "ui/codeeditor.h"
#include "ui/customprotocoldialog_parts.h"

namespace {

QComboBox *makeTypeCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    const QList<QPair<QString, QString>> types{
        {QStringLiteral("u8"), QStringLiteral("u8")},     {QStringLiteral("i8"), QStringLiteral("i8")},
        {QStringLiteral("u16"), QStringLiteral("u16")},   {QStringLiteral("i16"), QStringLiteral("i16")},
        {QStringLiteral("u32"), QStringLiteral("u32")},   {QStringLiteral("i32"), QStringLiteral("i32")},
        {QStringLiteral("f32"), QStringLiteral("f32")},   {QStringLiteral("f64"), QStringLiteral("f64")},
    };
    for (const auto &type : types)
        combo->addItem(type.first, type.second);
    return combo;
}


QString checksumKey(CustomChecksum::Type type)
{
    switch (type) {
    case CustomChecksum::Type::None:
        return QStringLiteral("none");
    case CustomChecksum::Type::Sum8:
        return QStringLiteral("sum8");
    case CustomChecksum::Type::Xor8:
        return QStringLiteral("xor8");
    case CustomChecksum::Type::Crc8:
        return QStringLiteral("crc8");
    case CustomChecksum::Type::Crc16Modbus:
        return QStringLiteral("crc16-modbus");
    case CustomChecksum::Type::Crc16Ccitt:
        return QStringLiteral("crc16-ccitt");
    case CustomChecksum::Type::Crc32:
        return QStringLiteral("crc32");
    }
    return QStringLiteral("none");
}

void setComboData(QComboBox *combo, const QVariant &data)
{
    const int index = combo->findData(data);
    if (index >= 0)
        combo->setCurrentIndex(index);
}

} // namespace

namespace CustomProtocolDialogParts {
QComboBox *makeEndianCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "小端 (little)"), QStringLiteral("little"));
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "大端 (big)"), QStringLiteral("big"));
    return combo;
}
} // namespace CustomProtocolDialogParts

CustomProtocolDialog::CustomProtocolDialog(const QJsonArray &protocols, QWidget *parent, bool embedded)
    : QDialog(parent)
    , m_embedded(embedded)
{
    if (embedded)
        setWindowFlags(Qt::Widget);
    else
        setWindowTitle(tr("自定义协议"));
    buildUi();
    loadDefinitions(protocols);
    if (m_definitions.isEmpty())
        m_definitions.append(defaultDefinition());
    refreshList(0);
    resize(1100, 780);
}

namespace {
// 脚本协议的通道写成一行「Speed[rpm], Iq[A], Temp」，跟设备发的 #CH 一样
QList<ChannelMeta> parseChannelText(const QString &text)
{
    QList<ChannelMeta> channels;
    for (const QString &part : text.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        QString name = part.trimmed();
        QString unit;
        const qsizetype open = name.indexOf(QLatin1Char('['));
        if (open > 0 && name.endsWith(QLatin1Char(']'))) {
            unit = name.mid(open + 1, name.size() - open - 2).trimmed();
            name = name.left(open).trimmed();
        }
        if (!name.isEmpty())
            channels.append({name, unit});
    }
    return channels;
}

QString channelText(const QList<ChannelMeta> &channels)
{
    QStringList parts;
    for (const ChannelMeta &channel : channels)
        parts << (channel.unit.isEmpty() ? channel.name : QStringLiteral("%1[%2]").arg(channel.name, channel.unit));
    return parts.join(QStringLiteral(", "));
}

} // namespace

bool CustomProtocolDialog::isTextFormat() const
{
    return m_format->currentData().toString() == QLatin1String("text");
}

QString CustomProtocolDialog::formatKey() const
{
    return m_format->currentData().toString();
}

void CustomProtocolDialog::updateFormatRows()
{
    const bool text = isTextFormat();
    const bool script = formatKey() == QLatin1String("script");
    const bool binary = !text && !script;
    m_basicForm->setRowVisible(m_header, binary);
    m_basicForm->setRowVisible(m_tail, binary);
    m_lengthGroup->setVisible(binary);
    m_fieldsGroup->setVisible(binary);
    m_staticGroup->setVisible(binary);
    m_checksumGroup->setVisible(binary);
    m_templateGroup->setVisible(text);
    m_scriptGroup->setVisible(script);
    if (script && m_script->toPlainText().trimmed().isEmpty()) {  // 刚切过来：先放一份例子
        m_script->setPlainText(CustomProtocolExamples::defaultScript());
        if (m_scriptChannels->text().trimmed().isEmpty())
            m_scriptChannels->setText(QStringLiteral("CH0, CH1"));
    }
    m_testHint->setText(text ? tr("粘设备实际打印的几行文字，按当前的模板解析。")
                             : tr("粘设备实际发来的十六进制字节，按当前表单里的定义解析。"));
    m_testInput->setPlaceholderText(text ? QStringLiteral("speed=1500,iq=2.31\nready")
                                         : QStringLiteral("AA 55 39 30 FE 0C 00 00"));
    updateTemplatePreview();
}

void CustomProtocolDialog::updateTemplatePreview()
{
    if (!isTextFormat())
        return;
    QStringList channels;
    QStringList statics;
    QStringList errors;
    auto collect = [&](const QString &all, QStringList *out, bool isStatic) {
        int number = 0;
        for (const QString &line : all.split(QLatin1Char('\n'))) {
            if (line.trimmed().isEmpty())
                continue;
            ++number;
            QRegularExpression pattern;
            QList<ChannelMeta> names;
            QString error;
            if (!CustomProtocolDefinition::compileTemplate(line, &pattern, &names, &error)) {
                errors << (isStatic ? tr("静态通道模板第 %1 行：%2") : tr("第 %1 行：%2")).arg(number).arg(error);
                continue;
            }
            for (const ChannelMeta &meta : names) {
                const QString item = meta.unit.isEmpty() ? meta.name : QStringLiteral("%1 (%2)").arg(meta.name, meta.unit);
                if (!out->contains(item))
                    out->append(item);
            }
        }
    };
    collect(m_templates->toPlainText(), &channels, false);
    collect(m_staticTemplates->toPlainText(), &statics, true);
    QString text;
    if (!channels.isEmpty())
        text = tr("通道：%1").arg(channels.join(tr("、")));
    if (!statics.isEmpty())
        text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + tr("静态通道：%1").arg(statics.join(tr("、")));
    if (!errors.isEmpty())
        text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + errors.join(QLatin1Char('\n'));
    if (text.isEmpty())
        text = tr("尚未填写模板");
    m_templatePreview->setText(text);
    m_templatePreview->setProperty("error", !errors.isEmpty());
    m_templatePreview->style()->unpolish(m_templatePreview);  // 换了 error 属性，样式表要重新套一次才变色
    m_templatePreview->style()->polish(m_templatePreview);
}

void CustomProtocolDialog::loadDefinitions(const QJsonArray &protocols)
{
    m_definitions.clear();
    for (const QJsonValue &value : protocols) {
        if (!value.isObject())
            continue;
        QString error;
        const CustomProtocolDefinition definition = CustomProtocolDefinition::fromJson(value.toObject(), &error);
        if (error.isEmpty())
            m_definitions.append(definition);
    }
}

CustomProtocolDefinition CustomProtocolDialog::defaultDefinition() const
{
    CustomProtocolDefinition definition;
    definition.name = QCoreApplication::translate("CustomProtocolDialog", "示例协议");
    definition.header = QByteArray::fromHex("AA55");
    definition.length.mode = CustomLength::Mode::Fixed;
    definition.length.frameLength = 4;
    CustomField field;
    field.name = QCoreApplication::translate("CustomProtocolDialog", "电压");
    field.unit = QStringLiteral("V");
    field.type = CustomFieldType::UInt16;
    field.offset = 2;
    field.scale = 0.001;
    definition.fields.append(field);
    return definition;
}

QString CustomProtocolDialog::uniqueName(const QString &base) const
{
    QSet<QString> names;
    for (const CustomProtocolDefinition &definition : m_definitions)
        names.insert(definition.name);

    QString name = base.trimmed().isEmpty() ? QCoreApplication::translate("CustomProtocolDialog", "新协议") : base.trimmed();
    if (!names.contains(name))
        return name;
    for (int i = 2;; ++i) {
        const QString candidate = QStringLiteral("%1 %2").arg(name).arg(i);
        if (!names.contains(candidate))
            return candidate;
    }
}

void CustomProtocolDialog::refreshList(int select)
{
    m_loading = true;
    {
        const QSignalBlocker blocker(m_list);
        m_list->clear();
        for (const CustomProtocolDefinition &definition : m_definitions)
            m_list->addItem(definition.name);
        if (select < 0 || select >= m_definitions.size())
            select = m_definitions.isEmpty() ? -1 : 0;
        m_current = select;
        if (select >= 0)
            m_list->setCurrentRow(select);
    }

    if (m_current >= 0)
        loadDefinition(m_current);
    m_formPage->setEnabled(m_current >= 0);
    m_error->hide();
    m_loading = false;
}

void CustomProtocolDialog::currentChanged(int row)
{
    if (m_loading || row < 0 || row == m_current)
        return;

    QString error;
    if (!commitCurrent(&error)) {
        showError(error);
        const QSignalBlocker blocker(m_list);
        m_list->setCurrentRow(m_current);
        return;
    }

    m_current = row;
    m_loading = true;
    loadDefinition(row);
    m_loading = false;
    m_error->hide();
}

bool CustomProtocolDialog::commitCurrent(QString *error)
{
    if (m_current < 0 || m_current >= m_definitions.size()) {
        if (error)
            error->clear();
        return true;
    }

    CustomProtocolDefinition definition;
    QString formError;
    if (!formDefinition(&definition, &formError)) {
        if (error)
            *error = formError;
        return false;
    }
    m_definitions[m_current] = definition;
    if (QListWidgetItem *item = m_list->item(m_current))
        item->setText(definition.name);
    if (error)
        error->clear();
    return true;
}

void CustomProtocolDialog::loadDefinition(int index)
{
    if (index < 0 || index >= m_definitions.size())
        return;

    // 文本模板、脚本没有二进制那几块：二进制的表单填示例，用户切到「二进制帧」时不是一片空白
    const CustomFormat format = m_definitions.at(index).format;
    const bool text = format != CustomFormat::Binary;
    m_name->setText(m_definitions.at(index).name);
    m_script->setPlainText(m_definitions.at(index).script);
    m_scriptChannels->setText(channelText(m_definitions.at(index).scriptChannels));
    setComboData(m_format, format == CustomFormat::Text     ? QStringLiteral("text")
                           : format == CustomFormat::Script ? QStringLiteral("script")
                                                            : QStringLiteral("binary"));
    m_templates->setPlainText(m_definitions.at(index).templates.join(QLatin1Char('\n')));
    m_staticTemplates->setPlainText(m_definitions.at(index).staticTemplates.join(QLatin1Char('\n')));
    const CustomProtocolDefinition definition = text ? defaultDefinition() : m_definitions.at(index);

    m_header->setText(QString::fromLatin1(definition.header.toHex(' ')).toUpper());
    m_tail->setText(QString::fromLatin1(definition.tail.toHex(' ')).toUpper());

    const bool fieldLength = definition.length.mode == CustomLength::Mode::Field;
    m_lengthMode->setCurrentIndex(fieldLength ? 1 : 0);
    m_frameLength->setValue(qMax(1, definition.length.frameLength));
    m_lengthOffset->setValue(definition.length.offset);
    setComboData(m_lengthSize, definition.length.size);
    setComboData(m_lengthEndian, definition.length.endian == CustomEndianness::Big ? QStringLiteral("big")
                                                                                     : QStringLiteral("little"));
    m_includesHeader->setChecked(definition.length.includesHeader);
    m_payloadStart->setValue(definition.length.payloadStart);
    m_trailerLength->setValue(definition.length.trailerLength);

    m_fields->setRowCount(0);
    m_removeField->setEnabled(false);
    for (const CustomField &field : definition.fields)
        addFieldRow(field);
    m_matchOffset->setValue(definition.matchOffset);
    m_matchBytes->setText(QString::fromLatin1(definition.matchBytes.toHex(' ')).toUpper());
    clearStaticFrames();
    for (const CustomStaticFrame &frame : definition.staticFrames)
        addStaticFrame(frame);

    setComboData(m_checksumType, checksumKey(definition.checksum.type));
    m_checksumOffset->setValue(definition.checksum.offset);
    m_checksumFrom->setValue(definition.checksum.from);
    m_checksumTo->setValue(definition.checksum.to);
    setComboData(m_checksumEndian, definition.checksum.endian == CustomEndianness::Big ? QStringLiteral("big")
                                                                                       : QStringLiteral("little"));
    m_checksumComplement->setChecked(definition.checksum.complement);
    loadSyntax(m_definitions.at(index).descriptors);

    updateLengthRows();
    updateChecksumRows();
    updateFormatRows();
    m_error->hide();
}

DescriptorSyntax CustomProtocolDialog::formSyntax() const
{
    DescriptorSyntax syntax;
    syntax.channels = m_prefixChannels->text().trimmed();
    syntax.interval = m_prefixInterval->text().trimmed();
    syntax.deviceId = m_prefixDeviceId->text().trimmed();
    syntax.statics = m_prefixStatic->text().trimmed();
    // 分隔符两边的空格多半是手滑(「, 」)：去掉。真要带空格的设备，名字、值两边的空白本来就会去掉
    syntax.assign = m_assign->text().trimmed();
    syntax.separator = m_separator->text().trimmed();
    return syntax;
}

void CustomProtocolDialog::loadSyntax(const DescriptorSyntax &syntax)
{
    m_prefixChannels->setText(syntax.channels);
    m_prefixInterval->setText(syntax.interval);
    m_prefixDeviceId->setText(syntax.deviceId);
    m_prefixStatic->setText(syntax.statics);
    m_assign->setText(syntax.assign);
    m_separator->setText(syntax.separator);
}

void CustomProtocolDialog::updateLengthRows()
{
    const bool fieldLength = m_lengthMode->currentIndex() == 1;
    m_fixedLengthPage->setVisible(!fieldLength);
    m_fieldLengthPage->setVisible(fieldLength);
    for (const StaticFrameEditor &editor : std::as_const(m_staticEditors))
        editor.lengthRow->setVisible(!fieldLength);
    const bool payload = fieldLength && !m_includesHeader->isChecked();
    m_payloadStart->setEnabled(payload);
    m_trailerLength->setEnabled(payload);
}

void CustomProtocolDialog::updateChecksumRows()
{
    const bool checked = m_checksumType->currentData().toString() != QLatin1String("none");
    m_checksumDetails->setEnabled(checked);
}

void CustomProtocolDialog::addFieldRow(const CustomField &field)
{
    addFieldRow(m_fields, field);
    m_removeField->setEnabled(true);
}

QTableWidget *CustomProtocolDialog::makeFieldTable(QWidget *parent)
{
    auto *table = new QTableWidget(parent);
    table->setColumnCount(7);
    table->setHorizontalHeaderLabels({tr("名字"), tr("单位"), tr("类型"), tr("字节序"), tr("偏移"),
                                      tr("缩放"), tr("偏移量")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    // 下拉框放在单元格里时 ResizeToContents 量不准，会把「类型」「字节序」挤成「u1」「小端 (lit」
    const int widths[] = {55, 90, 120, 65, 75, 65};
    for (int column = 1; column < 7; ++column) {
        table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Fixed);
        table->setColumnWidth(column, widths[column - 1]);
    }
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setMinimumHeight(140);
    return table;
}

void CustomProtocolDialog::addFieldRow(QTableWidget *table, const CustomField &field)
{
    const int row = table->rowCount();
    table->insertRow(row);
    table->setItem(row, 0, new QTableWidgetItem(field.name));
    table->setItem(row, 1, new QTableWidgetItem(field.unit));

    auto *type = makeTypeCombo(table);
    setComboData(type, [] (CustomFieldType value) {
        switch (value) {
        case CustomFieldType::UInt8: return QStringLiteral("u8");
        case CustomFieldType::Int8: return QStringLiteral("i8");
        case CustomFieldType::UInt16: return QStringLiteral("u16");
        case CustomFieldType::Int16: return QStringLiteral("i16");
        case CustomFieldType::UInt32: return QStringLiteral("u32");
        case CustomFieldType::Int32: return QStringLiteral("i32");
        case CustomFieldType::Float32: return QStringLiteral("f32");
        case CustomFieldType::Float64: return QStringLiteral("f64");
        }
        return QStringLiteral("u16");
    }(field.type));
    table->setCellWidget(row, 2, type);

    auto *endian = CustomProtocolDialogParts::makeEndianCombo(table);
    setComboData(endian, field.endian == CustomEndianness::Big ? QStringLiteral("big") : QStringLiteral("little"));
    table->setCellWidget(row, 3, endian);

    table->setItem(row, 4, new QTableWidgetItem(QString::number(field.offset)));
    table->setItem(row, 5, new QTableWidgetItem(QString::number(field.scale, 'g', 10)));
    table->setItem(row, 6, new QTableWidgetItem(QString::number(field.bias, 'g', 10)));
    table->setRowHeight(row, 32);
}

void CustomProtocolDialog::addStaticFrame(const CustomStaticFrame &frame)
{
    StaticFrameEditor editor;
    auto *box = new QGroupBox(m_staticGroup);
    editor.box = box;
    auto *layout = new QVBoxLayout(box);
    auto *matchRow = new QHBoxLayout;
    editor.offset = new QSpinBox(box);
    editor.offset->setRange(0, 4096);
    editor.offset->setValue(frame.matchOffset);
    editor.match = new QLineEdit(QString::fromLatin1(frame.matchBytes.toHex(' ')).toUpper(), box);
    editor.match->setPlaceholderText(tr("例如 02"));
    editor.match->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    matchRow->addWidget(new QLabel(tr("帧识别：第"), box));
    matchRow->addWidget(editor.offset);
    matchRow->addWidget(new QLabel(tr("字节起等于"), box));
    matchRow->addWidget(editor.match, 1);
    layout->addLayout(matchRow);

    editor.lengthRow = new QWidget(box);
    auto *lengthLayout = new QHBoxLayout(editor.lengthRow);
    lengthLayout->setContentsMargins(0, 0, 0, 0);
    editor.length = new QSpinBox(editor.lengthRow);
    editor.length->setRange(0, CustomProtocolDefinition::kMaxFrameLength);
    editor.length->setSpecialValueText(tr("与波形帧一致"));
    editor.length->setValue(frame.frameLength);
    lengthLayout->addWidget(new QLabel(tr("整帧字节数"), editor.lengthRow));
    lengthLayout->addWidget(editor.length);
    lengthLayout->addStretch();
    editor.lengthRow->setVisible(m_lengthMode->currentIndex() == 0);
    layout->addWidget(editor.lengthRow);

    editor.fields = makeFieldTable(box);
    editor.fields->setMinimumHeight(100);
    editor.fields->setMaximumHeight(170);
    for (const CustomField &field : frame.fields)
        addFieldRow(editor.fields, field);
    layout->addWidget(editor.fields);
    auto *buttons = new QHBoxLayout;
    auto *addField = new QPushButton(tr("＋ 字段"), box);
    auto *removeField = new QPushButton(tr("－ 删除选中字段"), box);
    auto *removeFrame = new QPushButton(tr("删除此静态帧"), box);
    buttons->addWidget(addField);
    buttons->addWidget(removeField);
    buttons->addStretch();
    buttons->addWidget(removeFrame);
    layout->addLayout(buttons);
    QTableWidget *table = editor.fields;
    connect(addField, &QPushButton::clicked, this, [table] {
        CustomField field;
        field.name = tr("状态%1").arg(table->rowCount() + 1);
        field.type = CustomFieldType::UInt8;
        addFieldRow(table, field);
    });
    connect(removeField, &QPushButton::clicked, this, [table] {
        if (table->rowCount() > 0)
            table->removeRow(table->currentRow() >= 0 ? table->currentRow() : table->rowCount() - 1);
    });
    connect(removeFrame, &QPushButton::clicked, this, [this, box] { removeStaticFrame(box); });

    m_staticLayout->addWidget(box);
    m_staticEditors.append(editor);
    renumberStaticFrames();
}

void CustomProtocolDialog::removeStaticFrame(QWidget *box)
{
    for (int k = 0; k < m_staticEditors.size(); ++k) {
        if (m_staticEditors.at(k).box == box) {
            m_staticEditors.removeAt(k);
            box->deleteLater();
            break;
        }
    }
    renumberStaticFrames();
}

void CustomProtocolDialog::clearStaticFrames()
{
    for (const StaticFrameEditor &editor : std::as_const(m_staticEditors))
        delete editor.box;
    m_staticEditors.clear();
}

void CustomProtocolDialog::renumberStaticFrames()
{
    for (int k = 0; k < m_staticEditors.size(); ++k)
        static_cast<QGroupBox *>(m_staticEditors.at(k).box)->setTitle(tr("第 %1 种静态帧").arg(k + 1));
}

void CustomProtocolDialog::removeFieldRow()
{
    if (m_fields->rowCount() == 0)
        return;
    int row = m_fields->currentRow();
    if (row < 0)
        row = m_fields->rowCount() - 1;
    m_fields->removeRow(row);
    m_removeField->setEnabled(m_fields->rowCount() > 0);
}

void CustomProtocolDialog::addProtocol()
{
    QString error;
    if (!commitCurrent(&error)) {
        showError(error);
        return;
    }
    CustomProtocolDefinition definition = defaultDefinition();
    definition.name = uniqueName(tr("新协议"));
    m_definitions.append(definition);
    refreshList(m_definitions.size() - 1);
    m_name->setFocus();
    m_name->selectAll();
}

void CustomProtocolDialog::addExample(const CustomProtocolDefinition &example)
{
    QString error;
    if (!commitCurrent(&error)) {
        showError(error);
        return;
    }
    CustomProtocolDefinition definition = example;
    definition.name = uniqueName(example.name);
    m_definitions.append(definition);
    refreshList(m_definitions.size() - 1);
}

void CustomProtocolDialog::duplicateProtocol()
{
    if (m_current < 0)
        return;
    QString error;
    if (!commitCurrent(&error)) {
        showError(error);
        return;
    }
    CustomProtocolDefinition definition = m_definitions.at(m_current);
    definition.name = uniqueName(definition.name + tr(" 副本"));
    m_definitions.append(definition);
    refreshList(m_definitions.size() - 1);
}

void CustomProtocolDialog::deleteProtocol()
{
    if (m_current < 0)
        return;
    if (QMessageBox::question(this, tr("删除协议"),
                              tr("删除「%1」？").arg(m_definitions.at(m_current).name))
        != QMessageBox::Yes) {
        return;
    }
    m_definitions.removeAt(m_current);
    refreshList(qMin(m_current, m_definitions.size() - 1));
}

bool CustomProtocolDialog::tableFields(const QTableWidget *table, QJsonArray *fields, QString *error, const QString &where)
{
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto *typeCombo = qobject_cast<QComboBox *>(table->cellWidget(row, 2));
        const auto *endianCombo = qobject_cast<QComboBox *>(table->cellWidget(row, 3));
        const QString offsetText = table->item(row, 4) ? table->item(row, 4)->text().trimmed() : QString();
        const QString scaleText = table->item(row, 5) ? table->item(row, 5)->text().trimmed() : QString();
        const QString biasText = table->item(row, 6) ? table->item(row, 6)->text().trimmed() : QString();

        bool offsetOk = true;
        const int offset = offsetText.isEmpty() ? 0 : offsetText.toInt(&offsetOk);
        if (!offsetOk) {
            if (error)
                *error = where + tr("第 %1 个字段的偏移不是整数").arg(row + 1);
            return false;
        }
        bool scaleOk = true;
        const double scale = scaleText.isEmpty() ? 1.0 : scaleText.toDouble(&scaleOk);
        if (!scaleOk) {
            if (error)
                *error = where + tr("第 %1 个字段的缩放不是数字").arg(row + 1);
            return false;
        }
        bool biasOk = true;
        const double bias = biasText.isEmpty() ? 0.0 : biasText.toDouble(&biasOk);
        if (!biasOk) {
            if (error)
                *error = where + tr("第 %1 个字段的偏移量不是数字").arg(row + 1);
            return false;
        }

        QJsonObject field;
        field[QStringLiteral("name")] = table->item(row, 0) ? table->item(row, 0)->text().trimmed() : QString();
        field[QStringLiteral("unit")] = table->item(row, 1) ? table->item(row, 1)->text().trimmed() : QString();
        field[QStringLiteral("type")] = typeCombo ? typeCombo->currentData().toString() : QStringLiteral("u16");
        field[QStringLiteral("endian")] = endianCombo ? endianCombo->currentData().toString() : QStringLiteral("little");
        field[QStringLiteral("offset")] = offset;
        field[QStringLiteral("scale")] = scale;
        field[QStringLiteral("bias")] = bias;
        fields->append(field);
    }
    return true;
}

bool CustomProtocolDialog::formDefinition(CustomProtocolDefinition *definition, QString *error) const
{
    QJsonObject json;
    json[QStringLiteral("version")] = 1;
    json[QStringLiteral("name")] = m_name->text().trimmed();
    json[QStringLiteral("descriptors")] = formSyntax().toJson();
    if (formatKey() == QLatin1String("script")) {
        CustomProtocolDefinition parsed;
        parsed.name = m_name->text().trimmed();
        parsed.format = CustomFormat::Script;
        parsed.script = m_script->toPlainText();
        parsed.scriptChannels = parseChannelText(m_scriptChannels->text());
        parsed.descriptors = formSyntax();
        if (m_current >= 0 && m_current < m_definitions.size())
            parsed.notes = m_definitions.at(m_current).notes;
        QString validation;
        if (!parsed.validate(&validation)) {
            if (error)
                *error = validation;
            return false;
        }
        *definition = parsed;
        if (error)
            error->clear();
        return true;
    }
    if (isTextFormat()) {
        json[QStringLiteral("format")] = QStringLiteral("text");
        json[QStringLiteral("templates")] = QJsonArray::fromStringList(m_templates->toPlainText().split(QLatin1Char('\n')));
        json[QStringLiteral("staticTemplates")] = QJsonArray::fromStringList(m_staticTemplates->toPlainText().split(QLatin1Char('\n')));
        if (m_current >= 0 && m_current < m_definitions.size() && !m_definitions.at(m_current).notes.isEmpty())
            json[QStringLiteral("notes")] = m_definitions.at(m_current).notes;
        QString parseError;
        const CustomProtocolDefinition parsed = CustomProtocolDefinition::fromJson(json, &parseError);
        if (!parseError.isEmpty()) {
            if (error)
                *error = parseError;
            return false;
        }
        *definition = parsed;
        if (error)
            error->clear();
        return true;
    }
    json[QStringLiteral("header")] = m_header->text();
    json[QStringLiteral("tail")] = m_tail->text();

    QJsonObject length;
    if (m_lengthMode->currentIndex() == 1) {
        length[QStringLiteral("mode")] = QStringLiteral("field");
        length[QStringLiteral("offset")] = m_lengthOffset->value();
        length[QStringLiteral("size")] = m_lengthSize->currentData().toInt();
        length[QStringLiteral("endian")] = m_lengthEndian->currentData().toString();
        length[QStringLiteral("includesHeader")] = m_includesHeader->isChecked();
        length[QStringLiteral("payloadStart")] = m_payloadStart->value();
        length[QStringLiteral("trailerLength")] = m_trailerLength->value();
    } else {
        length[QStringLiteral("mode")] = QStringLiteral("fixed");
        length[QStringLiteral("frame")] = m_frameLength->value();
    }
    json[QStringLiteral("length")] = length;

    QJsonArray fields;
    if (!tableFields(m_fields, &fields, error, QString()))
        return false;
    json[QStringLiteral("fields")] = fields;
    if (!m_matchBytes->text().trimmed().isEmpty())
        json[QStringLiteral("match")] = QJsonObject{{QStringLiteral("offset"), m_matchOffset->value()},
                                                    {QStringLiteral("bytes"), m_matchBytes->text()}};

    QJsonArray staticFrames;
    for (int k = 0; k < m_staticEditors.size(); ++k) {
        const StaticFrameEditor &editor = m_staticEditors.at(k);
        const QString where = tr("第 %1 种静态帧：").arg(k + 1);
        QJsonArray staticFields;
        if (!tableFields(editor.fields, &staticFields, error, where))
            return false;
        QJsonObject frame{{QStringLiteral("match"), QJsonObject{{QStringLiteral("offset"), editor.offset->value()},
                                                                {QStringLiteral("bytes"), editor.match->text()}}},
                          {QStringLiteral("fields"), staticFields}};
        if (m_lengthMode->currentIndex() == 0 && editor.length->value() > 0)
            frame[QStringLiteral("frame")] = editor.length->value();
        staticFrames.append(frame);
    }
    if (!staticFrames.isEmpty())
        json[QStringLiteral("staticFrames")] = staticFrames;

    QJsonObject checksum;
    const QString checksumType = m_checksumType->currentData().toString();
    checksum[QStringLiteral("type")] = checksumType;
    if (checksumType != QLatin1String("none")) {
        checksum[QStringLiteral("offset")] = m_checksumOffset->value();
        checksum[QStringLiteral("from")] = m_checksumFrom->value();
        checksum[QStringLiteral("to")] = m_checksumTo->value();
        checksum[QStringLiteral("endian")] = m_checksumEndian->currentData().toString();
        checksum[QStringLiteral("complement")] = m_checksumComplement->isChecked();
    }
    json[QStringLiteral("checksum")] = checksum;

    QString parseError;
    const CustomProtocolDefinition parsed = CustomProtocolDefinition::fromJson(json, &parseError);
    if (!parseError.isEmpty()) {
        if (error)
            *error = parseError;
        return false;
    }
    *definition = parsed;
    if (error)
        error->clear();
    return true;
}

bool CustomProtocolDialog::commit(QString *error)
{
    if (!commitCurrent(error))
        return false;
    CustomProtocolStore store;
    if (!store.setDefinitions(m_definitions, error))
        return false;
    m_definitions = store.definitions();
    return true;
}

void CustomProtocolDialog::save()
{
    QString error;
    if (!commit(&error)) {
        showError(error);
        return;
    }
    accept();
}

QJsonArray CustomProtocolDialog::protocols() const
{
    QJsonArray array;
    for (const CustomProtocolDefinition &definition : m_definitions)
        array.append(definition.toJson());
    return array;
}

void CustomProtocolDialog::showError(const QString &message)
{
    m_error->setText(message);
    m_error->show();
}
