#include "ui/stepdialog.h"

#include "data/hexvalue.h"

#include <QDir>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QIcon>
#include <QPixmap>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QFontDatabase>
#include <QProcess>
#include <QRegularExpression>
#include <QToolButton>
#include <QPlainTextEdit>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSettings>

#include <memory>

#include "automation/describe.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "ui/loglevel.h"
#include "ui/lineending.h"
#include "ui/checkgroupeditor.h"
#include "ui/checksumsettingseditor.h"
#include "ui/matcheditor.h"
#include "ui/soundplayer.h"
#include "ui/filescopeeditor.h"
#include <QHash>
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/variablebutton.h"
#include "ui/helptext.h"
#include "ui/modbuscommandeditor.h"

using Automation::Flow;
using Automation::Step;

namespace {
std::function<QList<Modbus::Point>()> &modbusPointsProvider()
{
    static std::function<QList<Modbus::Point>()> provider;
    return provider;
}
std::function<int()> &modbusBaseProvider()
{
    static std::function<int()> provider;
    return provider;
}
}  // namespace

void StepDialog::setModbusPoints(std::function<QList<Modbus::Point>()> points, std::function<int()> base)
{
    modbusBaseProvider() = std::move(base);
    modbusPointsProvider() = std::move(points);
}

namespace {

// 毫秒数的输入框：右边带 " ms"
QSpinBox *msSpin(int value, int minimum, QWidget *parent)
{
    auto *spin = new QSpinBox(parent);
    spin->setRange(minimum, 3600000);
    spin->setSingleStep(100);
    spin->setSuffix(QStringLiteral(" ms"));
    spin->setValue(value);
    return spin;
}

// 跳转目标的下拉框里一个可选的都没有
bool stepIdsEmpty(const QComboBox *box)
{
    return box->count() == 0;
}

// 选变量名的下拉框：列出已有的变量，也可以直接打一个新名字(editable)
QComboBox *variableNameBox(const QStringList &names, const QString &current, QWidget *parent)
{
    auto *box = new QComboBox(parent);
    box->setEditable(true);
    box->addItems(names);
    box->setCurrentText(current);
    return box;
}

// 插入变量的下拉按钮放在输入框右边，排成一行
QHBoxLayout *withVariableButton(QLineEdit *edit, const Automation::Variables &variables, QWidget *parent)
{
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(edit, 1);
    auto *button = new VariableButton(edit, parent);
    button->setVariables(variables);
    row->addWidget(button);
    return row;
}

} // namespace

StepDialog::StepDialog(const Step &step, const QList<Flow> &flows, const QString &selfId, const CommandStore *commands,
                       const FileStore *files, const Automation::Variables &variables, QWidget *parent,
                       const QStringList &stepIds, const QStringList &runtimeVariables)
    : QDialog(parent)
    , m_step(step)
    , m_commands(commands)
    , m_allFlows(flows)
    , m_form(new QFormLayout(this))
    , m_id(new QLineEdit(step.id, this))
    , m_error(new QLabel(this))
    , m_buttons(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this))
{
    setWindowTitle(tr("%1步骤").arg(Automation::stepTypeTitle(step.type)));
    m_files = files;
    m_variables = variables;
    m_id->setPlaceholderText(tr("可选；填写后将显示在运行日志中，例如「等握手」"));
    m_id->setMinimumWidth(340);  // 对话框跟着内容定大小，给输入框一个最小宽度，免得提示文字被截掉

    // 插入变量时能选的：全局变量 + 这个流程里运行中才赋值的(显示成「运行中赋值」)
    Automation::Variables allVariables = variables;
    for (const QString &name : runtimeVariables) {
        if (!allVariables.contains(name))
            allVariables.insert(name, tr("运行中赋值"));
    }
    const QStringList variableNames = allVariables.keys();
    auto makeExprField = [&](const QString &placeholder) {
        m_expr = new QLineEdit(step.expression, this);
        m_expr->setObjectName(QStringLiteral("stepExpr"));
        m_expr->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_expr->setPlaceholderText(placeholder);
        m_exprNote = new QLabel(tr("JavaScript 布尔表达式：支持 &&、||、!、括号、变量名、line（文本行）、ch(\"通道名\")；"
                                   "例如 line.includes(\"OK\") || line.includes(\"ERR\")"),
                                this);
        m_exprNote->setProperty("role", "note");
        m_exprNote->setWordWrap(true);
        connect(m_expr, &QLineEdit::textChanged, this, &StepDialog::refresh);
    };
    // 判断 / 循环条件：判断哪个(最近等到的那一行，一个变量，或 JS 表达式)
    auto addCheckSource = [&] {
        m_checkSource = new QComboBox(this);
        m_checkSource->setObjectName(QStringLiteral("checkSource"));
        m_checkSource->addItem(tr("上一「等待」步骤匹配的文本行"));
        m_checkSource->addItem(tr("变量值"));
        m_checkSource->addItem(tr("表达式（JS）"));
        m_checkSource->setCurrentIndex(!step.expression.isEmpty() ? 2 : step.variable.isEmpty() ? 0 : 1);
        m_checkVariable = variableNameBox(variableNames, step.variable, this);
        makeExprField(tr("例如 FLASH_CRC != FLASH_TARGET && RETRY < 3"));
        m_form->addRow(tr("判断对象"), m_checkSource);
        m_form->addRow(tr("变量"), m_checkVariable);
        m_form->addRow(tr("表达式"), m_expr);
        m_form->addRow(QString(), m_exprNote);
        connect(m_checkSource, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_checkVariable, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
    };
    // 组合条件：第一个条件之外再加的(等待只看设备一行 / 通道，判断、循环还可以判断变量)
    auto addMoreChecks = [&](bool allowVariable) {
        m_more = new CheckGroupEditor(allowVariable, variableNames, allVariables, this);
        m_more->setChecks(step.moreChecks, step.anyCheck);
        m_form->addRow(m_more);
        connect(m_more, &CheckGroupEditor::changed, this, &StepDialog::refresh);
    };
    // 跳到哪一步：列出流程里写了备注名的步骤，也可以手打
    auto makeGotoBox = [&] {
        m_gotoTarget = new QComboBox(this);
        m_gotoTarget->setEditable(true);
        m_gotoTarget->addItems(stepIds);
        m_gotoTarget->setCurrentText(step.gotoTarget);
        m_gotoTarget->setToolTip(tr("目标步骤需先设置「步骤名称」。\n"
                                    "仅支持跳转到同级或外层步骤(如从条件分支跳回前序步骤，或从循环内跳出至循环之后)"));
        connect(m_gotoTarget, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
    };

    switch (step.type) {
    case Step::Type::ChannelSend: {
        m_channelProfile = new QComboBox(this);
        m_channelProfile->addItem(tr("默认发送配置"), QString());
        const QJsonArray profiles = QSettings().value(QStringLiteral("channelSend/profiles")).toJsonArray();
        for (const QJsonValue &value : profiles) {
            const QJsonObject profile = value.toObject();
            const QString id = profile.value("id").toString();
            if (!id.isEmpty() && id != QLatin1String("default"))
                m_channelProfile->addItem(profile.value("name").toString(id), id);
        }
        if (!step.channelProfile.isEmpty() && m_channelProfile->findData(step.channelProfile) < 0)
            m_channelProfile->addItem(tr("原发送配置已删除"), step.channelProfile);
        m_channelProfile->setCurrentIndex(qMax(0, m_channelProfile->findData(step.channelProfile)));
        m_channelAction = new QComboBox(this);
        m_channelAction->addItem(tr("启动持续发送"), QStringLiteral("start"));
        m_channelAction->addItem(tr("停止持续发送"), QStringLiteral("stop"));
        m_channelAction->addItem(tr("发送一次当前值"), QStringLiteral("once"));
        m_channelAction->setCurrentIndex(qMax(0, m_channelAction->findData(step.channelAction)));
        m_form->addRow(tr("操作"), m_channelAction);
        m_form->addRow(tr("发送配置"), m_channelProfile);
        auto *channelNote = new QLabel(tr("使用通道列表右键配置的通道、发送方式和模板。\n"
                                          "启动后即使流程正常结束也会继续发送，直到「停止持续发送」步骤、手动停止或断开连接；"
                                          "流程失败或被停止时一起停。"), this);
        channelNote->setWordWrap(true);
        HelpText::attach(channelNote);
        m_form->addRow(channelNote);
        connect(m_channelAction, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Send: {
        m_source = new QComboBox(this);
        m_source->addItem(tr("直接输入"));
        m_source->addItem(tr("使用预设指令"));
        m_command = new QComboBox(this);
        for (int i = 0; commands && i < commands->count(); ++i)
            m_command->addItem(commands->at(i).name, commands->at(i).id);  // 显示名字，背后存编号
        m_content = new QLineEdit(step.inlineCommand.content, this);
        m_content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_format = new QComboBox(this);
        m_format->addItem(tr("文本"));
        m_format->addItem(tr("十六进制"));
        m_format->setCurrentIndex(step.inlineCommand.format == Command::Format::Hex ? 1 : 0);
        m_ending = new QComboBox(this);
        LineEnding::populate(m_ending, step.inlineCommand.lineEnding);
        m_preview = new QLabel(this);
        m_preview->setProperty("role", "commandContent");
        m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_preview->setWordWrap(true);

        const int index = commands ? commands->indexOf(step.command) : -1;
        if (!step.command.isEmpty()) {
            m_source->setCurrentIndex(1);
            if (index >= 0)
                m_command->setCurrentIndex(index);
        }

        m_form->addRow(tr("发送内容"), m_source);
        m_form->addRow(tr("指令"), m_command);
        m_contentRow = new QHBoxLayout;  // 内容 + 「变量」按钮
        auto *contentRow = m_contentRow;
        contentRow->setContentsMargins(0, 0, 0, 0);
        contentRow->addWidget(m_content, 1);
        auto *contentVariable = new VariableButton(m_content, this);
        contentVariable->setVariables(variables);
        contentRow->addWidget(contentVariable);
        m_form->addRow(tr("内容"), contentRow);
        m_form->addRow(tr("格式"), m_format);
        m_form->addRow(tr("行尾"), m_ending);
        m_form->addRow(QString(), m_preview);
        connect(m_source, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_command, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_content, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_format, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_ending, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Wait:
    case Step::Type::If: {
        m_match = new MatchEditor(this);
        m_match->setVariables(variables);
        m_match->setValue(step.extract, step.condition);
        connect(m_match, &MatchEditor::changed, this, &StepDialog::refresh);
        if (step.type == Step::Type::If) {
            auto *note = new QLabel(tr("满足 / 不满足时做什么，在流程编辑窗口里这一步下面添加"), this);
            note->setProperty("role", "commandContent");
            m_form->addRow(note);
            HelpText::attach(note);
            addCheckSource();
            m_form->addRow(m_match);
            addMoreChecks(true);
            break;
        }
        m_timeout = msSpin(step.timeoutMs, 1, this);
        m_retries = new QSpinBox(this);
        m_retries->setRange(0, 99);
        m_retries->setSuffix(tr(" 次"));
        m_retries->setValue(step.retries);
        m_resend = new QCheckBox(tr("重试前重新发送上一条数据"), this);
        m_resend->setChecked(step.resendOnRetry);
        m_onTimeout = new QComboBox(this);
        m_onTimeout->addItem(tr("流程失败"));
        m_onTimeout->addItem(tr("记录并继续"));
        m_onTimeout->addItem(tr("跳转到指定步骤"));
        m_onTimeout->setCurrentIndex(!step.gotoTarget.isEmpty() ? 2 : step.continueOnTimeout ? 1 : 0);
        makeGotoBox();
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setPlaceholderText(tr("可以不填；填了后面用 ${名字} 取值"));
        m_saveAs->setToolTip(tr("等待成功后，将按上方取值方式提取的值存入此变量(未设置取值方式时为整行)"));
        // 等什么：设备回一行文字(取值 + 条件)、二进制应答(按字节等)、或表达式条件
        m_waitKind = new QComboBox(this);
        m_waitKind->setObjectName(QStringLiteral("waitKind"));
        m_waitKind->addItem(tr("设备返回的文本行"));
        m_waitKind->addItem(tr("字节(二进制应答)"));
        m_waitKind->addItem(tr("表达式条件（JS）"));
        m_waitKind->setCurrentIndex(!step.bytes.isEmpty() ? 1 : !step.expression.isEmpty() ? 2 : 0);
        m_bytes = new QLineEdit(step.bytes, this);
        m_bytes->setObjectName(QStringLiteral("waitBytes"));
        m_bytes->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_bytes->setPlaceholderText(tr("例如 79 | 1F，或者 AA 55 ?? 00"));
        m_bytesNote = new QLabel(tr("十六进制；?? 表示任意一个字节；用 | 分隔多种模式，匹配任意一种即可。"
                                    "${变量:类型} 将对应字节解码为数值并存入变量，例如 AA 55 ${speed:i16le} ??，类型写法与十六进制指令填值相同。"
                                    "收到的字节以「AA 55 01 00」形式保存，供后续「判断」步骤比较"),
                                 this);
        m_bytesNote->setProperty("role", "note");
        m_bytesNote->setWordWrap(true);
        makeExprField(tr("例如 line.includes(\"OK\") || line.includes(\"ERR\")"));

        m_form->addRow(tr("等待内容"), m_waitKind);
        m_form->addRow(m_match);
        addMoreChecks(false);
        m_form->addRow(tr("字节"), m_bytes);
        m_form->addRow(QString(), m_bytesNote);
        m_form->addRow(tr("表达式"), m_expr);
        m_form->addRow(QString(), m_exprNote);
        m_form->addRow(tr("超时时间"), m_timeout);
        m_form->addRow(tr("重试次数"), m_retries);
        m_form->addRow(QString(), m_resend);
        m_form->addRow(tr("超时处理"), m_onTimeout);
        m_form->addRow(tr("跳转目标"), m_gotoTarget);
        m_form->addRow(tr("保存到变量"), m_saveAs);
        connect(m_timeout, &QSpinBox::valueChanged, this, &StepDialog::refresh);
        connect(m_retries, &QSpinBox::valueChanged, this, &StepDialog::refresh);
        connect(m_onTimeout, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_waitKind, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_bytes, &QLineEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Repeat: {
        m_times = new QSpinBox(this);
        m_times->setRange(0, Step::kMaxRepeat);
        m_times->setSuffix(tr(" 次"));
        m_times->setSpecialValueText(tr("不限次数"));  // 0 显示成这几个字
        m_times->setValue(step.times);
        m_repeatMode = new QComboBox(this);
        m_repeatMode->setObjectName(QStringLiteral("repeatMode"));
        m_repeatMode->addItem(tr("仅按固定次数"));
        m_repeatMode->addItem(tr("满足条件时结束循环（until）"));
        m_repeatMode->addItem(tr("当条件满足时循环（while）"));
        m_repeatMode->addItem(tr("遍历文件夹中的文件"));
        m_repeatMode->setCurrentIndex(step.forEach ? 3 : step.whileMode ? 2 : step.hasUntil ? 1 : 0);
        // 遍历文件夹
        m_eachSource = new QComboBox(this);
        m_eachSource->setObjectName(QStringLiteral("eachSource"));
        m_eachSource->addItem(tr("文件区的文件夹"));
        m_eachSource->addItem(tr("电脑上的文件夹"));
        m_eachSource->setCurrentIndex(step.forEachDisk ? 1 : 0);
        // 统一的文件夹选择：文件区文件夹(在线、关联本机目录带图标) + ${变量}
        m_eachFolder = new FolderCombo(files, variableNames, this);
        m_eachFolder->setObjectName(QStringLiteral("eachFolder"));
        m_eachFolder->setCurrentText(step.forEachDisk ? QString() : step.forEachFolder);
        m_eachDir = new QLineEdit(step.forEachDisk ? step.forEachFolder : QString(), this);
        m_eachDir->setObjectName(QStringLiteral("eachDir"));
        m_eachDir->setPlaceholderText(tr("例如 ${BUILD_DIR}/output"));
        m_eachDirRow = withVariableButton(m_eachDir, allVariables, this);
        auto *browseDir = new QToolButton(this);
        browseDir->setText(tr("选择…"));
        connect(browseDir, &QToolButton::clicked, this, [this] {
            const QString dir = QFileDialog::getExistingDirectory(this, tr("选择文件夹"), m_eachDir->text());
            if (!dir.isEmpty())
                m_eachDir->setText(dir);
        });
        m_eachDirRow->addWidget(browseDir);
        m_eachFilter = new QLineEdit(step.forEachFilter, this);
        m_eachFilter->setObjectName(QStringLiteral("eachFilter"));
        m_eachFilter->setPlaceholderText(tr("例如 *.bin;*.hex，留空表示全部文件"));
        m_eachRecursive = new QCheckBox(tr("包含子文件夹"), this);
        m_eachRecursive->setChecked(step.forEachRecursive);
        m_eachSort = new QComboBox(this);
        m_eachSort->setObjectName(QStringLiteral("eachSort"));
        m_eachSort->addItem(tr("按名称"), QStringLiteral("name"));
        m_eachSort->addItem(tr("按名称倒序"), QStringLiteral("name_desc"));
        m_eachSort->addItem(tr("按修改时间(先旧后新)"), QStringLiteral("oldest"));
        m_eachSort->addItem(tr("按修改时间(先新后旧)"), QStringLiteral("newest"));
        m_eachSort->setCurrentIndex(qMax(0, m_eachSort->findData(step.forEachSort)));
        m_eachRefresh = new QCheckBox(tr("遍历前刷新文件夹(在线文件夹、关联本机目录)"), this);
        m_eachRefresh->setObjectName(QStringLiteral("eachRefresh"));
        m_eachRefresh->setChecked(step.fileRefresh);
        m_eachAs = new QLineEdit(step.forEachAs, this);
        m_eachAs->setObjectName(QStringLiteral("eachAs"));
        m_eachNote = new QLabel(this);
        m_eachNote->setProperty("role", "note");
        m_eachNote->setWordWrap(true);
        m_match = new MatchEditor(this);
        m_match->setVariables(allVariables);
        m_match->setValue(step.extract, step.condition);
        connect(m_match, &MatchEditor::changed, this, &StepDialog::refresh);
        auto *note = new QLabel(tr("循环体内的步骤请在流程编辑窗口中该步骤下方添加。循环中应包含「等待」或「延时」步骤，"
                                   "避免连续执行过多步骤被判定为死循环而中止。如需提前结束或跳过本轮，可在循环内添加「跳出循环」或「继续循环」步骤"),
                                this);
        note->setProperty("role", "note");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("循环方式"), m_repeatMode);
        m_form->addRow(tr("最大次数"), m_times);
        m_form->addRow(tr("文件夹来源"), m_eachSource);
        m_form->addRow(tr("文件夹"), m_eachFolder);
        m_form->addRow(tr("文件夹路径"), m_eachDirRow);
        m_form->addRow(tr("文件名过滤"), m_eachFilter);
        m_form->addRow(QString(), m_eachRecursive);
        m_form->addRow(tr("排序"), m_eachSort);
        m_form->addRow(QString(), m_eachRefresh);
        m_form->addRow(tr("当前文件变量"), m_eachAs);
        m_form->addRow(m_eachNote);
        connect(m_eachSource, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_eachFolder, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
        for (QLineEdit *edit : {m_eachDir, m_eachFilter, m_eachAs})
            connect(edit, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_eachRecursive, &QCheckBox::toggled, this, &StepDialog::refresh);
        connect(m_eachRefresh, &QCheckBox::toggled, this, &StepDialog::refresh);
        connect(m_eachSort, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        addCheckSource();
        m_form->addRow(m_match);
        addMoreChecks(true);
        m_form->addRow(note);
        connect(m_times, &QSpinBox::valueChanged, this, &StepDialog::refresh);
        connect(m_repeatMode, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Break:
    case Step::Type::Continue: {
        auto *note = new QLabel(step.type == Step::Type::Break
                                    ? tr("立即跳出当前所在的最内层循环，继续执行循环后面的步骤。")
                                    : tr("跳过本次循环剩余步骤，直接进入下一轮循环条件判断。"),
                                this);
        note->setProperty("role", "note");
        note->setWordWrap(true);
        m_form->addRow(note);
        break;
    }
    case Step::Type::Goto: {
        makeGotoBox();
        auto *note = new QLabel(tr("只能跳到同一层或者外面几层的步骤；往回跳时中间要有「等待」或「延时」"), this);
        note->setProperty("role", "note");
        note->setWordWrap(true);
        m_form->addRow(tr("跳转目标"), m_gotoTarget);
        m_form->addRow(note);
        HelpText::attach(note);
        break;
    }
    case Step::Type::Set: {
        m_setName = variableNameBox(variableNames, step.variable, this);
        m_setName->setToolTip(tr("可以选已有的变量，也可以打一个新名字(字母、数字、下划线，不以数字开头)"));
        m_setValue = new QLineEdit(step.value, this);
        m_setValue->setPlaceholderText(tr("例如 通过、fw-${VERSION}"));
        m_setValueRow = withVariableButton(m_setValue, allVariables, this);
        m_setCalc = new QCheckBox(tr("按表达式计算"), this);
        m_setCalc->setChecked(step.calc);
        m_setCalc->setToolTip(tr("用 JavaScript 算：变量名直接写(N + 1、T * 0.5)，ch(\"温度\") 是通道最新的值，\n"
                                 "可以比较(T > 80 得到 true / false)、用 Math.round 这些函数、拼文字(\"fw-\" + VERSION)"));
        m_setNote = new QLabel(this);
        m_setNote->setProperty("role", "note");
        m_setNote->setWordWrap(true);
        HelpText::attach(m_setNote);
        auto updateSetNote = [this] {
            const bool calc = m_setCalc->isChecked();
            m_setValue->setPlaceholderText(calc ? tr("例如 N + 1、ch(\"温度\") * 0.5、T > 80")
                                                : tr("例如 通过、fw-${VERSION}"));
            m_setNote->setText(calc ? tr("计算结果将存入变量：数值保持数值类型，比较结果为 true / false。"
                                         "每次运行流程时，变量重置为初始值")
                                    : tr("按纯文本赋值，不执行运算(如 ${N}+1 视为文本)；如需计算，请勾选「按表达式计算」。"
                                         "每次运行流程时，变量重置为初始值"));
        };
        updateSetNote();
        m_form->addRow(tr("变量名"), m_setName);
        m_form->addRow(tr("值"), m_setValueRow);
        m_form->addRow(QString(), m_setCalc);
        m_form->addRow(m_setNote);
        connect(m_setName, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
        connect(m_setValue, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_setCalc, &QCheckBox::toggled, this, [this, updateSetNote] {
            updateSetNote();
            refresh();
        });
        break;
    }
    case Step::Type::Record: {
        m_recordFile = new QLineEdit(step.file, this);
        m_recordFile->setObjectName(QStringLiteral("recordFile"));
        m_recordFile->setPlaceholderText(tr("例如 测试记录.csv，或者 ${BATCH}.csv"));
        m_recordFile->setToolTip(tr("不是完整路径的放在日志文件夹的「测试记录」里(「设置」→「日志」能改日志文件夹)。\n"
                                    "文件不存在就新建、先写表头；已经有了就往后追加一行"));
        auto *browse = new QToolButton(this);
        browse->setText(tr("选择…"));
        connect(browse, &QToolButton::clicked, this, [this] {
            const QString path = QFileDialog::getSaveFileName(this, tr("选择表格文件"), m_recordFile->text(),
                                                              tr("表格 (*.csv)"), nullptr, QFileDialog::DontConfirmOverwrite);
            if (!path.isEmpty())
                m_recordFile->setText(path);
        });
        auto *fileRow = new QHBoxLayout;
        fileRow->addWidget(m_recordFile, 1);
        fileRow->addWidget(browse);
        QStringList lines;
        for (const auto &[name, value] : step.columns)
            lines.append(QStringLiteral("%1 = %2").arg(name, value));
        m_columns = new QPlainTextEdit(lines.join('\n'), this);
        m_columns->setObjectName(QStringLiteral("recordColumns"));
        m_columns->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_columns->setPlaceholderText(tr("每行一列：列名 = 值\n序列号 = ${SN}\n电压 = ${VOLT}\n结果 = 通过"));
        m_columns->setMinimumHeight(110);
        m_recordTime = new QCheckBox(tr("首列写入时间"), this);
        m_recordTime->setChecked(step.recordTime);
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("支持使用 ${变量}(如等待步骤保存或运行前输入的变量)。若文件正被 Excel 占用，将无法写入"), this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("文件"), fileRow);
        m_form->addRow(tr("列定义"), m_columns);
        m_form->addRow(QString(), m_recordTime);
        m_form->addRow(note);
        m_form->addRow(tr("失败处理"), m_onFail);
        connect(m_recordFile, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_columns, &QPlainTextEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Run:
    case Step::Type::Http: {
        const bool run = step.type == Step::Type::Run;
        if (run) {
            m_program = new QLineEdit(step.program, this);
            m_program->setPlaceholderText(tr("例如 python3，或者 C:/tools/check.exe"));
            auto *browse = new QToolButton(this);
            browse->setText(tr("选择…"));
            connect(browse, &QToolButton::clicked, this, [this] {
                const QString path = QFileDialog::getOpenFileName(this, tr("选择程序"), m_program->text());
                if (!path.isEmpty())
                    m_program->setText(path);
            });
            auto *programRow = new QHBoxLayout;
            programRow->addWidget(m_program, 1);
            programRow->addWidget(browse);
            // 参数写成一行，带空格的用引号括起来(跟命令行里一样)，存的时候拆成一个个
            QStringList quoted;
            for (const QString &argument : step.arguments)
                quoted.append(argument.contains(QLatin1Char(' ')) || argument.isEmpty() ? QStringLiteral("\"%1\"").arg(argument) : argument);
            m_arguments = new QLineEdit(quoted.join(QLatin1Char(' ')), this);
            m_arguments->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            m_arguments->setPlaceholderText(tr("例如 check.py ${SN}；含空格的参数请用引号括起"));
            m_form->addRow(tr("程序"), programRow);
            m_form->addRow(tr("参数"), withVariableButton(m_arguments, allVariables, this));
            connect(m_program, &QLineEdit::textChanged, this, &StepDialog::refresh);
        } else {
            m_method = new QComboBox(this);
            m_method->addItems({QStringLiteral("GET"), QStringLiteral("POST"), QStringLiteral("PUT"),
                                QStringLiteral("PATCH"), QStringLiteral("DELETE")});
            m_method->setCurrentText(step.method);
            m_url = new QLineEdit(step.url, this);
            m_url->setPlaceholderText(tr("例如 http://192.168.1.10/api/result?sn=${SN}"));
            QStringList headerLines;
            for (const auto &[name, value] : step.headers)
                headerLines.append(QStringLiteral("%1: %2").arg(name, value));
            m_headers = new QPlainTextEdit(headerLines.join('\n'), this);
            m_headers->setPlaceholderText(tr("每行一个，例如 Authorization: Bearer xxx(可选)"));
            m_headers->setMaximumHeight(60);
            m_body = new QPlainTextEdit(step.body, this);
            m_body->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            m_body->setPlaceholderText(tr("POST / PUT 发送的内容，可使用 ${变量}，例如 {\"sn\": \"${SN}\", \"result\": \"${RESULT}\"}"));
            m_body->setMinimumHeight(80);
            m_form->addRow(tr("方法"), m_method);
            m_form->addRow(tr("地址"), withVariableButton(m_url, allVariables, this));
            m_form->addRow(tr("请求头"), m_headers);
            m_form->addRow(tr("内容"), m_body);
            connect(m_url, &QLineEdit::textChanged, this, &StepDialog::refresh);
        }
        m_timeout = msSpin(step.timeoutMs, 0, this);
        m_timeout->setSpecialValueText(tr("不限"));
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setPlaceholderText(run ? tr("可选；程序输出的文本存入此变量") : tr("可选；服务器返回的内容存入此变量"));
        m_codeAs = new QLineEdit(step.codeAs, this);
        m_codeAs->setPlaceholderText(run ? tr("可选；退出码(0 表示成功)存入此变量") : tr("可选；状态码(200 表示成功)存入此变量"));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(run ? tr("等待程序运行结束后继续。退出码非 0、无法启动或超时视为失败")
                                    : tr("等服务器回复再往下。连不上、状态码 400 以上、超时算失败"),
                                this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("超时时间"), m_timeout);
        m_form->addRow(run ? tr("输出保存到") : tr("响应保存到"), m_saveAs);
        m_form->addRow(run ? tr("退出码保存到") : tr("状态码保存到"), m_codeAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        m_form->addRow(note);
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_codeAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Modbus: {
        m_modbusEditor = new ModbusCommandEditor(this);
        if (modbusPointsProvider())
            m_modbusEditor->setPoints(modbusPointsProvider()(), modbusBaseProvider() ? modbusBaseProvider()() : 0);
        m_modbusRequest = new QLineEdit(step.modbusRequest, this);
        m_modbusRequest->setObjectName(QStringLiteral("modbusRequest"));
        m_modbusRequest->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_modbusRequest->setPlaceholderText(tr("例如 W06 40101 ${SPEED}、R03 40001 2"));
        m_modbusRequest->setToolTip(tr("Modbus 命令，可由上方表单生成，可使用 ${变量}。\n"
                                       "写：W[功能码] [@站号] 目标 值；读：R[功能码] [@站号] 目标 [个数]；原始帧：RAW [@站号] 十六进制 PDU"));
        if (step.modbusRequest.isEmpty())
            m_modbusRequest->setText(m_modbusEditor->command());
        else
            m_modbusEditor->setCommand(step.modbusRequest);
        connect(m_modbusEditor, &ModbusCommandEditor::edited, this,
                [this] { m_modbusRequest->setText(m_modbusEditor->command()); });
        connect(m_modbusRequest, &QLineEdit::textEdited, this, [this](const QString &text) { m_modbusEditor->setCommand(text); });
        connect(m_modbusRequest, &QLineEdit::textChanged, this, &StepDialog::refresh);
        m_timeout = msSpin(step.timeoutMs, 1, this);
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setPlaceholderText(tr("可选；读到的值存入此变量(多个值以空格分隔)"));
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("在 Modbus 连接下发送命令，等设备应答确认后继续。设备返回异常码、无应答或超时视为失败"), this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("Modbus"), m_modbusEditor);
        m_form->addRow(tr("命令"), withVariableButton(m_modbusRequest, allVariables, this));
        m_form->addRow(tr("超时时间"), m_timeout);
        m_form->addRow(tr("读取值保存到"), m_saveAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        m_form->addRow(note);
        break;
    }
    case Step::Type::Script: {
        m_code = new QPlainTextEdit(step.code, this);
        m_code->setObjectName(QStringLiteral("scriptCode"));
        m_code->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_code->setPlaceholderText(tr("// 例如从「VER 1.2.3 build 45」里取出版本号和编译号\n"
                                      "const m = line.match(/VER (\\S+) build (\\d+)/);\n"
                                      "if (!m) return false;       // 返回 false：这一步失败\n"
                                      "vars.VERSION = m[1];\n"
                                      "vars.BUILD = Number(m[2]);\n"
                                      "log(\"版本\", vars.VERSION);"));
        m_code->setMinimumSize(420, 180);
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setPlaceholderText(tr("可选；return 的值存入此变量"));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("JavaScript。vars.名字 读写变量(修改后后续步骤可用)，line 为最近等待到的一行，"
                                   "ch(\"通道\") 读取通道最新值，log(...) 写入日志；return false 或出错视为失败。"
                                   "此处不使用 ${变量}。运行超过 100 ms 将视为死循环并停止"),
                                this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("代码"), m_code);
        m_form->addRow(note);
        m_form->addRow(tr("返回值保存到"), m_saveAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        connect(m_code, &QPlainTextEdit::textChanged, this, &StepDialog::refresh);
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Extension: {
        // 扩展系统已移除(#9)：老流程里的扩展步骤只保留配置，参数原样可改
        auto *about = new QLabel(tr("扩展功能已移除，此步骤运行时将失败。请改用「执行脚本」或「HTTP 请求」步骤实现相同功能"), this);
        about->setWordWrap(true);
        about->setProperty("role", "hint");
        m_form->addRow(tr("步骤"), new QLabel(step.extensionStep, this));
        m_form->addRow(about);
        for (const auto &[name, value] : step.extensionArgs) {
            auto *edit = new QLineEdit(value, this);
            edit->setObjectName(QStringLiteral("extensionArg_") + name);
            m_form->addRow(name, withVariableButton(edit, allVariables, this));
            connect(edit, &QLineEdit::textChanged, this, &StepDialog::refresh);
            m_extensionArgs.append({name, edit});
        }
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setObjectName(QStringLiteral("extensionSaveAs"));
        m_saveAs->setPlaceholderText(tr("可选；步骤的返回值存入此变量"));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        m_form->addRow(tr("返回值保存到"), m_saveAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Notify: {
        m_message = new QLineEdit(step.message, this);
        m_message->setPlaceholderText(tr("例如 插入下一块板子"));
        m_waitForUser = new QCheckBox(tr("等待用户确认后继续"), this);
        m_waitForUser->setToolTip(tr("等待期间点击「停止流程」可中止执行"));
        m_waitForUser->setChecked(step.waitForUser);
        m_form->addRow(tr("提示"), withVariableButton(m_message, allVariables, this));
        m_form->addRow(QString(), m_waitForUser);
        connect(m_message, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_waitForUser, &QCheckBox::toggled, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Delay:
        m_ms = msSpin(step.ms, 0, this);
        m_form->addRow(tr("延时"), m_ms);
        break;
    case Step::Type::Log:
    case Step::Type::Return: {  // 大括号：这个分支里声明了变量，不加的话后面的 case 会跳过它们的初始化
        if (step.type == Step::Type::Return) {
            m_success = new QComboBox(this);
            m_success->addItem(tr("成功"));
            m_success->addItem(tr("失败"));
            m_success->setCurrentIndex(step.success ? 0 : 1);
            m_form->addRow(tr("结果"), m_success);
        }
        m_message = new QLineEdit(step.message, this);
        m_message->setPlaceholderText(step.type == Step::Type::Log ? tr("日志内容") : tr("可选，例如「CRC 不一致」"));
        auto *messageRow = new QHBoxLayout;
        messageRow->setContentsMargins(0, 0, 0, 0);
        messageRow->addWidget(m_message, 1);
        auto *messageVariable = new VariableButton(m_message, this);
        messageVariable->setVariables(variables);
        messageRow->addWidget(messageVariable);
        m_form->addRow(step.type == Step::Type::Log ? tr("内容") : tr("说明"), messageRow);
        connect(m_message, &QLineEdit::textChanged, this, &StepDialog::refresh);
        if (step.type == Step::Type::Return) {
            m_returnValue = new QLineEdit(step.value, this);
            m_returnValue->setObjectName(QStringLiteral("returnValue"));
            m_returnValue->setPlaceholderText(tr("可选；供调用方保存到变量，支持 ${变量}"));
            m_form->addRow(tr("返回值"), withVariableButton(m_returnValue, allVariables, this));
            connect(m_returnValue, &QLineEdit::textChanged, this, &StepDialog::refresh);
        }
        if (step.type == Step::Type::Log) {
            // 命令行里这一行的颜色：比如「CRC 正确」绿色、「CRC 不对」红色，扫一眼就知道结果
            // 每项前面一个小色块；最后「自定义…」打开调色板选任意颜色(存成 #rrggbb)
            m_level = new QComboBox(this);
            auto swatch = [](const QColor &color) {
                QPixmap pixmap(14, 14);
                pixmap.fill(color);
                return QIcon(pixmap);
            };
            m_level->addItem(swatch(LogLevel::color(QString())), tr("默认"), QString());
            for (const auto &[level, title] : LogLevel::choices())
                m_level->addItem(swatch(LogLevel::color(level)), title, level);
            const int customIndex = m_level->count();
            const bool custom = step.level.startsWith(QLatin1Char('#'));
            m_level->addItem(swatch(custom ? QColor(step.level) : QColor(Qt::transparent)),
                             custom ? tr("自定义 %1").arg(step.level) : tr("自定义…"), custom ? step.level : QStringLiteral("#"));
            m_level->setCurrentIndex(custom ? customIndex : qMax(0, m_level->findData(step.level)));
            m_level->setToolTip(tr("这一行在终端里显示成什么颜色。预设的颜色跟着夜间 / 白天换深浅；"
                                   "「自定义…」任选一个颜色，夜间白天都用它"));
            // 选到「自定义」：弹调色板，选好了这一项记下颜色；取消就回到原来选的
            auto previous = std::make_shared<int>(m_level->currentIndex());
            connect(m_level, &QComboBox::activated, this, [this, customIndex, previous, swatch](int index) {
                if (index != customIndex) {
                    *previous = index;
                    return;
                }
                const QString old = m_level->itemData(customIndex).toString();
                const QColor picked = QColorDialog::getColor(old.size() == 7 ? QColor(old) : QColor(Qt::white), this,
                                                             tr("日志颜色"));
                if (!picked.isValid()) {
                    m_level->setCurrentIndex(*previous);
                    return;
                }
                const QString hex = picked.name();
                m_level->setItemData(customIndex, hex);
                m_level->setItemText(customIndex, tr("自定义 %1").arg(hex));
                m_level->setItemIcon(customIndex, swatch(picked));
                *previous = customIndex;
            });
            m_form->addRow(tr("颜色"), m_level);
        }
        break;
    }
    case Step::Type::Sound: {
        m_sound = new QComboBox(this);
        fillSounds(step.sound);
        // 选到最后一项「导入…」：弹出选文件，导入后选中它；取消的话回到原来那个
        connect(m_sound, &QComboBox::activated, this, [this](int index) {
            if (m_sound->itemData(index).isValid())
                return;
            const QString path = QFileDialog::getOpenFileName(this, tr("导入提示音"), QString(), SoundPlayer::fileFilter());
            QString error;
            const QString name = path.isEmpty() ? QString() : SoundPlayer::importSound(path, &error);
            if (!error.isEmpty())
                QMessageBox::warning(this, tr("导入提示音"), error);
            fillSounds(name.isEmpty() ? m_step.sound : name);
            refresh();
        });
        connect(m_sound, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);

        // 时长：0 显示成「放一遍」；大于 0 是循环放多少秒
        m_soundSeconds = new QDoubleSpinBox(this);
        m_soundSeconds->setRange(0, Step::kMaxSoundMs / 1000.0);
        m_soundSeconds->setDecimals(1);
        m_soundSeconds->setSingleStep(1);
        m_soundSeconds->setSuffix(tr(" 秒"));
        m_soundSeconds->setSpecialValueText(tr("播放一次"));
        m_soundSeconds->setValue(step.durationMs / 1000.0);

        m_player = new SoundPlayer(this);
        auto *listen = new QPushButton(tr("试听"), this);
        auto *stopListen = new QPushButton(tr("停止"), this);
        connect(listen, &QPushButton::clicked, this, [this] {
            if (m_sound->currentData().isValid())
                m_player->play(m_sound->currentData().toString(), qRound(m_soundSeconds->value() * 1000));
        });
        connect(stopListen, &QPushButton::clicked, m_player, &SoundPlayer::stop);
        connect(m_player, &SoundPlayer::problem, this, [this](const QString &message) { m_error->setText(message); });

        auto *soundRow = new QHBoxLayout;
        soundRow->setContentsMargins(0, 0, 0, 0);
        soundRow->addWidget(m_sound, 1);
        soundRow->addWidget(listen);
        soundRow->addWidget(stopListen);
        m_form->addRow(tr("声音"), soundRow);
        m_form->addRow(tr("时长"), m_soundSeconds);
        auto *note = new QLabel(tr("「播放一次」按音频原长播放；填写秒数则循环播放直至达到指定时长。\n"
                                   "流程不等待播放结束，会立即执行下一步。导入的音频会复制到程序数据目录，不包含在导出配置中"),
                                this);
        note->setProperty("role", "note");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(note);
        break;
    }
    case Step::Type::Call: {
        m_variables = allVariables;
        m_flow = new QComboBox(this);
        m_flow->setObjectName(QStringLiteral("callFlow"));
        for (const Flow &flow : flows) {
            if (flow.id != selfId)  // 自己调用自己会没完没了，不放进来
                m_flow->addItem(flow.name, flow.id);
        }
        m_flow->setCurrentIndex(qMax(0, m_flow->findData(step.flow)));
        m_callArgsBox = new QWidget(this);
        m_callArgsForm = new QFormLayout(m_callArgsBox);
        m_callArgsForm->setContentsMargins(0, 0, 0, 0);
        m_callArgsForm->setSpacing(6);
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setObjectName(QStringLiteral("callSaveAs"));
        m_saveAs->setPlaceholderText(tr("可选；接收子流程返回的值"));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("当前流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        m_form->addRow(tr("调用流程"), m_flow);
        m_form->addRow(tr("传入参数"), m_callArgsBox);
        m_form->addRow(tr("保存到变量"), m_saveAs);
        m_form->addRow(tr("子流程失败处理"), m_onFail);
        rebuildCallArgs(step.callArgs);
        connect(m_saveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_flow, &QComboBox::currentIndexChanged, this, [this] {
            rebuildCallArgs({});
            refresh();
        });
        break;
    }
    case Step::Type::File: {
        // 操作种类(#13)：标签、移动、改名、收藏、移除只改文件区；导入、上传、同步动到真实文件
        m_fileAction = new QComboBox(this);
        m_fileAction->setObjectName(QStringLiteral("fileAction"));
        const QList<QPair<QString, QString>> actions = {
            {QStringLiteral("tag"), tr("标签：添加、移除或覆盖")},
            {QStringLiteral("move"), tr("移到文件区中的其他文件夹")},
            {QStringLiteral("rename"), tr("改名")},
            {QStringLiteral("favorite"), tr("收藏")},
            {QStringLiteral("unfavorite"), tr("取消收藏")},
            {QStringLiteral("remove"), tr("从文件区移除")},
            {QStringLiteral("import"), tr("将电脑上的文件导入到文件区")},
            {QStringLiteral("upload"), tr("上传到在线文件夹")},
            {QStringLiteral("sync"), tr("同步文件夹(重新读取在线文件夹、关联目录)")},
        };
        for (const auto &[key, text] : actions)
            m_fileAction->addItem(text, key);
        m_fileAction->setCurrentIndex(std::max(0, m_fileAction->findData(step.fileAction)));
        // 要处理的文件：循环变量(${F})、文件区里的文件名，也可以手写标签、${变量}或电脑上的路径
        m_fileTarget = new QComboBox(this);
        m_fileTarget->setObjectName(QStringLiteral("fileTarget"));
        m_fileTarget->setEditable(true);
        for (const QString &name : variableNames)
            m_fileTarget->addItem(QStringLiteral("${%1}").arg(name));
        for (int i = 0; files && i < files->count(); ++i)
            m_fileTarget->addItem(files->at(i).name);
        m_fileTarget->setCurrentText(step.file);
        m_fileTargetRow = new QWidget(this);
        auto *targetLayout = new QHBoxLayout(m_fileTargetRow);
        targetLayout->setContentsMargins(0, 0, 0, 0);
        targetLayout->addWidget(m_fileTarget, 1);
        auto *browseTarget = new QToolButton(m_fileTargetRow);
        browseTarget->setText(tr("选择…"));
        browseTarget->setToolTip(tr("选择电脑上的文件"));
        connect(browseTarget, &QToolButton::clicked, this, [this] {
            const QString path = QFileDialog::getOpenFileName(this, tr("选择文件"), m_fileTarget->currentText());
            if (!path.isEmpty())
                m_fileTarget->setCurrentText(path);
        });
        targetLayout->addWidget(browseTarget);
        m_fileToFolder = new FolderCombo(files, variableNames, this);
        m_fileToFolder->setObjectName(QStringLiteral("fileToFolder"));
        m_fileToFolder->setFolder(step.fileAction == QLatin1String("rename") ? QString() : step.fileTo);
        m_fileToName = new QLineEdit(step.fileAction == QLatin1String("rename") ? step.fileTo : QString(), this);
        m_fileToName->setObjectName(QStringLiteral("fileToName"));
        m_fileToName->setPlaceholderText(tr("例如 app_${VER}；真实文件不写扩展名时保留原扩展名"));
        const auto tagEdit = [this](const QStringList &tags, const QString &name, const QString &placeholder) {
            auto *edit = new QLineEdit(tags.join(QStringLiteral(", ")), this);
            edit->setObjectName(name);
            edit->setPlaceholderText(placeholder);
            connect(edit, &QLineEdit::textChanged, this, &StepDialog::refresh);
            return edit;
        };
        m_tagsSet = tagEdit(step.tagsSet, QStringLiteral("tagsSet"), tr("可选；填写后先清除全部标签，再设为这些标签"));
        m_tagsAdd = tagEdit(step.tagsAdd, QStringLiteral("tagsAdd"), tr("例如 CRC:${CRC}；多个用逗号分隔"));
        m_tagsRemove = tagEdit(step.tagsRemove, QStringLiteral("tagsRemove"), tr("可选；多个用逗号分隔"));
        m_tagPrefix = new QLineEdit(step.tagRemovePrefix, this);
        m_tagPrefix->setObjectName(QStringLiteral("tagPrefix"));
        m_tagPrefix->setPlaceholderText(tr("可选；例如 CRC:，先移除旧的校验码标签再添加新的"));
        m_tagConflict = new QComboBox(this);
        m_tagConflict->setObjectName(QStringLiteral("tagConflict"));
        m_tagConflict->addItem(tr("按失败处理"));
        m_tagConflict->addItem(tr("跳过该标签"));
        m_tagConflict->addItem(tr("从原文件转移到此文件"));
        m_tagConflict->addItem(tr("自动加编号(-2, -3…)"));
        m_tagConflict->setCurrentIndex(int(step.tagConflict));
        m_tagConflict->setToolTip(tr("同一标签只能标在一个文件上；要添加的标签已在其他文件上时的处理方式"));
        // 文件是电脑上还不在文件区里的：先导入到普通文件夹再操作
        m_fileImportRow = new QWidget(this);
        auto *importLayout = new QHBoxLayout(m_fileImportRow);
        importLayout->setContentsMargins(0, 0, 0, 0);
        m_fileImport = new QCheckBox(tr("先导入到"), m_fileImportRow);
        m_fileImport->setObjectName(QStringLiteral("fileImport"));
        m_fileImport->setChecked(step.hasFileImportTo);
        m_fileImportTo = new FolderCombo(files, variableNames, m_fileImportRow);
        m_fileImportTo->setFolder(step.fileImportTo);
        importLayout->addWidget(m_fileImport);
        importLayout->addWidget(m_fileImportTo, 1);
        m_fileSaveAs = new QLineEdit(step.saveAs, this);
        m_fileSaveAs->setObjectName(QStringLiteral("fileSaveAs"));
        m_fileSaveAs->setPlaceholderText(tr("可选；存入文件区中的文件编号，后续步骤可用 ${变量} 指定此文件"));
        m_fileSyncSub = new QCheckBox(tr("包含子文件夹"), this);
        m_fileSyncSub->setChecked(step.fileSubfolders);
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        m_fileNote = new QLabel(this);
        m_fileNote->setProperty("role", "commandContent");
        m_fileNote->setWordWrap(true);
        HelpText::attach(m_fileNote);
        m_fileScope = new FileScopeEditor(files, variableNames, this);
        m_fileScope->setStep(step);
        connect(m_fileScope, &FileScopeEditor::changed, this, &StepDialog::refresh);
        m_form->addRow(tr("操作"), m_fileAction);
        m_form->addRow(tr("文件"), m_fileTargetRow);
        m_form->addRow(tr("查找范围"), m_fileScope);
        m_form->addRow(tr("目标文件夹"), m_fileToFolder);
        m_form->addRow(tr("新名称"), m_fileToName);
        m_form->addRow(tr("覆盖标签"), m_tagsSet);
        m_form->addRow(tr("移除标签"), m_tagsRemove);
        m_form->addRow(tr("移除前缀"), m_tagPrefix);
        m_form->addRow(tr("添加标签"), m_tagsAdd);
        m_form->addRow(tr("标签冲突时"), m_tagConflict);
        m_form->addRow(tr("不在文件区时"), m_fileImportRow);
        m_form->addRow(tr("子文件夹"), m_fileSyncSub);
        m_form->addRow(tr("保存编号到变量"), m_fileSaveAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        m_form->addRow(m_fileNote);
        connect(m_fileAction, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_fileTarget, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
        connect(m_fileToFolder, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
        connect(m_fileToName, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_fileImport, &QCheckBox::toggled, this, &StepDialog::refresh);
        connect(m_fileSaveAs, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_tagPrefix, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_tagConflict, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Checksum: {
        m_checksumSource = new QComboBox(this);
        m_checksumSource->setObjectName(QStringLiteral("checksumSource"));
        m_checksumSource->addItem(tr("文件区中的文件"));
        m_checksumSource->addItem(tr("电脑上的文件"));
        m_checksumSource->addItem(tr("十六进制字节"));
        m_checksumSource->addItem(tr("文本 (UTF-8)"));
        m_checksumSource->setCurrentIndex(int(step.checksumSource));
        buildFilePicker(step, files, variables);
        const bool fromPath = step.checksumSource == Step::ChecksumSource::Path;
        m_checksumPath = new QLineEdit(fromPath ? step.checksumInput : QString(), this);
        m_checksumPath->setObjectName(QStringLiteral("checksumPath"));
        m_checksumPath->setPlaceholderText(tr("例如 ${BUILD_DIR}/app.bin"));
        m_checksumPathRow = withVariableButton(m_checksumPath, allVariables, this);
        auto *browse = new QToolButton(this);
        browse->setText(tr("选择…"));
        connect(browse, &QToolButton::clicked, this, [this] {
            const QString path = QFileDialog::getOpenFileName(this, tr("选择文件"), m_checksumPath->text());
            if (!path.isEmpty())
                m_checksumPath->setText(path);
        });
        m_checksumPathRow->addWidget(browse);
        const bool fromData = step.checksumSource == Step::ChecksumSource::Hex || step.checksumSource == Step::ChecksumSource::Text;
        m_checksumData = new QLineEdit(fromData ? step.checksumInput : QString(), this);
        m_checksumData->setObjectName(QStringLiteral("checksumData"));
        m_checksumData->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        m_checksumDataRow = withVariableButton(m_checksumData, allVariables, this);
        m_checksumSettings = new ChecksumSettingsEditor(ChecksumSettingsEditor::Layout::Compact, this);
        m_checksumSettings->setVariableNames(variableNames);
        m_checksumSettings->setSettings(step.checksum);
        m_checksumSettings->setOutputNote(tr("校验值按此格式存入变量，期望值也按此格式读取"));
        m_expect = new QLineEdit(step.expect, this);
        m_expect->setObjectName(QStringLiteral("checksumExpect"));
        m_expect->setPlaceholderText(tr("可选；例如 ${EXPECT_CRC}，不一致时按失败处理"));
        m_saveAs = new QLineEdit(step.saveAs, this);
        m_saveAs->setPlaceholderText(tr("可选；例如 FW_CRC"));
        m_saveAs->setObjectName(QStringLiteral("checksumSaveAs"));
        m_sizeAs = new QLineEdit(step.sizeAs, this);
        m_sizeAs->setObjectName(QStringLiteral("checksumSizeAs"));
        m_sizeAs->setPlaceholderText(tr("可选；参与计算的字节数，例如 FW_SIZE"));
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("文件在后台计算，不影响收发和界面；停止流程时立即取消。"
                                   "找不到文件、读取失败或与期望值不一致时按「失败处理」执行"),
                                this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);
        m_form->addRow(tr("输入来源"), m_checksumSource);
        m_form->addRow(tr("查找方式"), m_fileBy);
        m_form->addRow(tr("匹配值"), m_file);
        m_form->addRow(tr("查找范围"), m_fileScope);
        m_form->addRow(tr("路径"), m_checksumPathRow);
        m_form->addRow(tr("数据"), m_checksumDataRow);
        m_form->addRow(m_checksumSettings);
        m_form->addRow(tr("期望值"), withVariableButton(m_expect, allVariables, this));
        m_form->addRow(tr("校验值保存到"), m_saveAs);
        m_form->addRow(tr("字节数保存到"), m_sizeAs);
        m_form->addRow(tr("失败处理"), m_onFail);
        m_form->addRow(note);
        connect(m_checksumSource, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_file, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        for (QLineEdit *edit : {m_checksumPath, m_checksumData, m_expect, m_saveAs, m_sizeAs})
            connect(edit, &QLineEdit::textChanged, this, &StepDialog::refresh);
        connect(m_checksumSettings, &ChecksumSettingsEditor::changed, this, &StepDialog::refresh);
        break;
    }
    case Step::Type::Transfer: {
        // 先选按什么找(文件名 / 标签)，再选拿什么去找：文件区里的文件名或标签，或者某个变量的值。
        // 变量本身不是文件，是拿它的值(比如 CRC 7583)去文件区里找；改一下变量就换了要传的固件
        buildFilePicker(step, files, variables);
        // 传输方式、等接收方多久在这一步里设(跟要烧的设备、前面做了什么有关，不归文件管)。
        // 老流程这一步没设的：先填上老版本在那个文件上设的，保存后就记在这一步里
        m_transfer = new TransferOptionsEditor(this);
        TransferOptions options = step.transferOptions;
        if (!step.ownTransferOptions && files) {
            QStringList missing;  // 写的是变量：拿变量现在的值去找(${FLASH_TARGET} → 7583)
            const int index = files->find(Automation::expandVariables(step.file, variables, &missing), step.fileBy);
            if (index >= 0 && files->at(index).hasLegacyOptions)
                options = files->at(index).legacyOptions;
        }
        m_transfer->setValue(options);
        m_onFail = new QComboBox(this);
        m_onFail->addItem(tr("流程失败"));
        m_onFail->addItem(tr("记录并继续"));
        m_onFail->setCurrentIndex(step.continueOnFail ? 1 : 0);
        auto *note = new QLabel(tr("XMODEM / YMODEM 收到接收方发送的 'C' 后开始传输，等待时长由「握手超时」决定，无需另加等待步骤"), this);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        HelpText::attach(note);

        m_form->addRow(tr("查找方式"), m_fileBy);
        m_form->addRow(tr("匹配值"), m_file);
        m_form->addRow(tr("查找范围"), m_fileScope);
        m_form->addRow(m_transfer);
        m_form->addRow(tr("失败处理"), m_onFail);
        m_form->addRow(note);
        connect(m_file, &QComboBox::currentIndexChanged, this, &StepDialog::refresh);
        connect(m_transfer, &TransferOptionsEditor::changed, this, &StepDialog::refresh);
        break;
    }
    }

    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    m_buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    m_form->addRow(tr("步骤名称"), m_id);
    m_form->addRow(m_error);
    m_form->addRow(m_buttons);
    m_form->setSizeConstraint(QLayout::SetFixedSize);  // 显示的项变多变少时，对话框跟着变大变小
    setMinimumWidth(460);

    refresh();
}

// 文件区文件的选择(传输、计算校验)：先选按什么找(文件名 / 标签)，再选拿什么去找
void StepDialog::buildFilePicker(const Step &step, const FileStore *files, const Automation::Variables &variables)
{
    m_fileBy = new QComboBox(this);
    m_fileBy->setObjectName(QStringLiteral("transferFileBy"));
    m_fileBy->addItem(tr("文件名"), int(FileStore::Match::Name));
    m_fileBy->addItem(tr("标签"), int(FileStore::Match::Tag));
    // 老流程没写按什么找的：写的正好是某个标签(又不是文件名)就算按标签
    // (写的是变量就看变量现在的值)
    FileStore::Match by = step.fileBy;
    if (by == FileStore::Match::Any) {
        QStringList missing;
        const QString key = Automation::expandVariables(step.file, variables, &missing);
        const bool isTag = files && files->allTags().contains(key);
        bool isName = false;
        for (int i = 0; files && i < files->count(); ++i)
            isName = isName || files->at(i).name == key || files->at(i).id == key;
        by = isTag && !isName ? FileStore::Match::Tag : FileStore::Match::Name;
    }
    m_fileBy->setCurrentIndex(by == FileStore::Match::Tag ? 1 : 0);
    m_fileBy->setToolTip(tr("固件按 CRC 设置标签时选择「标签」，再选择存放 CRC 的变量：修改变量即可切换要传输的固件"));
    m_file = new QComboBox(this);
    m_file->setObjectName(QStringLiteral("transferFile"));
    m_file->setEditable(true);  // 限定文件夹时可以手写通配符(*.bin)
    QStringList names;
    for (auto it = variables.cbegin(); it != variables.cend(); ++it)
        names.append(it.key());
    m_fileScope = new FileScopeEditor(files, names, this);
    m_fileScope->setStep(step);
    connect(m_fileScope, &FileScopeEditor::changed, this, &StepDialog::refresh);
    connect(m_file, &QComboBox::currentTextChanged, this, &StepDialog::refresh);
    // 按什么找换了：重新列出能选的(文件名 / 标签，后面跟着变量)，能留着的选择留着
    const Automation::Variables stepVariables = variables;
    auto fill = [this, files, stepVariables](const QString &selected) {
        const QSignalBlocker block(m_file);
        m_file->clear();
        const bool byTag = m_fileBy->currentData().toInt() == int(FileStore::Match::Tag);
        if (byTag) {
            for (const QString &tag : files ? files->allTags() : QStringList())
                m_file->addItem(tag, tag);
        } else {
            for (int i = 0; files && i < files->count(); ++i)
                m_file->addItem(files->at(i).name, files->at(i).name);
        }
        for (auto it = stepVariables.cbegin(); it != stepVariables.cend(); ++it)
            m_file->addItem(tr("变量 %1(当前值：%2)").arg(it.key(), it.value()), QStringLiteral("${%1}").arg(it.key()));
        int index = m_file->findData(selected);
        // 老流程按编号写的文件：换成它的名字
        for (int i = 0; index < 0 && files && i < files->count(); ++i)
            if (files->at(i).id == selected) index = m_file->findData(files->at(i).name);
        if (index < 0 && !selected.isEmpty()) {  // 文件区里现在没有(别的电脑上的)：原样列出来，不悄悄换掉
            m_file->addItem(tr("%1(文件区中不存在)").arg(selected), selected);
            index = m_file->count() - 1;
        }
        m_file->setCurrentIndex(qMax(0, index));
    };
    fill(step.file);
    connect(m_fileBy, &QComboBox::currentIndexChanged, this, [this, fill] {
        fill(fileKey());
        refresh();
    });
}

QString StepDialog::fileKey() const
{
    // 选的是列表里的项：取它的数据(变量项显示的是说明文字)；手写的(通配符、新名字)原样
    const int index = m_file->findText(m_file->currentText());
    if (index >= 0 && !m_file->itemData(index).toString().isEmpty())
        return m_file->itemData(index).toString();
    return m_file->currentText().trimmed();
}

QJsonObject StepDialog::buildJson() const
{
    // 从原来那一步的配置开始改：判断步骤的 then / else 分支就原样带上了
    QJsonObject json = m_step.toJson();
    // 组合条件：填好的条件写成 "and" / "or"(填得不对的不写，refresh 里先报错)
    auto insertMoreChecks = [this](QJsonObject &target) {
        std::vector<Automation::Check> more;
        bool any = false;
        if (!m_more || !m_more->value(&more, &any, nullptr) || more.empty())
            return;
        QJsonArray items;
        for (const Automation::Check &check : more)
            items.append(check.toJson());
        target.insert(any ? "or" : "and", items);
    };
    const QString id = m_id->text().trimmed();
    if (id.isEmpty())
        json.remove("id");
    else
        json.insert("id", id);

    switch (m_step.type) {
    case Step::Type::ChannelSend:
        json.insert("action", m_channelAction->currentData().toString());
        json.remove("profile");
        if (!m_channelProfile->currentData().toString().isEmpty())
            json.insert("profile", m_channelProfile->currentData().toString());
        break;
    case Step::Type::Send:
        for (const char *key : {"command", "data", "format", "lineEnding"})
            json.remove(QLatin1String(key));
        if (m_source->currentIndex() == 1) {
            json.insert("command", m_command->currentData().toString());
        } else {
            json.insert("data", m_content->text());
            if (m_format->currentIndex() == 1)
                json.insert("format", "hex");
            else
                json.insert("lineEnding", QString::fromLatin1(m_ending->currentData().toByteArray()));
        }
        break;
    case Step::Type::Wait:
    case Step::Type::If: {
        Automation::Extract extract;
        Automation::Condition condition;
        json.remove("bytes");
        json.remove("expr");
        json.remove("match");
        json.remove("extract");
        json.remove("condition");
        json.remove("variable");
        json.remove("and");
        json.remove("or");
        if (m_step.type == Step::Type::Wait && m_waitKind && m_waitKind->currentIndex() == 1) {  // 按字节等
            json.insert("bytes", m_bytes->text().trimmed());
        } else if ((m_step.type == Step::Type::Wait && m_waitKind && m_waitKind->currentIndex() == 2)
                   || (m_step.type == Step::Type::If && m_checkSource && m_checkSource->currentIndex() == 2)) {
            json.insert("expr", m_expr->text().trimmed());
        } else {
            if (m_match->value(&extract, &condition, nullptr)) {
                json.insert("extract", extract.toJson());
                json.insert("condition", condition.toJson());
            }
            if (m_step.type == Step::Type::If && m_checkSource->currentIndex() == 1)
                json.insert("variable", m_checkVariable->currentText().trimmed());
            insertMoreChecks(json);
        }
        if (m_step.type == Step::Type::If)
            break;
        json.insert("timeoutMs", m_timeout->value());
        json.insert("retries", m_retries->value());
        json.insert("resend", m_resend->isChecked());
        json.remove("goto");
        if (m_onTimeout->currentIndex() == 2) {
            json.insert("onTimeout", "goto");
            json.insert("goto", m_gotoTarget->currentText().trimmed());
        } else {
            json.insert("onTimeout", m_onTimeout->currentIndex() == 1 ? "continue" : "fail");
        }
        if (m_saveAs->text().trimmed().isEmpty())
            json.remove("saveAs");
        else
            json.insert("saveAs", m_saveAs->text().trimmed());
        break;
    }
    case Step::Type::Repeat: {
        json.remove("times");
        json.remove("until");
        json.remove("while");
        json.remove("forEach");
        const int mode = m_repeatMode->currentIndex();
        if (mode == 3) {
            const bool disk = m_eachSource->currentIndex() == 1;
            QJsonObject each{{disk ? "dir" : "folder", disk ? m_eachDir->text().trimmed() : m_eachFolder->currentText().trimmed()}};
            if (!m_eachFilter->text().trimmed().isEmpty())
                each.insert("filter", m_eachFilter->text().trimmed());
            if (m_eachRecursive->isChecked())
                each.insert("recursive", true);
            if (m_eachSort->currentData().toString() != QLatin1String("name"))
                each.insert("sort", m_eachSort->currentData().toString());
            if (!disk && m_eachRefresh->isChecked())
                each.insert("refresh", true);
            each.insert("as", m_eachAs->text().trimmed());
            json.insert("forEach", each);
            break;
        }
        json.insert("times", m_times->value());
        if (mode == 1 || mode == 2) {
            QJsonObject cond;
            if (m_checkSource->currentIndex() == 2) {
                cond.insert("expr", m_expr->text().trimmed());
            } else {
                Automation::Extract extract;
                Automation::Condition condition;
                if (m_match->value(&extract, &condition, nullptr)) {
                    cond.insert("extract", extract.toJson());
                    cond.insert("condition", condition.toJson());
                }
                if (m_checkSource->currentIndex() == 1)
                    cond.insert("variable", m_checkVariable->currentText().trimmed());
                insertMoreChecks(cond);
            }
            json.insert(mode == 2 ? "while" : "until", cond);
        }
        break;
    }
    case Step::Type::Break:
    case Step::Type::Continue:
        break;
    case Step::Type::Goto:
        json.insert("target", m_gotoTarget->currentText().trimmed());
        break;
    case Step::Type::Set:
        json.insert("name", m_setName->currentText().trimmed());
        json.insert("value", m_setValue->text());
        if (m_setCalc->isChecked())
            json.insert("calc", true);
        break;
    case Step::Type::Notify:
        json.insert("message", m_message->text());
        json.insert("wait", m_waitForUser->isChecked());
        break;
    case Step::Type::Extension: {
        QJsonObject args;
        for (const auto &[name, widget] : m_extensionArgs) {
            if (auto *edit = qobject_cast<QLineEdit *>(widget))
                args.insert(name, edit->text());
            else if (auto *box = qobject_cast<QComboBox *>(widget))
                args.insert(name, box->currentText());
        }
        json.remove("args");
        if (!args.isEmpty())
            json.insert("args", args);
        json.remove("saveAs");
        if (!m_saveAs->text().trimmed().isEmpty())
            json.insert("saveAs", m_saveAs->text().trimmed());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Script:
        json.insert("code", m_code->toPlainText());
        json.remove("saveAs");
        if (!m_saveAs->text().trimmed().isEmpty())
            json.insert("saveAs", m_saveAs->text().trimmed());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    case Step::Type::Run:
    case Step::Type::Http: {
        if (m_step.type == Step::Type::Run) {
            json.insert("program", m_program->text().trimmed());
            json.insert("arguments", QJsonArray::fromStringList(QProcess::splitCommand(m_arguments->text())));
        } else {
            json.insert("method", m_method->currentText());
            json.insert("url", m_url->text().trimmed());
            QJsonObject headers;
            for (const QString &line : m_headers->toPlainText().split('\n')) {
                const qsizetype colon = line.indexOf(QLatin1Char(':'));
                if (colon > 0)
                    headers.insert(line.left(colon).trimmed(), line.mid(colon + 1).trimmed());
            }
            json.remove("headers");
            if (!headers.isEmpty())
                json.insert("headers", headers);
            json.remove("body");
            if (!m_body->toPlainText().isEmpty())
                json.insert("body", m_body->toPlainText());
        }
        json.insert("timeoutMs", m_timeout->value());
        for (const auto &[key, edit] : {std::pair{"saveAs", m_saveAs}, std::pair{"codeAs", m_codeAs}}) {
            json.remove(QLatin1String(key));
            if (!edit->text().trimmed().isEmpty())
                json.insert(QLatin1String(key), edit->text().trimmed());
        }
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Modbus:
        json.insert("request", m_modbusRequest->text().trimmed());
        json.insert("timeoutMs", m_timeout->value());
        json.remove("saveAs");
        if (!m_saveAs->text().trimmed().isEmpty())
            json.insert("saveAs", m_saveAs->text().trimmed());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    case Step::Type::Record: {
        json.insert("file", m_recordFile->text().trimmed());
        // 「列名 = 值」：第一个 = 前面是列名，后面是值(值里可以再有 =)；没有 = 的整行当列名、值空着
        QJsonArray columns;
        for (const QString &line : m_columns->toPlainText().split('\n')) {
            if (line.trimmed().isEmpty())
                continue;
            const qsizetype equal = line.indexOf(QLatin1Char('='));
            const QString name = (equal < 0 ? line : line.left(equal)).trimmed();
            const QString value = equal < 0 ? QString() : line.mid(equal + 1).trimmed();
            columns.append(QJsonObject{{"name", name}, {"value", value}});
        }
        json.insert("columns", columns);
        json.insert("time", m_recordTime->isChecked());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Delay:
        json.insert("ms", m_ms->value());
        break;
    case Step::Type::Log:
        json.insert("message", m_message->text());
        // 「自定义…」还没选颜色时是 "#"：当成默认
        if (const QString level = m_level->currentData().toString(); !level.isEmpty() && level != QLatin1String("#"))
            json.insert("level", level);
        break;
    case Step::Type::Return:
        json.insert("result", m_success->currentIndex() == 0 ? "success" : "fail");
        json.insert("message", m_message->text());
        json.remove("value");
        if (m_returnValue && !m_returnValue->text().isEmpty())
            json.insert("value", m_returnValue->text());
        break;
    case Step::Type::Sound:
        json.insert("sound", m_sound->currentData().toString());
        json.insert("durationMs", qRound(m_soundSeconds->value() * 1000));
        break;
    case Step::Type::Call: {
        json.insert("flow", m_flow->currentData().toString());
        QJsonObject args;
        for (const auto &[pName, edit] : m_callArgEdits) {
            const QString val = edit->text();
            if (!val.isEmpty())
                args.insert(pName, val);
        }
        json.remove("args");
        if (!args.isEmpty())
            json.insert("args", args);
        json.remove("saveAs");
        if (m_saveAs && !m_saveAs->text().trimmed().isEmpty())
            json.insert("saveAs", m_saveAs->text().trimmed());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::File: {
        const auto tags = [](const QLineEdit *edit) {
            QJsonArray list;
            for (const QString &tag : edit->text().split(QRegularExpression(QStringLiteral("[,，、]")), Qt::SkipEmptyParts)) {
                if (!tag.trimmed().isEmpty())
                    list.append(tag.trimmed());
            }
            return list;
        };
        const QString action = m_fileAction->currentData().toString();
        for (const char *key : {"file", "to", "add", "remove", "removePrefix", "set", "importTo", "saveAs", "onConflict",
                                "folder", "subfolders", "pick", "refresh", "download"})
            json.remove(QLatin1String(key));
        json.insert("action", action);
        if (action == QLatin1String("sync")) {
            json.insert("to", m_fileToFolder->folder());
            if (m_fileSyncSub->isChecked())
                json.insert("subfolders", true);
        } else {
            json.insert("file", m_fileTarget->currentText().trimmed());
            m_fileScope->writeJson(json);
        }
        if (action == QLatin1String("rename"))
            json.insert("to", m_fileToName->text().trimmed());
        else if (action == QLatin1String("move") || action == QLatin1String("import") || action == QLatin1String("upload"))
            json.insert("to", m_fileToFolder->folder());
        const bool metaOnly = action == QLatin1String("tag") || action == QLatin1String("move")
                              || action == QLatin1String("rename") || action == QLatin1String("favorite")
                              || action == QLatin1String("unfavorite");
        if (metaOnly && m_fileImport->isChecked())
            json.insert("importTo", m_fileImportTo->folder());
        if (!m_fileSaveAs->text().trimmed().isEmpty() && action != QLatin1String("sync") && action != QLatin1String("upload"))
            json.insert("saveAs", m_fileSaveAs->text().trimmed());
        if (action == QLatin1String("tag")) {
            if (const QJsonArray set = tags(m_tagsSet); !set.isEmpty())
                json.insert("set", set);
            if (const QJsonArray add = tags(m_tagsAdd); !add.isEmpty())
                json.insert("add", add);
            if (const QJsonArray remove = tags(m_tagsRemove); !remove.isEmpty())
                json.insert("remove", remove);
            if (!m_tagPrefix->text().trimmed().isEmpty())
                json.insert("removePrefix", m_tagPrefix->text().trimmed());
            static const char *const conflicts[] = {"fail", "skip", "move", "suffix"};
            json.insert("onConflict", QLatin1String(conflicts[m_tagConflict->currentIndex()]));
        }
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Checksum: {
        for (const char *key : {"file", "fileBy", "path", "hex", "text", "model", "spec", "range", "output", "expect",
                                "saveAs", "sizeAs", "folder", "subfolders", "pick", "refresh", "download"})
            json.remove(QLatin1String(key));
        switch (m_checksumSource->currentIndex()) {
        case 0:
            json.insert("file", fileKey());
            json.insert("fileBy", FileStore::matchKey(FileStore::Match(m_fileBy->currentData().toInt())));
            m_fileScope->writeJson(json);
            break;
        case 1: json.insert("path", m_checksumPath->text().trimmed()); break;
        case 2: json.insert("hex", m_checksumData->text()); break;
        default: json.insert("text", m_checksumData->text()); break;
        }
        // 算法、区间、输出：跟校验计算器存的写法一样
        const QJsonObject settings = m_checksumSettings->settings().toJson();
        for (const char *key : {"model", "spec", "range", "output"}) {
            if (settings.contains(QLatin1String(key)))
                json.insert(QLatin1String(key), settings.value(QLatin1String(key)));
        }
        if (const QString preset = m_checksumSettings->settings().preset; preset.contains(QLatin1String("${"))) {
            json.remove("spec");
            json.insert("model", preset);  // 模型写变量：运行时再找预设
        }
        for (const auto &[key, edit] : {std::pair{"expect", m_expect}, std::pair{"saveAs", m_saveAs},
                                        std::pair{"sizeAs", m_sizeAs}}) {
            if (!edit->text().trimmed().isEmpty())
                json.insert(QLatin1String(key), edit->text().trimmed());
        }
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    case Step::Type::Transfer:
        json.insert("file", fileKey());
        m_fileScope->writeJson(json);
        // 按什么找总是写明(name / tag)
        json.insert("fileBy", FileStore::matchKey(FileStore::Match(m_fileBy->currentData().toInt())));
        json.insert("transfer", m_transfer->value().toJson());
        json.insert("onFail", m_onFail->currentIndex() == 1 ? "continue" : "fail");
        break;
    }
    return json;
}

void StepDialog::rebuildCallArgs(const QList<QPair<QString, QString>> &initial)
{
    if (!m_callArgsForm || !m_flow)
        return;
    while (m_callArgsForm->rowCount() > 0)
        m_callArgsForm->removeRow(0);
    m_callArgEdits.clear();

    const QString targetId = m_flow->currentData().toString();
    const Flow *target = nullptr;
    for (const Flow &flow : std::as_const(m_allFlows)) {
        if (flow.id == targetId) {
            target = &flow;
            break;
        }
    }
    if (target) {
        QHash<QString, QString> initMap;
        for (const auto &[k, v] : initial)
            initMap.insert(k, v);
        for (const auto &[pName, def] : target->params) {
            auto *edit = new QLineEdit(initMap.value(pName), m_callArgsBox);
            edit->setObjectName(QStringLiteral("callArg_") + pName);
            edit->setPlaceholderText(def.isEmpty() ? tr("可选") : tr("默认：%1").arg(def));
            connect(edit, &QLineEdit::textChanged, this, &StepDialog::refresh);
            m_callArgsForm->addRow(pName, withVariableButton(edit, m_variables, m_callArgsBox));
            m_callArgEdits.append({pName, edit});
        }
    }
    m_form->setRowVisible(m_callArgsBox, !m_callArgEdits.isEmpty());
}

void StepDialog::fillSounds(const QString &select)
{
    const QSignalBlocker blocker(m_sound);  // 重新填的时候不触发 refresh
    m_sound->clear();
    for (const QString &sound : Automation::builtinSounds())
        m_sound->addItem(tr("%1(内置)").arg(SoundPlayer::title(sound)), sound);
    const QStringList imported = SoundPlayer::userSounds();
    if (!imported.isEmpty())
        m_sound->insertSeparator(m_sound->count());
    for (const QString &sound : imported)
        m_sound->addItem(sound, sound);
    // 配置里写的声音找不到(导入的文件被删了)：也列出来，让人看得到是哪个
    if (m_sound->findData(select) < 0 && !select.isEmpty())
        m_sound->addItem(tr("%1(文件不存在)").arg(select), select);
    m_sound->insertSeparator(m_sound->count());
    m_sound->addItem(tr("导入声音文件…"));  // 没有 data：选到它就是要导入
    m_sound->setCurrentIndex(qMax(0, m_sound->findData(select)));
}

// 文件操作：按操作种类显示对应的行，检查必填项和三种文件的规则(导入的文件不能移进关联 / 在线文件夹)
QString StepDialog::refreshFileStep(const QString &previousError)
{
    const QString action = m_fileAction->currentData().toString();
    const auto is = [&action](const char *name) { return action == QLatin1String(name); };
    const bool tag = is("tag");
    const bool sync = is("sync");
    const bool metaOnly = tag || is("move") || is("rename") || is("favorite") || is("unfavorite");
    m_form->setRowVisible(m_fileTargetRow, !sync);
    m_form->setRowVisible(m_fileScope, !sync && !is("import"));
    m_form->setRowVisible(m_fileToFolder, is("move") || is("import") || is("upload") || sync);
    m_form->setRowVisible(m_fileToName, is("rename"));
    for (QWidget *w : {static_cast<QWidget *>(m_tagsSet), static_cast<QWidget *>(m_tagsRemove),
                       static_cast<QWidget *>(m_tagPrefix), static_cast<QWidget *>(m_tagsAdd),
                       static_cast<QWidget *>(m_tagConflict)})
        m_form->setRowVisible(w, tag);
    m_form->setRowVisible(m_fileImportRow, metaOnly);
    m_fileImportTo->setEnabled(m_fileImport->isChecked());
    m_form->setRowVisible(m_fileSyncSub, sync);
    m_form->setRowVisible(m_fileSaveAs, !sync && !is("upload"));
    if (auto *label = qobject_cast<QLabel *>(m_form->labelForField(m_fileToFolder)))
        label->setText(sync ? tr("要同步的文件夹") : is("upload") ? tr("在线文件夹") : tr("目标文件夹"));
    static const QHash<QString, const char *> notes = {
        {QStringLiteral("tag"), QT_TR_NOOP("先覆盖或移除标签，再添加标签。文件可写文件区中文件的名称、标签，或「遍历文件夹」循环中的 ${F}")},
        {QStringLiteral("move"), QT_TR_NOOP("只移动导入的文件，且不能移入关联文件夹、在线文件夹(其中是真实文件)。目标文件夹留空表示顶层")},
        {QStringLiteral("rename"), QT_TR_NOOP("导入的文件只改文件区中显示的名称；关联文件夹、在线文件夹中的文件会改电脑上或在线位置的真实文件名")},
        {QStringLiteral("favorite"), QT_TR_NOOP("收藏的文件在文件区和视频控件中带星标并排在前面")},
        {QStringLiteral("unfavorite"), QT_TR_NOOP("取消收藏，不影响文件本身")},
        {QStringLiteral("remove"), QT_TR_NOOP("只移除导入的文件，电脑上的原文件不受影响；关联文件夹、在线文件夹中的真实文件不在流程中删除")},
        {QStringLiteral("import"), QT_TR_NOOP("导入到普通文件夹只登记路径；导入到关联文件夹会复制进该目录，导入到在线文件夹会上传。相对路径按测试记录文件夹")},
        {QStringLiteral("upload"), QT_TR_NOOP("文件可写电脑上的路径(相对路径按测试记录文件夹，如「记录到表格」生成的 CSV)或文件区中的文件；在线位置有同名文件时覆盖")},
        {QStringLiteral("sync"), QT_TR_NOOP("在线文件夹重新读取在线位置，关联文件夹按电脑上的目录同步；普通文件夹无需同步")},
    };
    m_fileNote->setText(tr(notes.value(action, "")));
    if (!previousError.isEmpty())
        return previousError;
    const QString to = m_fileToFolder->folder();
    if (!sync && m_fileTarget->currentText().trimmed().isEmpty())
        return tr("请选择或填写要处理的文件");
    if (tag && m_tagsSet->text().trimmed().isEmpty() && m_tagsAdd->text().trimmed().isEmpty()
        && m_tagsRemove->text().trimmed().isEmpty() && m_tagPrefix->text().trimmed().isEmpty())
        return tr("请至少填写一项：覆盖标签、添加标签、移除标签或移除前缀");
    if (is("rename") && m_fileToName->text().trimmed().isEmpty())
        return tr("请填写新名称");
    if ((sync || is("upload")) && to.isEmpty())
        return sync ? tr("请选择要同步的文件夹") : tr("请选择要上传到的在线文件夹");
    const bool literal = !to.contains(QStringLiteral("${"));
    if (m_files && literal) {
        if (is("move") && m_files->isSourceFolder(to))
            return tr("「%1」是关联文件夹或在线文件夹，导入的文件不能移入").arg(to);
        if (is("upload") && !m_files->isOnlineFolder(to))
            return tr("「%1」不是在线文件夹").arg(to);
    }
    const QString importTo = m_fileImportTo->folder();
    if (metaOnly && m_fileImport->isChecked() && m_files && !importTo.contains(QStringLiteral("${"))
        && m_files->isSourceFolder(importTo))
        return tr("「先导入到」只能选普通文件夹；要放进关联文件夹、在线文件夹请改用「导入」");
    const QString saveAs = m_fileSaveAs->text().trimmed();
    if (!saveAs.isEmpty() && !Automation::isValidVariableName(saveAs))
        return tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(saveAs);
    return QString();
}

void StepDialog::refresh()
{
    QString error;

    if (m_step.type == Step::Type::Send) {
        const bool useCommand = m_source->currentIndex() == 1;
        const bool hex = m_format->currentIndex() == 1;
        m_form->setRowVisible(m_command, useCommand);
        m_form->setRowVisible(m_contentRow, !useCommand);  // 内容那一行是个布局(输入框 + 变量按钮)
        m_form->setRowVisible(m_format, !useCommand);
        m_form->setRowVisible(m_ending, !useCommand && !hex);  // 十六进制按写的字节原样发，不加行尾
        m_content->setPlaceholderText(hex ? tr("例如 AA 55 01") : tr("例如 f"));
        if (useCommand && m_command->count() == 0)
            error = tr("「指令」列表中尚无指令，请先新建或选择「直接输入」");
        else if (!useCommand && m_content->text().isEmpty())
            error = tr("请输入发送内容");
    }
    if (m_step.type == Step::Type::Call && m_flow->count() == 0)
        error = tr("暂无可调用的其他流程，请先新建");
    if (m_step.type == Step::Type::File)
        error = refreshFileStep(error);
    if (m_step.type == Step::Type::Checksum) {
        const int source = m_checksumSource->currentIndex();
        m_form->setRowVisible(m_fileBy, source == 0);
        m_form->setRowVisible(m_file, source == 0);
        m_form->setRowVisible(m_fileScope, source == 0);
        m_form->setRowVisible(m_checksumPathRow, source == 1);
        m_form->setRowVisible(m_checksumDataRow, source >= 2);
        m_checksumData->setPlaceholderText(source == 2 ? tr("例如 AA 55 ${CMD} ${DATA}") : tr("例如 ${SN}"));
        if (source == 0 && m_file->count() == 0)
            error = tr("文件区暂无文件，请先在「文件」标签中添加");
        else if (source == 1 && m_checksumPath->text().trimmed().isEmpty())
            error = tr("请填写文件路径");
        else if (source >= 2 && m_checksumData->text().isEmpty())
            error = tr("请输入要计算校验的数据");
        else if (m_checksumSettings->hasError())
            error = tr("校验参数有误，请检查标红的项");
    }
    if (m_step.type == Step::Type::Transfer) {
        if (m_file->count() == 0)
            error = tr("文件区暂无文件，请先在「文件」标签中添加");
    }
    if (m_onTimeout)
        m_form->setRowVisible(m_gotoTarget, m_onTimeout->currentIndex() == 2);
    const bool checkExpr = m_checkSource && m_checkSource->currentIndex() == 2;
    const int repeatMode = m_repeatMode ? m_repeatMode->currentIndex() : -1;
    const bool checkingRepeat = !m_repeatMode || repeatMode == 1 || repeatMode == 2;
    if (m_eachSource) {
        const bool each = repeatMode == 3;
        const bool disk = m_eachSource->currentIndex() == 1;
        m_form->setRowVisible(m_times, !each);
        m_form->setRowVisible(m_eachSource, each);
        m_form->setRowVisible(m_eachFolder, each && !disk);
        m_form->setRowVisible(m_eachDirRow, each && disk);
        m_form->setRowVisible(m_eachFilter, each);
        m_form->setRowVisible(m_eachRecursive, each);
        m_form->setRowVisible(m_eachSort, each);
        m_form->setRowVisible(m_eachRefresh, each && !disk);
        m_form->setRowVisible(m_eachAs, each);
        m_form->setRowVisible(m_eachNote, each);
        const QString as = m_eachAs->text().trimmed();
        m_eachNote->setText(tr("每个文件执行一遍循环体，当前文件存入变量：${%1} 文件(文件区为文件编号，电脑上为完整路径)、"
                               "${%1_NAME} 名称、${%1_PATH} 本机路径、${%1_SIZE} 字节数、${%1_INDEX} 序号、"
                               "${%1_EXT} 扩展名、${%1_MTIME} 修改时间")
                                .arg(as.isEmpty() ? QStringLiteral("F") : as));
        if (each && disk && m_eachDir->text().trimmed().isEmpty())
            error = tr("请填写或选择电脑上的文件夹");
    }
    if (m_checkSource) {
        m_form->setRowVisible(m_checkSource, checkingRepeat);
        m_form->setRowVisible(m_checkVariable, checkingRepeat && m_checkSource->currentIndex() == 1);
        m_form->setRowVisible(m_expr, checkingRepeat && checkExpr);
        m_form->setRowVisible(m_exprNote, checkingRepeat && checkExpr && HelpText::shown());
        m_form->setRowVisible(m_match, checkingRepeat && !checkExpr);
        if (m_more)
            m_form->setRowVisible(m_more, checkingRepeat && !checkExpr);
        if (repeatMode == 0 && m_times->value() == 0)
            error = tr("选择「不限次数」时须设置循环条件（until 或 while），否则无法终止");
        if (checkingRepeat && checkExpr && m_expr->text().trimmed().isEmpty() && error.isEmpty())
            error = tr("请输入条件表达式");
    }
    if ((m_step.type == Step::Type::Goto || (m_onTimeout && m_onTimeout->currentIndex() == 2))
        && m_gotoTarget->currentText().trimmed().isEmpty() && error.isEmpty())
        error = stepIdsEmpty(m_gotoTarget) ? tr("当前流程中尚无已命名步骤：请先为目标步骤设置「步骤名称」")
                                           : tr("请选择跳转目标");
    if (m_step.type == Step::Type::Notify && m_message->text().trimmed().isEmpty() && error.isEmpty())
        error = tr("请输入提示内容");
    const bool waitBytes = m_waitKind && m_waitKind->currentIndex() == 1;
    const bool waitExpr = m_waitKind && m_waitKind->currentIndex() == 2;
    if (m_waitKind) {
        m_form->setRowVisible(m_match, !waitBytes && !waitExpr);
        m_form->setRowVisible(m_more, !waitBytes && !waitExpr);
        m_form->setRowVisible(m_bytes, waitBytes);
        m_form->setRowVisible(m_bytesNote, waitBytes && HelpText::shown());
        m_form->setRowVisible(m_expr, waitExpr);
        m_form->setRowVisible(m_exprNote, waitExpr && HelpText::shown());
        m_saveAs->setToolTip(waitBytes ? tr("等待成功后，将收到的字节(形如 AA 55 01 00)存入此变量")
                             : waitExpr ? tr("等待成功后，将匹配到的整行文本存入此变量")
                                        : tr("等待成功后，将按上方取值方式提取的值存入此变量(未设置取值方式时为整行)"));
        if (waitBytes && m_bytes->text().trimmed().isEmpty() && error.isEmpty())
            error = tr("请填写要等待的字节，例如 79");
        if (waitExpr && m_expr->text().trimmed().isEmpty() && error.isEmpty())
            error = tr("请输入等待条件表达式");
    }
    if (m_match && !waitBytes && !waitExpr && !checkExpr && error.isEmpty() && checkingRepeat)
        m_match->value(nullptr, nullptr, &error);
    if (m_more && !waitBytes && !waitExpr && !checkExpr && error.isEmpty() && checkingRepeat)
        m_more->value(nullptr, nullptr, &error);

    // 上面那些常见的先用好懂的话说；其余交给引擎自己的检查
    Step parsed;
    if (error.isEmpty() && !Step::fromJson(buildJson(), parsed, tr("这一步"), &error))
        parsed = Step();
    if (error.isEmpty())
        m_step = parsed;

    // 发送：显示实际发哪些字节，"f" 和 "f\r\n" 对设备来说不一样
    if (m_preview) {
        m_preview->clear();
        if (error.isEmpty() && parsed.command.isEmpty()) {
            // 内容里有变量：按变量现在的值算实际发什么(运行时也是这样换)
            Command expanded = parsed.inlineCommand;
            QStringList missing;
            expanded.content = Automation::expandVariables(expanded.content, m_variables, &missing);
            QString problem;
            bool ok = expanded.format != Command::Format::Hex
                      || Automation::fillHexVariables(&expanded.content, m_variables, &problem);
            // ${变量:i16le} 的变量还没有值(运行中才 set / saveAs 的)：按 0 算，看个字节排布
            const bool zeroed = ok && HexValue::contains(expanded.content);
            if (zeroed)
                ok = HexValue::fill(&expanded.content, [](const QString &, double *value) { *value = 0; return true; }, &problem);
            const QByteArray bytes = ok ? expanded.payload(&ok) : QByteArray();
            if (!problem.isEmpty())
                m_preview->setText(problem);
            else if (ok)
                m_preview->setText((zeroed ? tr("没有值的变量按 0 算，实际发送 %1 字节：%2") : tr("实际发送 %1 字节：%2"))
                                       .arg(bytes.size()).arg(QString::fromLatin1(bytes.toHex(' ').toUpper())));
        }
        m_preview->setVisible(!m_preview->text().isEmpty());
    }

    m_error->setText(error);
    m_error->setVisible(!error.isEmpty());
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(error.isEmpty());
}
