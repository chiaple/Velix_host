// 自定义协议窗口的界面搭建(buildUi)：协议列表、格式表单、字段表、静态帧、模板和解析测试区
#include "ui/customprotocoldialog.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTableWidgetItem>
#include <QTimer>

#include "comm/customprotocolexamples.h"
#include "comm/protocolcodegen.h"
#include "comm/scriptprotocol.h"
#include "data/functionscript.h"
#include "ui/codeeditor.h"
#include "ui/customprotocoldialog_parts.h"
#include "ui/helptext.h"
#include "ui/theme.h"

namespace {

QComboBox *makeSizeCombo(QWidget *parent)
{
    auto *combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "1 字节"), 1);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "2 字节"), 2);
    combo->addItem(QCoreApplication::translate("CustomProtocolDialog", "4 字节"), 4);
    return combo;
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
    m_lengthEndian = CustomProtocolDialogParts::makeEndianCombo(m_fieldLengthPage);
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
    m_checksumEndian = CustomProtocolDialogParts::makeEndianCombo(m_checksumDetails);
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
