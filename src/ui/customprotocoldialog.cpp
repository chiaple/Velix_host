#include "ui/customprotocoldialog.h"

#include <QCoreApplication>
#include <QStyle>

#include <QRegularExpression>

#include <QCheckBox>
#include <QClipboard>
#include <QFileDialog>
#include <QGuiApplication>
#include <QFile>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "comm/customprotocolexamples.h"
#include "comm/protocolcodegen.h"
#include "comm/customprotocolstore.h"
#include "comm/scriptprotocol.h"
#include "data/functionscript.h"
#include "ui/codeeditor.h"
#include "ui/theme.h"
#include "ui/helptext.h"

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

QComboBox *makeEndianCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "小端 (little)"), QStringLiteral("little"));
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "大端 (big)"), QStringLiteral("big"));
    return combo;
}

QComboBox *makeSizeCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "1 字节"), 1);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "2 字节"), 2);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "4 字节"), 4);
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

QComboBox *makeChecksumCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "不校验"), QStringLiteral("none"));
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "和 (sum8)"), QStringLiteral("sum8"));
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "异或 (xor8)"), QStringLiteral("xor8"));
    combo->addItem(QStringLiteral("CRC8"), QStringLiteral("crc8"));
    combo->addItem(QStringLiteral("CRC16 (Modbus)"), QStringLiteral("crc16-modbus"));
    combo->addItem(QStringLiteral("CRC16 (CCITT)"), QStringLiteral("crc16-ccitt"));
    combo->addItem(QStringLiteral("CRC32"), QStringLiteral("crc32"));
    return combo;
}

void setComboData(QComboBox *combo, const QVariant &data)
{
    const int index = combo->findData(data);
    if (index >= 0)
        combo->setCurrentIndex(index);
}

// 把 "AA 55" / "0xAA, 0x55" 这种粘贴文本转成字节；格式不对返回 false
bool parseHexBytes(const QString &text, QByteArray *out, QString *error)
{
    QString cleaned = text.trimmed();
    cleaned.replace(QStringLiteral("0x"), QString(), Qt::CaseInsensitive);
    QString digits;
    digits.reserve(cleaned.size());
    for (const QChar c : cleaned) {
        if (c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char('_') || c == QLatin1Char('-'))
            continue;
        const bool hex = c.isDigit() || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
                         || (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
        if (!hex) {
            if (error)
                *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制里出现了不认识的字符「%1」").arg(c);
            return false;
        }
        digits.append(c);
    }
    if (digits.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "先粘一些十六进制字节");
        return false;
    }
    if (digits.size() % 2 != 0) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制须为完整字节，例如 AA 55");
        return false;
    }
    *out = QByteArray::fromHex(digits.toLatin1());
    if (out->size() * 2 != digits.size()) {
        if (error)
            *error = QCoreApplication::translate("CustomProtocolDialog", "十六进制解析失败");
        return false;
    }
    return true;
}

} // namespace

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

void CustomProtocolDialog::buildUi()
{
    auto *hint = new QLabel(tr("左边选一个协议，右边填帧格式；「解析测试」里可以粘设备实际发的数据验证。\n"
                               "设备发二进制帧选「二进制帧」，帧头 / 帧尾写十六进制，字段偏移可以是负数（从帧尾倒数）；"
                               "设备打印一行行文字选「文本模板」。"),
                            this);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);
    HelpText::attach(hint);

    // 左边：协议列表 + 新建 / 复制 / 删除
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(180);
    m_list->setMaximumWidth(240);
    // 「＋ 新建」点开是菜单：空白协议，或者从内置示例复制一份改
    auto *add = new QPushButton(tr("＋ 新建"), this);
    auto *addMenu = new QMenu(add);
    addMenu->setToolTipsVisible(true);
    addMenu->addAction(tr("空白协议"), this, &CustomProtocolDialog::addProtocol);
    addMenu->addSection(tr("从示例新建"));
    for (const CustomProtocolExamples::Example &example : CustomProtocolExamples::all()) {
        QAction *action = addMenu->addAction(example.title);
        action->setToolTip(example.description);
        const CustomProtocolDefinition definition = example.definition;
        connect(action, &QAction::triggered, this, [this, definition] { addExample(definition); });
    }
    add->setMenu(addMenu);
    auto *duplicate = new QPushButton(tr("复制"), this);
    auto *remove = new QPushButton(tr("删除"), this);
    auto *listButtons = new QHBoxLayout;
    listButtons->addWidget(add);
    listButtons->addWidget(duplicate);
    listButtons->addWidget(remove);
    auto *left = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(new QLabel(tr("协议"), left));
    leftLayout->addWidget(m_list, 1);
    leftLayout->addLayout(listButtons);

    // 右边：帧格式 + 解析测试
    auto *tabs = new QTabWidget(this);
    m_formPage = new QWidget;
    auto *formLayout = new QVBoxLayout(m_formPage);
    formLayout->setContentsMargins(8, 8, 8, 8);
    formLayout->setSpacing(8);

    // 基本信息
    auto *basic = new QGroupBox(tr("基本信息"), m_formPage);
    auto *basicForm = new QFormLayout(basic);
    m_basicForm = basicForm;
    m_name = new QLineEdit(basic);
    m_format = new QComboBox(basic);
    m_format->addItem(tr("二进制帧（帧头、长度、字段、校验）"), QStringLiteral("binary"));
    m_format->addItem(tr("文本模板（按行匹配，如 speed=1500,iq=2.3）"), QStringLiteral("text"));
    m_format->addItem(tr("JavaScript 函数（适用于变长帧、混合帧等复杂协议）"), QStringLiteral("script"));
    m_header = new QLineEdit(basic);
    m_header->setPlaceholderText(tr("例如 AA 55；没有帧头就留空"));
    m_tail = new QLineEdit(basic);
    m_tail->setPlaceholderText(tr("例如 0D 0A；没有帧尾就留空"));
    basicForm->addRow(tr("协议名"), m_name);
    basicForm->addRow(tr("格式"), m_format);
    basicForm->addRow(tr("帧头"), m_header);
    basicForm->addRow(tr("帧尾"), m_tail);
    formLayout->addWidget(basic);

    // 文本模板：一行一个模板，下面实时列出拆出来的通道
    m_templateGroup = new QGroupBox(tr("模板"), m_formPage);
    auto *templateLayout = new QVBoxLayout(m_templateGroup);
    auto *templateHint = new QLabel(
        tr("每行一个模板，设备发送的每行文本按匹配的模板拆分。{名字} 或 {名字:单位} 处为一个数值，"
           "{*} 匹配需忽略的任意文本（例如开头的时间戳），空格匹配任意数量的空白，其余字符须完全一致。\n"
           "未匹配的行作为普通文本显示在终端中。多个模板中的同名字段属于同一通道"),
        m_templateGroup);
    templateHint->setProperty("role", "hint");
    templateHint->setWordWrap(true);
    HelpText::attach(templateHint);
    m_templates = new QPlainTextEdit(m_templateGroup);
    m_templates->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_templates->setPlaceholderText(tr("speed={Speed:rpm},iq={Iq:A}\n{*}T={Temp:°C}"));
    m_templates->setMinimumHeight(110);
    m_templatePreview = new QLabel(m_templateGroup);
    m_templatePreview->setProperty("role", "hint");
    m_templatePreview->setWordWrap(true);
    // 静态通道模板：对上的行按名字更新静态通道(跟 #VAL 一样)，设备格式固定、带不了名字时用
    auto *staticHint = new QLabel(tr("静态通道模板(可选)：用于模式、故障码等仅在变化时发送的值。匹配的行按名称更新静态通道，"
                                     "未包含的通道保持原值。设备发送的格式不是「名字=值」时使用，例如「$CFG,{模式},{目标转速:rpm}」"),
                                  m_templateGroup);
    staticHint->setProperty("role", "hint");
    staticHint->setWordWrap(true);
    HelpText::attach(staticHint);
    m_staticTemplates = new QPlainTextEdit(m_templateGroup);
    m_staticTemplates->setObjectName(QStringLiteral("staticTemplates"));
    m_staticTemplates->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_staticTemplates->setPlaceholderText(QStringLiteral("$CFG,{模式},{目标转速:rpm}"));
    m_staticTemplates->setMinimumHeight(70);
    m_staticTemplates->setMaximumHeight(110);
    templateLayout->addWidget(templateHint);
    templateLayout->addWidget(m_templates);
    templateLayout->addWidget(staticHint);
    templateLayout->addWidget(m_staticTemplates);
    templateLayout->addWidget(m_templatePreview);
    formLayout->addWidget(m_templateGroup);

    // JavaScript 解析函数：通道一行写好，下面写 parse(bytes)
    m_scriptGroup = new QGroupBox(tr("解析函数"), m_formPage);
    auto *scriptLayout = new QVBoxLayout(m_scriptGroup);
    auto *scriptHint = new QLabel(
        tr("编写 function parse(bytes)：bytes 为尚未解析的字节，判断开头是否为完整一帧，"
           "返回 {length, values} / {length, text} / {skip}，数据不完整时不返回。写法见代码中的注释。\n"
           "通道按顺序填写在下方，以逗号分隔，单位写在方括号中"),
        m_scriptGroup);
    scriptHint->setProperty("role", "hint");
    scriptHint->setWordWrap(true);
    HelpText::attach(scriptHint);
    m_scriptChannels = new QLineEdit(m_scriptGroup);
    m_scriptChannels->setObjectName(QStringLiteral("scriptChannels"));
    m_scriptChannels->setPlaceholderText(tr("Speed[rpm], Iq[A], Temp[°C]"));
    m_script = new CodeEditor(m_scriptGroup);
    m_script->setObjectName(QStringLiteral("protocolScript"));
    m_script->setMinimumHeight(220);
    m_scriptCheck = new QLabel(m_scriptGroup);
    m_scriptCheck->setObjectName(QStringLiteral("protocolScriptCheck"));
    m_scriptCheck->setProperty("role", "hint");
    m_scriptCheck->setWordWrap(true);
    m_scriptCheck->setTextFormat(Qt::PlainText);
    auto *channelRow = new QFormLayout;
    channelRow->addRow(tr("通道"), m_scriptChannels);
    scriptLayout->addWidget(scriptHint);
    scriptLayout->addLayout(channelRow);
    scriptLayout->addWidget(m_script);
    scriptLayout->addWidget(m_scriptCheck);
    formLayout->addWidget(m_scriptGroup);
    // 写代码停手一会儿就编译一下，出错的行标红
    auto *checkTimer = new QTimer(this);
    checkTimer->setSingleShot(true);
    checkTimer->setInterval(400);
    connect(m_script, &QPlainTextEdit::textChanged, checkTimer, qOverload<>(&QTimer::start));
    connect(checkTimer, &QTimer::timeout, this, [this] {
        QString error;
        const bool ok = ScriptProtocolParser::check(m_script->toPlainText(), &error);
        m_script->setErrorLine(ok ? 0 : FunctionScript::errorLine(error));
        m_scriptCheck->setText(ok ? tr("✓ 没有语法错误") : error);
        m_scriptCheck->setProperty("error", !ok);
        Theme::repolish(m_scriptCheck);
    });

    // 帧长
    auto *lengthGroup = m_lengthGroup = new QGroupBox(tr("帧长"), m_formPage);
    auto *lengthLayout = new QVBoxLayout(lengthGroup);
    m_lengthMode = new QComboBox(lengthGroup);
    m_lengthMode->addItem(tr("固定长度"), int(CustomLength::Mode::Fixed));
    m_lengthMode->addItem(tr("帧内长度字段"), int(CustomLength::Mode::Field));
    auto *modeRow = new QHBoxLayout;
    modeRow->addWidget(new QLabel(tr("长度计算方式"), lengthGroup));
    modeRow->addWidget(m_lengthMode);
    modeRow->addStretch();
    lengthLayout->addLayout(modeRow);

    // 用两个页面 show / hide，而不是 QStackedWidget：堆叠控件会按"最高的那页"留高度，
    // 固定长度模式下半页会空一大块
    m_fixedLengthPage = new QWidget(lengthGroup);
    auto *fixedForm = new QFormLayout(m_fixedLengthPage);
    m_frameLength = new QSpinBox(m_fixedLengthPage);
    m_frameLength->setRange(1, CustomProtocolDefinition::kMaxFrameLength);
    fixedForm->addRow(tr("整帧字节数"), m_frameLength);

    m_fieldLengthPage = new QWidget(lengthGroup);
    auto *fieldForm = new QFormLayout(m_fieldLengthPage);
    m_lengthOffset = new QSpinBox(m_fieldLengthPage);
    m_lengthOffset->setRange(0, CustomProtocolDefinition::kMaxFrameLength);
    m_lengthSize = makeSizeCombo(m_fieldLengthPage);
    m_lengthEndian = makeEndianCombo(m_fieldLengthPage);
    m_includesHeader = new QCheckBox(tr("长度字段包含整帧长度"), m_fieldLengthPage);
    m_includesHeader->setChecked(true);
    m_payloadStart = new QSpinBox(m_fieldLengthPage);
    m_payloadStart->setRange(0, CustomProtocolDefinition::kMaxFrameLength);
    m_trailerLength = new QSpinBox(m_fieldLengthPage);
    m_trailerLength->setRange(0, CustomProtocolDefinition::kMaxFrameLength);
    fieldForm->addRow(tr("长度字段偏移"), m_lengthOffset);
    fieldForm->addRow(tr("长度字段大小"), m_lengthSize);
    fieldForm->addRow(tr("长度字段字节序"), m_lengthEndian);
    fieldForm->addRow(QString(), m_includesHeader);
    fieldForm->addRow(tr("Payload 起始偏移"), m_payloadStart);
    fieldForm->addRow(tr("Payload 后续字节数"), m_trailerLength);
    lengthLayout->addWidget(m_fixedLengthPage);
    lengthLayout->addWidget(m_fieldLengthPage);
    formLayout->addWidget(lengthGroup);

    // 字段
    auto *fieldsGroup = m_fieldsGroup = new QGroupBox(tr("字段"), m_formPage);
    auto *fieldsLayout = new QVBoxLayout(fieldsGroup);
    m_fields = makeFieldTable(fieldsGroup);
    auto *addField = new QPushButton(tr("＋ 字段"), fieldsGroup);
    m_removeField = new QPushButton(tr("－ 删除选中字段"), fieldsGroup);
    auto *fieldButtons = new QHBoxLayout;
    fieldButtons->addWidget(addField);
    fieldButtons->addWidget(m_removeField);
    fieldButtons->addStretch();
    // 波形帧怎么认：有静态帧、帧里有帧类型字节时写上，两种都对不上的帧就不要
    auto *waveMatchRow = new QHBoxLayout;
    m_matchOffset = new QSpinBox(fieldsGroup);
    m_matchOffset->setRange(0, 4096);
    m_matchBytes = new QLineEdit(fieldsGroup);
    m_matchBytes->setObjectName(QStringLiteral("waveMatch"));
    m_matchBytes->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_matchBytes->setPlaceholderText(tr("可选；例如 01"));
    waveMatchRow->addWidget(new QLabel(tr("帧识别：第"), fieldsGroup));
    waveMatchRow->addWidget(m_matchOffset);
    waveMatchRow->addWidget(new QLabel(tr("字节起等于"), fieldsGroup));
    waveMatchRow->addWidget(m_matchBytes, 1);
    fieldsLayout->addLayout(waveMatchRow);
    fieldsLayout->addWidget(m_fields);
    fieldsLayout->addLayout(fieldButtons);
    formLayout->addWidget(fieldsGroup);

    // 静态帧：模式、故障码这类变了才发的值单独一种帧，靠命令字 / 帧类型字节认出来
    m_staticGroup = new QGroupBox(tr("静态帧"), m_formPage);
    m_staticGroup->setObjectName(QStringLiteral("staticFrames"));
    auto *staticOuter = new QVBoxLayout(m_staticGroup);
    auto *frameHint = new QLabel(tr("可以不加。设备把模式、故障码这类变了才发的值单独发一种帧时加一种静态帧：写清楚帧里第几个字节等于什么"
                                     "(一般是命令字 / 帧类型)，对上的帧按字段名字更新静态通道，没对上的还是波形帧。"
                                     "帧头、帧尾、长度算法、校验跟波形帧一样"),
                                  m_staticGroup);
    frameHint->setProperty("role", "hint");
    frameHint->setWordWrap(true);
    HelpText::attach(frameHint);
    m_staticLayout = new QVBoxLayout;
    auto *addStatic = new QPushButton(tr("＋ 静态帧"), m_staticGroup);
    addStatic->setObjectName(QStringLiteral("addStaticFrame"));
    connect(addStatic, &QPushButton::clicked, this, [this] {
        CustomStaticFrame frame;
        frame.matchOffset = int(m_header->text().remove(QLatin1Char(' ')).size() / 2);  // 一般紧跟在帧头后面
        frame.matchBytes = QByteArray(1, char(0x02));
        CustomField field;
        field.name = tr("模式");
        field.type = CustomFieldType::UInt8;
        field.offset = frame.matchOffset + 1;
        frame.fields = {field};
        addStaticFrame(frame);
    });
    auto *addStaticRow = new QHBoxLayout;
    addStaticRow->addWidget(addStatic);
    addStaticRow->addStretch();
    staticOuter->addWidget(frameHint);
    staticOuter->addLayout(m_staticLayout);
    staticOuter->addLayout(addStaticRow);
    formLayout->addWidget(m_staticGroup);

    // 校验
    auto *checksumGroup = m_checksumGroup = new QGroupBox(tr("校验"), m_formPage);
    auto *checksumLayout = new QVBoxLayout(checksumGroup);
    m_checksumType = makeChecksumCombo(checksumGroup);
    auto *checksumTypeRow = new QHBoxLayout;
    checksumTypeRow->addWidget(new QLabel(tr("类型"), checksumGroup));
    checksumTypeRow->addWidget(m_checksumType);
    checksumTypeRow->addStretch();
    checksumLayout->addLayout(checksumTypeRow);

    m_checksumDetails = new QWidget(checksumGroup);
    auto *checksumForm = new QFormLayout(m_checksumDetails);
    m_checksumOffset = new QSpinBox(m_checksumDetails);
    m_checksumOffset->setRange(-CustomProtocolDefinition::kMaxFrameLength,
                               CustomProtocolDefinition::kMaxFrameLength);
    m_checksumFrom = new QSpinBox(m_checksumDetails);
    m_checksumFrom->setRange(-CustomProtocolDefinition::kMaxFrameLength,
                             CustomProtocolDefinition::kMaxFrameLength);
    m_checksumTo = new QSpinBox(m_checksumDetails);
    m_checksumTo->setRange(-CustomProtocolDefinition::kMaxFrameLength,
                           CustomProtocolDefinition::kMaxFrameLength);
    m_checksumEndian = makeEndianCombo(m_checksumDetails);
    m_checksumComplement = new QCheckBox(tr("结果按位取反"), m_checksumDetails);
    checksumForm->addRow(tr("校验值位置"), m_checksumOffset);
    checksumForm->addRow(tr("校验起始位置"), m_checksumFrom);
    checksumForm->addRow(tr("校验结束位置（不含）"), m_checksumTo);
    checksumForm->addRow(tr("校验值字节序"), m_checksumEndian);
    checksumForm->addRow(QString(), m_checksumComplement);
    auto *checksumHint = new QLabel(tr("字节数按类型自动（和 / CRC8 = 1，CRC16 = 2，CRC32 = 4）"), m_checksumDetails);
    checksumHint->setProperty("role", "hint");
    HelpText::attach(checksumHint);
    checksumForm->addRow(checksumHint);
    checksumLayout->addWidget(m_checksumDetails);
    formLayout->addWidget(checksumGroup);

    // 说明行：设备发的通道名、帧间隔、代号、静态通道这几种文字行怎么写。默认 #CH / #DT / #ID / #VAL，
    // 设备固件已经在发别的格式(改不了)时在这里改成一样的
    m_descriptorGroup = new QGroupBox(tr("说明行"), m_formPage);
    m_descriptorGroup->setObjectName(QStringLiteral("descriptorGroup"));
    auto *descriptorLayout = new QVBoxLayout(m_descriptorGroup);
    auto *descriptorHint = new QLabel(
        tr("设备在数据中插入一行文本，向上位机告知通道名、帧间隔、代号和静态通道的值。默认写法是「#VAL 模式=2,故障码=1」，"
           "若设备已使用其他格式，将前缀、分隔符修改为一致即可，例如「STAT:mode=2;fault=1」。"
           "前缀以字母或数字结尾时，其后须跟一个空格；前缀留空表示不识别此类行"),
        m_descriptorGroup);
    descriptorHint->setProperty("role", "hint");
    descriptorHint->setWordWrap(true);
    HelpText::attach(descriptorHint);
    auto makeEdit = [this](const char *name, const QString &placeholder) {
        auto *edit = new QLineEdit(m_descriptorGroup);
        edit->setObjectName(QLatin1String(name));
        edit->setPlaceholderText(placeholder);
        edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        return edit;
    };
    m_prefixStatic = makeEdit("prefixStatic", tr("留空则不识别"));
    m_prefixChannels = makeEdit("prefixChannels", tr("留空则不识别"));
    m_prefixDeviceId = makeEdit("prefixDeviceId", tr("留空则不识别"));
    m_prefixInterval = makeEdit("prefixInterval", tr("留空则不识别"));
    m_assign = makeEdit("descriptorAssign", QStringLiteral("="));
    m_separator = makeEdit("descriptorSeparator", QStringLiteral(","));
    auto *descriptorForm = new QFormLayout;
    descriptorForm->addRow(tr("静态通道前缀"), m_prefixStatic);
    descriptorForm->addRow(tr("通道名前缀"), m_prefixChannels);
    descriptorForm->addRow(tr("代号前缀"), m_prefixDeviceId);
    descriptorForm->addRow(tr("帧间隔前缀"), m_prefixInterval);
    descriptorForm->addRow(tr("键值分隔符"), m_assign);
    descriptorForm->addRow(tr("项分隔符"), m_separator);
    auto *resetSyntax = new QPushButton(tr("恢复默认(#CH / #DT / #ID / #VAL)"), m_descriptorGroup);
    connect(resetSyntax, &QPushButton::clicked, this, [this] { loadSyntax({}); });
    auto *resetRow = new QHBoxLayout;
    resetRow->addWidget(resetSyntax);
    resetRow->addStretch();
    descriptorLayout->addWidget(descriptorHint);
    descriptorLayout->addLayout(descriptorForm);
    descriptorLayout->addLayout(resetRow);
    formLayout->addWidget(m_descriptorGroup);
    formLayout->addStretch();
    loadSyntax({});

    auto *formScroll = new QScrollArea(tabs);
    formScroll->setWidgetResizable(true);
    formScroll->setWidget(m_formPage);
    tabs->addTab(formScroll, tr("帧格式"));

    // 解析测试
    auto *testPage = new QWidget(tabs);
    auto *testLayout = new QVBoxLayout(testPage);
    auto *testHint = m_testHint = new QLabel(testPage);
    testHint->setProperty("role", "hint");
    HelpText::attach(testHint);
    m_testInput = new QPlainTextEdit(testPage);
    m_testInput->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_testInput->setPlaceholderText(tr("AA 55 39 30 FE 0C 00 00"));
    m_testInput->setMaximumHeight(140);
    m_testOutput = new QPlainTextEdit(testPage);
    m_testOutput->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_testOutput->setReadOnly(true);
    auto *test = new QPushButton(tr("解析"), testPage);
    auto *testButtonRow = new QHBoxLayout;
    testButtonRow->addStretch();
    testButtonRow->addWidget(test);
    testLayout->addWidget(testHint);
    testLayout->addWidget(m_testInput);
    testLayout->addLayout(testButtonRow);
    testLayout->addWidget(m_testOutput, 1);
    tabs->addTab(testPage, tr("解析测试"));

    // 单片机代码：按现在表单里的定义生成发送用的 C 代码(切到这一页时重新生成)
    auto *codePage = new QWidget(tabs);
    auto *codeLayout = new QVBoxLayout(codePage);
    auto *codeHint = new QLabel(tr("复制进单片机工程(或者存成 .h 包含进去)：填好结构体里的实际值，调 xxx_pack 打包成一帧再发出去；"
                                   "文本模板生成的是 xxx_format。协议改了回到这一页会重新生成"),
                                codePage);
    codeHint->setProperty("role", "hint");
    codeHint->setWordWrap(true);
    HelpText::attach(codeHint);
    auto *code = new QPlainTextEdit(codePage);
    code->setObjectName(QStringLiteral("protocolCode"));
    code->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    code->setReadOnly(true);
    code->setLineWrapMode(QPlainTextEdit::NoWrap);
    auto *copy = new QPushButton(tr("复制"), codePage);
    auto *save = new QPushButton(tr("导出 .h…"), codePage);
    auto *codeButtons = new QHBoxLayout;
    codeButtons->addStretch();
    codeButtons->addWidget(copy);
    codeButtons->addWidget(save);
    codeLayout->addWidget(codeHint);
    codeLayout->addWidget(code, 1);
    codeLayout->addLayout(codeButtons);
    const int codeTab = tabs->addTab(codePage, tr("单片机代码"));
    auto regenerate = [this, code, copy, save] {
        CustomProtocolDefinition definition;
        QString error;
        QString text;
        const bool ok = formDefinition(&definition, &error) && ProtocolCodegen::generateC(definition, &text, &error);
        code->setPlainText(ok ? text : tr("生成不了：%1").arg(error));
        copy->setEnabled(ok);
        save->setEnabled(ok);
    };
    connect(tabs, &QTabWidget::currentChanged, this, [regenerate, codeTab](int index) {
        if (index == codeTab)
            regenerate();
    });
    connect(copy, &QPushButton::clicked, this, [code] { QGuiApplication::clipboard()->setText(code->toPlainText()); });
    connect(save, &QPushButton::clicked, this, [this, code] {
        const QString path = QFileDialog::getSaveFileName(this, tr("导出 C 头文件"), m_name->text().trimmed() + QStringLiteral("_protocol.h"),
                                                          tr("C 头文件 (*.h)"));
        if (path.isEmpty())
            return;
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(code->toPlainText().toUtf8()) < 0)
            QMessageBox::warning(this, tr("导出 C 头文件"), tr("写不进 %1：%2").arg(path, file.errorString()));
    });

    auto *top = new QHBoxLayout;
    top->addWidget(left);
    top->addWidget(tabs, 1);

    m_error = new QLabel(this);
    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_error->hide();

    QDialogButtonBox *buttons = nullptr;
    if (!m_embedded) {
        buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        m_saveButton = buttons->button(QDialogButtonBox::Save);
        m_saveButton->setText(tr("保存"));
        buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    }

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(hint);
    layout->addLayout(top, 1);
    layout->addWidget(m_error);
    if (buttons)
        layout->addWidget(buttons);

    connect(duplicate, &QPushButton::clicked, this, &CustomProtocolDialog::duplicateProtocol);
    connect(remove, &QPushButton::clicked, this, &CustomProtocolDialog::deleteProtocol);
    connect(m_list, &QListWidget::currentRowChanged, this, &CustomProtocolDialog::currentChanged);
    connect(m_format, &QComboBox::currentIndexChanged, this, &CustomProtocolDialog::updateFormatRows);
    connect(m_templates, &QPlainTextEdit::textChanged, this, &CustomProtocolDialog::updateTemplatePreview);
    connect(m_staticTemplates, &QPlainTextEdit::textChanged, this, &CustomProtocolDialog::updateTemplatePreview);
    connect(m_lengthMode, &QComboBox::currentIndexChanged, this, &CustomProtocolDialog::updateLengthRows);
    connect(m_includesHeader, &QCheckBox::toggled, this, &CustomProtocolDialog::updateLengthRows);
    connect(m_checksumType, &QComboBox::currentIndexChanged, this, &CustomProtocolDialog::updateChecksumRows);
    connect(addField, &QPushButton::clicked, this, [this] {
        CustomField field;
        field.name = QStringLiteral("CH%1").arg(m_fields->rowCount());
        field.offset = 0;
        field.scale = 1.0;
        field.bias = 0.0;
        addFieldRow(field);
    });
    connect(m_removeField, &QPushButton::clicked, this, &CustomProtocolDialog::removeFieldRow);
    connect(test, &QPushButton::clicked, this, &CustomProtocolDialog::parseTest);
    // 嵌在「设置」窗口里时没有自己的保存 / 取消按钮(用设置窗口底下那排)，不能连空指针
    if (buttons) {
        connect(buttons, &QDialogButtonBox::accepted, this, &CustomProtocolDialog::save);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    updateLengthRows();
    updateChecksumRows();
    updateFormatRows();
}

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

    auto *endian = makeEndianCombo(table);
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

void CustomProtocolDialog::parseTest()
{
    CustomProtocolDefinition definition;
    QString error;
    if (!formDefinition(&definition, &error)) {
        showError(error);
        m_testOutput->setPlainText(tr("表单里有错，先改好再测试：\n%1").arg(error));
        return;
    }

    if (definition.format == CustomFormat::Text) {
        TextTemplateParser parser(definition);
        const QList<ChannelMeta> channels = definition.channels();
        QStringList lines;
        int frames = 0;
        for (const QString &raw : m_testInput->toPlainText().split(QLatin1Char('\n'))) {
            const QString line = raw.trimmed();
            if (line.isEmpty())
                continue;
            QList<float> values;
            if (!parser.parseLine(line, &values)) {
                // 不是波形：看是不是静态通道(模板或说明行)、别的说明行，都不是才算文字
                const QByteArray bytes = line.toUtf8() + '\n';
                const Message message = parser.take(bytes, bytes.size());
                if (message.kind == Message::Kind::StaticValues) {
                    QStringList parts;
                    for (int i = 0; i < message.channels.size() && i < message.values.size(); ++i)
                        parts << QStringLiteral("%1 = %2%3").arg(message.channels.at(i).name)
                                     .arg(double(message.values.at(i)), 0, 'g', 8)
                                     .arg(message.channels.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + message.channels.at(i).unit);
                    lines << tr("静态通道：%1").arg(parts.join(QStringLiteral(", ")));
                } else if (message.kind == Message::Kind::ChannelInfo || message.kind == Message::Kind::FrameInterval
                           || message.kind == Message::Kind::DeviceId) {
                    lines << tr("说明行：%1").arg(line);
                } else {
                    lines << tr("文字：%1").arg(line);
                }
                continue;
            }
            ++frames;
            QStringList parts;
            for (int i = 0; i < values.size() && i < channels.size(); ++i) {
                if (std::isnan(values.at(i)))
                    continue;  // 这一行没有这个通道
                QString value = QString::number(values.at(i), 'g', 8);
                if (!channels.at(i).unit.isEmpty())
                    value += QLatin1Char(' ') + channels.at(i).unit;
                parts << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
            }
            lines << tr("第 %1 帧：%2").arg(frames).arg(parts.join(QStringLiteral(", ")));
        }
        if (lines.isEmpty())
            lines << tr("先在上面粘几行设备打印的文字");
        m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
        m_error->hide();
        return;
    }

    QByteArray data;
    if (!parseHexBytes(m_testInput->toPlainText(), &data, &error)) {
        m_testOutput->setPlainText(error);
        showError(error);
        return;
    }
    if (data.size() > CustomProtocolDefinition::kMaxFrameLength) {
        m_testOutput->setPlainText(tr("数据太长了"));
        return;
    }

    if (definition.format == CustomFormat::Script) {
        ScriptProtocolParser script(definition);
        const QList<ChannelMeta> channels = definition.channels();
        QStringList lines;
        qsizetype offset = 0;
        int frameNumber = 0;
        while (offset < data.size()) {
            const ScriptProtocolParser::Result result = script.parse(QByteArrayView(data).mid(offset));
            if (result.kind == ScriptProtocolParser::Result::NeedMore) {
                lines << tr("剩余 %1 字节：parse 未返回(数据尚未接收完整)").arg(data.size() - offset);
                break;
            }
            if (result.kind == ScriptProtocolParser::Result::Error) {
                lines << tr("第 %1 字节起出错：%2").arg(offset).arg(result.error);
                m_script->setErrorLine(FunctionScript::errorLine(result.error));
                break;
            }
            if (result.kind == ScriptProtocolParser::Result::Frame) {
                QStringList values;
                for (int i = 0; i < result.values.size() && i < channels.size(); ++i) {
                    QString value = QString::number(result.values.at(i), 'g', 8);
                    if (!channels.at(i).unit.isEmpty())
                        value += QLatin1Char(' ') + channels.at(i).unit;
                    values << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
                }
                lines << tr("第 %1 帧（%2 字节）：%3").arg(++frameNumber).arg(result.length).arg(values.join(QStringLiteral(", ")));
            } else if (result.kind == ScriptProtocolParser::Result::Text) {
                lines << tr("文字（%1 字节）：%2").arg(result.length).arg(result.text);
            } else if (result.kind == ScriptProtocolParser::Result::Skip) {
                lines << tr("跳过 %1 个字节").arg(result.length);
            } else if (result.kind == ScriptProtocolParser::Result::Static) {
                QStringList values;
                for (int i = 0; i < result.staticNames.size(); ++i)
                    values << QStringLiteral("%1 = %2%3").arg(result.staticNames.at(i).name)
                                  .arg(double(result.values.at(i)), 0, 'g', 8)
                                  .arg(result.staticNames.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + result.staticNames.at(i).unit);
                lines << tr("静态通道（%1 字节）：%2").arg(result.length).arg(values.join(QStringLiteral(", ")));
            } else {
                lines << tr("吃掉 %1 个字节(不出数)").arg(result.length);
            }
            offset += result.length;
        }
        if (lines.isEmpty())
            lines << tr("先在上面粘一段十六进制字节");
        m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
        m_error->hide();
        return;
    }

    CustomProtocolParser parser(definition);
    const QByteArrayView view(data.constData(), data.size());
    const QList<ChannelMeta> channels = definition.channels();
    QStringList lines;
    qsizetype offset = 0;
    int frameNumber = 0;
    int discarded = 0;
    qsizetype unknown = 0;

    while (offset < data.size()) {
        const QByteArrayView rest(data.constData() + offset, data.size() - offset);
        const Match match = parser.probe(rest);
        if (match.status == Match::NoMatch) {
            ++offset;
            ++unknown;
            continue;
        }
        if (match.status == Match::NeedMore)
            break;

        const Message message = parser.take(rest, match.length);
        if (message.kind == Message::Kind::Frame) {
            ++frameNumber;
            QStringList values;
            for (int i = 0; i < message.values.size() && i < channels.size(); ++i) {
                QString value = QString::number(message.values.at(i), 'g', 8);
                if (!channels.at(i).unit.isEmpty())
                    value += QLatin1Char(' ') + channels.at(i).unit;
                values << QStringLiteral("%1 = %2").arg(channels.at(i).name, value);
            }
            lines << tr("第 %1 帧（%2 字节）：%3").arg(frameNumber).arg(match.length).arg(values.join(QStringLiteral(", ")));
        } else if (message.kind == Message::Kind::StaticValues) {
            QStringList values;
            for (int i = 0; i < message.channels.size() && i < message.values.size(); ++i)
                values << QStringLiteral("%1 = %2%3").arg(message.channels.at(i).name)
                              .arg(double(message.values.at(i)), 0, 'g', 8)
                              .arg(message.channels.at(i).unit.isEmpty() ? QString() : QLatin1Char(' ') + message.channels.at(i).unit);
            lines << tr("静态帧（%1 字节）：%2").arg(match.length).arg(values.join(QStringLiteral(", ")));
        } else {
            ++discarded;
            lines << tr("丢弃第 %1 段（%2 字节）：%3").arg(discarded).arg(match.length)
                         .arg(message.text.isEmpty() ? tr("校验不对") : message.text);
        }
        offset += match.length;
    }

    if (unknown > 0)
        lines << tr("跳过 %1 个无法识别的字节").arg(unknown);
    if (offset < data.size())
        lines << tr("剩余 %1 字节：帧尚未接收完整").arg(data.size() - offset);
    if (lines.isEmpty())
        lines << tr("没有解析出帧");
    m_testOutput->setPlainText(lines.join(QLatin1Char('\n')));
    m_error->hide();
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
