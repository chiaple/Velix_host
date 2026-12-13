#include "ui/flowdialog.h"
#include "automation/automationstore.h"
#include "ui/variableprompt.h"
#include "ui/revealhover.h"

#include <algorithm>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

#include "automation/describe.h"
#include "automation/flowcode.h"
#include "data/filestore.h"
#include "ui/codeeditor.h"
#include "ui/flowcodehighlighter.h"
#include "ui/folderchooser.h"
#include "ui/stepdialog.h"
#include "ui/theme.h"
#include "ui/variablebutton.h"

using Automation::Flow;
using Automation::Step;

namespace {

constexpr int kBranchIndent = 24;  // 分支里的步骤往右缩进多少

QString declaredInputType(const Automation::VariableInput &input)
{
    if (!input.choicesScript.isEmpty())
        return QObject::tr("候选值表达式");
    if (input.choicesFrom == QLatin1String("fileFolders"))
        return QObject::tr("文件区的文件夹");
    if (input.choicesFrom == QLatin1String("checksumModels"))
        return QObject::tr("全部校验模型");
    return input.choices.isEmpty() ? QObject::tr("纯文本") : QObject::tr("可选值");
}

QToolButton *cardButton(const QString &iconName, int iconSize, const QString &tip, QWidget *parent,
                        const QString &hoverColorKey = QString())
{
    auto *button = new QToolButton(parent);
    button->setAutoRaise(true);
    Theme::setButtonIcon(button, iconName, QStringLiteral("iconText"), iconSize, hoverColorKey);
    button->setToolTip(tip);
    return button;
}

// 分支的小标题：「满足时」「不满足时」
QLabel *branchTitle(const QString &text)
{
    auto *label = new QLabel(text);
    label->setProperty("role", "sectionTitle");
    return label;
}

void collectWrittenVariables(const std::vector<Step> &steps, const QString &prefix,
                             QMap<QString, QStringList> *written)
{
    auto record = [&](const QString &name, const QString &number) {
        if (name.isEmpty())
            return;
        QStringList &list = (*written)[name];
        if (!list.contains(number))
            list.append(number);
    };
    for (int i = 0; i < int(steps.size()); ++i) {
        const QString number = prefix + QString::number(i + 1);
        const Step &step = steps[i];
        switch (step.type) {
        case Step::Type::Set:
            record(step.variable, number);
            break;
        case Step::Type::Wait:
        case Step::Type::Call:
        case Step::Type::Script:
        case Step::Type::Extension:
            record(step.saveAs, number);
            break;
        case Step::Type::Run:
        case Step::Type::Http:
            record(step.saveAs, number);
            record(step.codeAs, number);
            break;
        case Step::Type::Checksum:
            record(step.saveAs, number);
            record(step.sizeAs, number);
            break;
        case Step::Type::Modbus:
            record(step.saveAs, number);
            break;
        case Step::Type::If:
            collectWrittenVariables(step.thenSteps, number + QStringLiteral("."), written);
            collectWrittenVariables(step.elseSteps, number + QStringLiteral("."), written);
            break;
        case Step::Type::Repeat:
            if (step.forEach) {
                for (const QString &name : step.forEachVariables())
                    record(name, number);
            }
            collectWrittenVariables(step.repeatSteps, number + QStringLiteral("."), written);
            break;
        default:
            break;
        }
    }
}

} // namespace

FlowDialog::FlowDialog(const Flow &flow, const QList<Flow> &allFlows, const CommandStore *commands,
                       const FileStore *files, const Automation::Variables &variables, Apply apply, QWidget *parent,
                       const Automation::AutomationStore *store)
    : QDialog(parent)
    , m_flow(flow)
    , m_allFlows(allFlows)
    , m_commands(commands)
    , m_files(files)
    , m_store(store)
    , m_variables(variables)
    , m_apply(std::move(apply))  // std::move：把 apply 里装的东西直接挪过来，不再复制一份
    , m_name(new QLineEdit(flow.name, this))
    , m_visualTab(new QPushButton(tr("图形视图"), this))
    , m_codeTab(new QPushButton(tr("代码视图"), this))
    , m_pages(new QStackedWidget(this))
    , m_list(nullptr)
    , m_listLayout(new QVBoxLayout)
    , m_codeEditor(new CodeEditor(this))
    , m_error(new QLabel(this))
    , m_checkTimer(new QTimer(this))
{
    setWindowTitle(tr("编辑流程"));
    resize(740, 640);

    m_name->setPlaceholderText(tr("例如 上电检查"));
    // 新建的流程还没被引用，可以在代码视图里改编号；已有的流程编号固定
    m_idLocked = std::any_of(allFlows.cbegin(), allFlows.cend(), [&](const Flow &f) { return f.id == flow.id; });
    auto *idLabel = new QLabel(tr("编号 %1").arg(flow.id), this);
    m_idLabel = idLabel;
    idLabel->setProperty("role", "commandContent");
    idLabel->setToolTip(m_idLocked ? tr("规则和子流程调用按编号查找此流程，因此编号保持不变；名称可自由修改")
                                   : tr("新流程的编号可在代码视图的 flow 后修改；保存后编号保持不变"));

    m_visualTab->setObjectName(QStringLiteral("flowVisualTab"));
    m_visualTab->setProperty("size", "small");
    m_visualTab->setCheckable(true);
    m_visualTab->setChecked(true);
    m_codeTab->setObjectName(QStringLiteral("flowCodeTab"));
    m_codeTab->setProperty("size", "small");
    m_codeTab->setCheckable(true);
    m_codeTab->setChecked(false);
    connect(m_visualTab, &QPushButton::clicked, this, &FlowDialog::switchToVisual);
    connect(m_codeTab, &QPushButton::clicked, this, &FlowDialog::switchToCode);

    auto *header = new QFormLayout;
    auto *nameRow = new QHBoxLayout;
    nameRow->addWidget(m_name, 1);
    nameRow->addWidget(idLabel);
    nameRow->addSpacing(8);
    nameRow->addWidget(m_visualTab);
    nameRow->addWidget(m_codeTab);
    header->addRow(tr("名称"), nameRow);

    // 页面 0：图形视图（顶部参数/局部变量面板 + 步骤卡片列表）
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *holder = new QWidget;
    auto *holderLayout = new QVBoxLayout(holder);
    holderLayout->setContentsMargins(0, 0, 0, 0);
    holderLayout->addLayout(m_listLayout);
    holderLayout->addStretch();
    scroll->setWidget(holder);

    // 页面 1：1:1 双向代码视图
    auto *codePage = new QWidget(this);
    auto *codeLayout = new QVBoxLayout(codePage);
    codeLayout->setContentsMargins(0, 0, 0, 0);
    codeLayout->setSpacing(6);
    auto *codeBar = new QHBoxLayout;
    auto *codeHint = new QLabel(tr("与图形视图 1:1 双向同步，切换回图形视图或点击保存时生效"), codePage);
    codeHint->setProperty("role", "note");
    auto *formatBtn = new QPushButton(tr("格式化"), codePage);
    formatBtn->setObjectName(QStringLiteral("flowCodeFormat"));
    formatBtn->setProperty("size", "small");
    connect(formatBtn, &QPushButton::clicked, this, &FlowDialog::formatCode);
    codeBar->addWidget(codeHint, 1);
    codeBar->addWidget(formatBtn);
    m_codeEditor->setObjectName(QStringLiteral("flowCodeEditor"));
    new FlowCodeHighlighter(m_codeEditor->document());  // 归文档所有
    m_codeEditor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_codeEditor->setLineWrapMode(QPlainTextEdit::NoWrap);
    // 边写边检查：停止输入约半秒后解析一遍，出错的行标红、下方显示原因；只检查，不改图形视图
    m_checkTimer->setSingleShot(true);
    m_checkTimer->setInterval(kCodeCheckDelayMs);
    connect(m_checkTimer, &QTimer::timeout, this, [this] {
        if (m_pages->currentIndex() == 1)
            checkCode(nullptr);
    });
    connect(m_codeEditor, &QPlainTextEdit::textChanged, m_checkTimer, qOverload<>(&QTimer::start));
    codeLayout->addLayout(codeBar);
    codeLayout->addWidget(m_codeEditor, 1);

    m_pages->addWidget(scroll);
    m_pages->addWidget(codePage);

    m_error->setObjectName(QStringLiteral("flowError"));
    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &FlowDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(header);
    layout->addWidget(m_pages, 1);
    layout->addWidget(m_error);
    layout->addWidget(buttons);

    rebuild();
}

// 步骤一有变化就把所有卡片整个重做(跟指令列表一样)，几十步以内很快，比逐张增删简单
void FlowDialog::rebuild()
{
    if (m_list) {
        m_list->hide();
        m_list->deleteLater();  // 正在点的按钮就在旧卡片里，等这次点击处理完再删
    }
    m_list = new QWidget;
    auto *layout = new QVBoxLayout(m_list);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addWidget(createVariablesPanel());
    layout->addWidget(createGlobalsPanel());
    layout->addWidget(createRunInputsPanel());
    addStepList(&m_flow.steps, QString(), layout);

    // 收尾：失败、超时或被停止时执行。编号前面加「收尾」，跟正常步骤区分开
    auto *cleanupTitle = branchTitle(tr("失败或停止时执行（收尾）"));
    cleanupTitle->setObjectName(QStringLiteral("cleanupTitle"));
    layout->addSpacing(6);
    layout->addWidget(cleanupTitle);
    auto *cleanupNote = new QLabel(tr("流程失败、超时或被停止时，结束前依次执行这里的步骤，例如向设备发送停止指令。"
                                      "流程正常成功结束时不执行。"), m_list);
    cleanupNote->setProperty("role", "note");
    cleanupNote->setWordWrap(true);
    layout->addWidget(cleanupNote);
    addStepList(&m_flow.cleanup, tr("收尾 "), layout);
    layout->addWidget(createAddButton(&m_flow.cleanup), 0, Qt::AlignLeft);
    m_listLayout->addWidget(m_list);
}

QWidget *FlowDialog::createVariablesPanel()
{
    auto *panel = new QFrame;
    panel->setProperty("role", "staticCard");
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(10, 8, 8, 8);
    layout->setSpacing(6);

    auto *top = new QHBoxLayout;
    auto *title = new QLabel(tr("输入参数与局部变量"), panel);
    title->setProperty("role", "sectionTitle");
    auto *addParamBtn = new QPushButton(tr("＋ 参数"), panel);
    addParamBtn->setObjectName(QStringLiteral("addParamButton"));
    addParamBtn->setProperty("size", "small");
    connect(addParamBtn, &QPushButton::clicked, this, &FlowDialog::addParam);
    auto *addLocalBtn = new QPushButton(tr("＋ 局部变量"), panel);
    addLocalBtn->setObjectName(QStringLiteral("addLocalButton"));
    addLocalBtn->setProperty("size", "small");
    connect(addLocalBtn, &QPushButton::clicked, this, &FlowDialog::addLocal);
    top->addWidget(title);
    top->addStretch();
    top->addWidget(addParamBtn);
    top->addWidget(addLocalBtn);
    layout->addLayout(top);

    QSet<QString> declared;
    for (int i = 0; i < m_flow.params.size(); ++i) {
        const auto &[pName, def] = m_flow.params.at(i);
        declared.insert(pName);
        auto *row = new QHBoxLayout;
        row->setSpacing(6);
        auto *tag = new QLabel(tr("参数"), panel);
        tag->setProperty("role", "commandTag");
        auto *nameLabel = new QLabel(pName, panel);
        nameLabel->setMinimumWidth(110);
        auto *eq = new QLabel(QStringLiteral("="), panel);
        auto *edit = new QLineEdit(def, panel);
        edit->setObjectName(QStringLiteral("paramDefault_") + pName);
        edit->setPlaceholderText(tr("默认值（可选）"));
        connect(edit, &QLineEdit::textEdited, this, [this, i](const QString &text) {
            if (i < m_flow.params.size())
                m_flow.params[i].second = text;
        });
        auto *remove = cardButton(QStringLiteral("close"), 11, tr("删除"), panel, QStringLiteral("danger"));
        remove->setObjectName(QStringLiteral("closeButton"));
        connect(remove, &QToolButton::clicked, this, [this, i] {
            if (i < m_flow.params.size()) {
                m_flow.params.removeAt(i);
                rebuild();
            }
        });
        row->addWidget(tag);
        row->addWidget(nameLabel);
        row->addWidget(eq);
        row->addWidget(edit, 1);
        row->addWidget(remove);
        layout->addLayout(row);
    }

    for (int i = 0; i < m_flow.locals.size(); ++i) {
        const auto &[lName, init] = m_flow.locals.at(i);
        declared.insert(lName);
        auto *row = new QHBoxLayout;
        row->setSpacing(6);
        auto *tag = new QLabel(tr("局部"), panel);
        tag->setProperty("role", "commandTag");
        auto *nameLabel = new QLabel(lName, panel);
        nameLabel->setMinimumWidth(110);
        auto *eq = new QLabel(QStringLiteral("="), panel);
        auto *edit = new QLineEdit(init, panel);
        edit->setObjectName(QStringLiteral("localValue_") + lName);
        edit->setPlaceholderText(tr("初值（可选）"));
        connect(edit, &QLineEdit::textEdited, this, [this, i](const QString &text) {
            if (i < m_flow.locals.size())
                m_flow.locals[i].second = text;
        });
        auto *remove = cardButton(QStringLiteral("close"), 11, tr("删除"), panel, QStringLiteral("danger"));
        remove->setObjectName(QStringLiteral("closeButton"));
        connect(remove, &QToolButton::clicked, this, [this, i] {
            if (i < m_flow.locals.size()) {
                m_flow.locals.removeAt(i);
                rebuild();
            }
        });
        row->addWidget(tag);
        row->addWidget(nameLabel);
        row->addWidget(eq);
        row->addWidget(edit, 1);
        row->addWidget(remove);
        layout->addLayout(row);
    }

    // 扫描步骤内写入的变量（等待存结果、设变量等），标出写入步骤编号，方便一眼找到变量来源
    QMap<QString, QStringList> written;
    collectWrittenVariables(m_flow.steps, QString(), &written);
    collectWrittenVariables(m_flow.cleanup, tr("收尾 "), &written);
    QStringList implicit;
    for (auto it = written.cbegin(); it != written.cend(); ++it) {
        if (!declared.contains(it.key()))
            implicit.append(tr("%1（第 %2 步）").arg(it.key(), it.value().join(QStringLiteral(", "))));
    }
    if (!implicit.isEmpty()) {
        auto *note = new QLabel(tr("步骤写入变量：%1").arg(implicit.join(QStringLiteral(" · "))), panel);
        note->setProperty("role", "commandContent");
        note->setWordWrap(true);
        note->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(note);
    }
    else if (m_flow.params.isEmpty() && m_flow.locals.isEmpty()) {
        auto *empty = new QLabel(tr("无参数或局部变量；需要复用此流程时可添加参数"), panel);
        empty->setProperty("role", "note");
        empty->setWordWrap(true);
        layout->addWidget(empty);
    }
    return panel;
}

QWidget *FlowDialog::createGlobalsPanel()
{
    QStringList names;
    Automation::expandVariables(m_flow.toJson(false), {}, &names);
    if (m_flow.runInputs)
        names.append(m_flow.runInputs->keys());
    for (const auto &decl : std::as_const(m_flow.variables))
        names.append(decl.name);
    names.removeDuplicates();

    const auto globals = globalVariables();
    const auto params = m_flow.paramNames();
    const auto locals = m_flow.localNames();
    names.removeIf([&](const QString &name) {
        return !globals.contains(name) || params.contains(name) || locals.contains(name);
    });
    auto *panel = new QFrame;
    panel->setProperty("role", "staticCard");
    auto *layout = new QGridLayout(panel);
    layout->setContentsMargins(10, 8, 8, 8);
    layout->setSpacing(6);
    layout->setColumnStretch(2, 1);

    auto *title = new QLabel(tr("全局变量"), panel);
    title->setProperty("role", "sectionTitle");
    layout->addWidget(title, 0, 0, 1, 3);
    auto *add = new QPushButton(tr("＋ 全局变量"), panel);
    add->setObjectName(QStringLiteral("addGlobalButton"));
    add->setProperty("size", "small");
    connect(add, &QPushButton::clicked, this, [this] { editGlobal(); });
    layout->addWidget(add, 0, 3);
    int row = 1;
    for (const QString &name : std::as_const(names)) {
        const auto decl = globalDeclaration(name);
        Automation::VariableInput declared;
        declared.choices = decl.choices;
        declared.choicesFrom = decl.choicesFrom;
        declared.choicesScript = decl.choicesScript;
        auto sources = variableChoiceSources(name, m_allFlows, declared, &m_flow);
        if (sources.isEmpty() && !declared.choicesFrom.isEmpty())
            sources.append({{}, {}, declared});
        auto *label = new QPushButton(panel);
        label->setFlat(true);
        label->setProperty("size", "small");
        label->setText(label->fontMetrics().elidedText(name, Qt::ElideRight, 180));
        label->setObjectName(QStringLiteral("globalDetails_") + name);
        label->setToolTip(tr("查看变量详情：%1").arg(name));
        layout->addWidget(label, row, 0, Qt::AlignLeft);
        connect(label, &QPushButton::clicked, this, [this, name, sources] {
            QStringList summary;
            QStringList definitions;
            for (const auto &[flowId, title, input] : sources) {
                const QString owner = flowId.isEmpty() ? tr("方案变量设置") : title;
                if (!input.choicesScript.isEmpty()) {
                    definitions.append(owner + QLatin1Char('\n') + input.choicesScript);
                } else if (!input.choices.isEmpty()) {
                    definitions.append(owner + QLatin1Char('\n') + input.choices.join(QLatin1Char('\n')));
                }
                summary.append(tr("%1 · %2").arg(owner, declaredInputType(input)));
            }
            QMessageBox details(this);
            details.setWindowTitle(tr("变量详情"));
            details.setTextFormat(Qt::PlainText);
            details.setText(name);
            details.setInformativeText(sources.isEmpty() ? tr("手动填写") : summary.join(QLatin1Char('\n')));
            if (!definitions.isEmpty())
                details.setDetailedText(definitions.join(QStringLiteral("\n\n")));
            details.setStandardButtons(QMessageBox::Close);
            QPushButton *edit = nullptr;
            if (m_flow.runInputs && m_flow.runInputs->contains(name))
                edit = details.addButton(tr("编辑运行参数"), QMessageBox::ActionRole);
            details.exec();
            if (edit && details.clickedButton() == edit)
                editRunInput(name);
        });
        auto *type = new QPushButton(declaredInputType(declared), panel);
        type->setObjectName(QStringLiteral("globalType_") + name);
        type->setProperty("size", "small");
        type->setToolTip(tr("编辑输入类型"));
        connect(type, &QPushButton::clicked, this, [this, name] { editGlobal(name); });
        layout->addWidget(type, row, 1, Qt::AlignLeft);
        auto *value = new QLineEdit(globals.value(name), panel);
        value->setObjectName(QStringLiteral("globalValue_") + name);
        value->setPlaceholderText(tr("变量的值"));
        connect(value, &QLineEdit::textEdited, this, [this, name](const QString &text) {
            setGlobalValue(name, text);
        });
        if (!sources.isEmpty()) {
            auto *choices = value->addAction(Theme::icon(QStringLiteral("chevron-down"), QStringLiteral("mutedText"), 12),
                                             QLineEdit::TrailingPosition);
            choices->setObjectName(QStringLiteral("variableChoices_") + name);
            choices->setText(tr("选择候选值"));
            choices->setToolTip(tr("选择候选值"));
            connect(choices, &QAction::triggered, this, [this, name, value, sources] {
                showVariableChoices(value, sources, globalVariables(), m_files, [this, name, value](const QString &text) {
                    value->setText(text);
                    setGlobalValue(name, text);
                });
            });
        }
        layout->addWidget(value, row++, 2, 1, 2);
    }
    return panel;
}

void FlowDialog::editGlobal(const QString &existingName)
{
    const bool isNew = existingName.isEmpty();
    auto decl = isNew ? Automation::VariableDecl{} : globalDeclaration(existingName);
    QDialog dialog(this);
    dialog.setWindowTitle(isNew ? tr("新建全局变量") : tr("编辑输入类型"));
    auto *form = new QFormLayout(&dialog);
    auto *name = new QLineEdit(existingName, &dialog);
    name->setObjectName(QStringLiteral("globalName"));
    name->setReadOnly(!isNew);
    auto *type = new QComboBox(&dialog);
    type->setObjectName(QStringLiteral("globalInputType"));
    type->addItem(tr("纯文本"), QString());
    type->addItem(tr("文件区的文件夹"), QStringLiteral("fileFolders"));
    type->addItem(tr("全部校验模型"), QStringLiteral("checksumModels"));
    const bool custom = !decl.choicesScript.isEmpty() || !decl.choices.isEmpty();
    const QString initialSource = custom ? QStringLiteral("custom") : decl.choicesFrom;
    if (custom)
        type->addItem(decl.choicesScript.isEmpty() ? tr("可选值") : tr("候选值表达式"), QStringLiteral("custom"));
    type->setCurrentIndex(type->findData(initialSource));
    auto *value = new QLineEdit(decl.value, &dialog);
    value->setObjectName(QStringLiteral("globalInitialValue"));
    form->addRow(tr("变量名"), name);
    form->addRow(tr("输入类型"), type);
    form->addRow(isNew ? tr("初始值（可选）") : tr("变量的值"), value);

    auto *choices = value->addAction(Theme::icon(QStringLiteral("chevron-down"), QStringLiteral("mutedText"), 12),
                                     QLineEdit::TrailingPosition);
    choices->setToolTip(tr("选择候选值"));
    choices->setVisible(!type->currentData().toString().isEmpty());
    connect(type, &QComboBox::currentIndexChanged, &dialog, [type, choices] {
        choices->setVisible(!type->currentData().toString().isEmpty());
    });
    connect(choices, &QAction::triggered, &dialog, [this, type, value, &decl] {
        Automation::VariableInput input;
        const auto source = type->currentData().toString();
        if (source == QLatin1String("custom")) {
            input.choices = decl.choices;
            input.choicesScript = decl.choicesScript;
        } else {
            input.choicesFrom = source;
        }
        showVariableChoices(value, {{{}, {}, input}}, globalVariables(), m_files,
                            [value](const QString &picked) { value->setText(picked); });
    });

    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setProperty("role", "hint");
    error->setProperty("error", true);
    error->hide();
    form->addRow(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto occupied = effectiveVariables();
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString key = name->text().trimmed();
        if (!Automation::isValidVariableName(key)) {
            error->setText(tr("变量名只能用字母、数字和下划线，且不能以数字开头"));
        } else if (isNew && occupied.contains(key)) {
            error->setText(tr("变量「%1」已声明").arg(key));
        } else {
            dialog.accept();
            return;
        }
        error->show();
        name->setFocus();
    });
    if (dialog.exec() != QDialog::Accepted)
        return;

    decl.name = name->text().trimmed();
    decl.value = value->text();
    const auto source = type->currentData().toString();
    if (source != initialSource) {
        decl.choicesFrom = source;
        decl.choices.clear();
        decl.choicesScript.clear();
        decl.allowCustom = false;
    }
    const auto current = std::find_if(m_flow.variables.begin(), m_flow.variables.end(), [&](const auto &item) {
        return item.name == decl.name;
    });
    if (current == m_flow.variables.end())
        m_flow.variables.append(decl);
    else
        *current = decl;
    m_error->hide();
    rebuild();
}

QWidget *FlowDialog::createRunInputsPanel()
{
    auto *panel = new QFrame;
    panel->setProperty("role", "staticCard");
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(10, 8, 8, 8);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout;
    auto *title = new QLabel(tr("运行参数"), panel);
    title->setProperty("role", "sectionTitle");
    auto *add = new QPushButton(tr("＋ 运行参数"), panel);
    add->setObjectName(QStringLiteral("addRunInputButton"));
    add->setProperty("size", "small");
    add->setToolTip(tr("运行前填写，所选值保存到同名全局变量"));
    connect(add, &QPushButton::clicked, this, &FlowDialog::addRunInput);
    header->addWidget(title);
    header->addStretch();
    header->addWidget(add);
    layout->addLayout(header);
    if (!m_flow.runInputs)
        return panel;
    for (auto it = m_flow.runInputs->constBegin(); it != m_flow.runInputs->constEnd(); ++it) {
        const QString name = it.key();
        const auto &input = it.value();
        auto *row = new QHBoxLayout;
        auto *label = new QLabel(name, panel);
        label->setTextFormat(Qt::PlainText);
        row->addWidget(label);
        auto *prompt = new QLabel(input.label, panel);
        prompt->setTextFormat(Qt::PlainText);
        prompt->setProperty("role", "commandContent");
        row->addWidget(prompt, 1);
        auto *edit = cardButton(QStringLiteral("settings"), 13, tr("编辑运行参数"), panel);
        edit->setObjectName(QStringLiteral("editRunInput_") + name);
        connect(edit, &QToolButton::clicked, this, [this, name] { editRunInput(name); });
        auto *remove = cardButton(QStringLiteral("close"), 11, tr("删除"), panel, QStringLiteral("danger"));
        remove->setObjectName(QStringLiteral("removeRunInput_") + name);
        connect(remove, &QToolButton::clicked, this, [this, name] {
            m_flow.runInputs->remove(name);
            rebuild();
        });
        row->addWidget(edit);
        row->addWidget(remove);
        layout->addLayout(row);
    }
    return panel;
}

void FlowDialog::setGlobalValue(const QString &name, const QString &value)
{
    auto it = std::find_if(m_flow.variables.begin(), m_flow.variables.end(), [&](const auto &decl) {
        return decl.name == name;
    });
    if (it != m_flow.variables.end()) {
        it->value = value;
    } else {
        auto decl = globalDeclaration(name);
        decl.value = value;
        m_flow.variables.append(decl);
    }
    emit globalValueChanged();
}

Automation::VariableDecl FlowDialog::globalDeclaration(const QString &name) const
{
    for (const auto &decl : std::as_const(m_flow.variables)) {
        if (decl.name == name)
            return decl;
    }
    const auto input = m_store ? m_store->variableInputSettings(name) : Automation::VariableInput{};
    return {name, m_variables.value(name), !m_flow.runInputs && input.ask,
            m_flow.runInputs ? QString() : input.label, input.choices, input.choicesFrom,
            input.choicesScript, input.allowCustom};
}

void FlowDialog::editRunInput(const QString &name)
{
    auto input = m_flow.runInputs->value(name);
    if (VariablePrompt::edit(this, name, input, globalVariables())) {
        m_flow.runInputs->insert(name, input);
        rebuild();
    }
}

void FlowDialog::addRunInput()
{
    const auto globals = globalVariables();
    QStringList names = globals.keys();
    for (const QString &name : m_flow.paramNames())
        names.removeAll(name);
    for (const QString &name : m_flow.localNames())
        names.removeAll(name);
    if (m_flow.runInputs) {
        for (const QString &name : m_flow.runInputs->keys())
            names.removeAll(name);
    }
    if (names.isEmpty()) {
        m_error->setText(tr("没有可添加的全局变量。可在上方点击「＋ 全局变量」新建。"));
        m_error->show();
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getItem(this, tr("添加运行参数"), tr("全局变量"), names, 0, false, &ok);
    if (!ok)
        return;
    auto input = m_store ? m_store->variableInputSettings(name) : Automation::VariableInput{};
    const auto decl = globalDeclaration(name);
    input.choices = decl.choices;
    input.choicesFrom = decl.choicesFrom;
    input.choicesScript = decl.choicesScript;
    input.allowCustom = decl.allowCustom;
    if (VariablePrompt::edit(this, name, input, globals)) {
        if (!m_flow.runInputs)
            m_flow.runInputs.emplace();
        m_flow.runInputs->insert(name, input);
        m_error->hide();
        rebuild();
    }
}

void FlowDialog::addParam()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("添加流程参数"),
                                               tr("参数名（字母或下划线开头，如 CMD、TARGET）："),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!Automation::isValidVariableName(name)) {
        m_error->setText(tr("参数名「%1」格式不正确：只能使用字母、数字和下划线，且不能以数字开头").arg(name));
        m_error->show();
        return;
    }
    if (m_flow.paramNames().contains(name) || m_flow.localNames().contains(name)
        || (!m_variables.contains(name) && globalVariables().contains(name))
        || (m_flow.runInputs && m_flow.runInputs->contains(name))) {
        m_error->setText(tr("变量「%1」已声明").arg(name));
        m_error->show();
        return;
    }
    m_error->hide();
    m_flow.params.append({name, QString()});
    rebuild();
}

void FlowDialog::addLocal()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("添加局部变量"),
                                               tr("变量名（字母或下划线开头，如 CRC、FAIL_COUNT）："),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!Automation::isValidVariableName(name)) {
        m_error->setText(tr("变量名「%1」格式不正确：只能使用字母、数字和下划线，且不能以数字开头").arg(name));
        m_error->show();
        return;
    }
    if (m_flow.paramNames().contains(name) || m_flow.localNames().contains(name)
        || (!m_variables.contains(name) && globalVariables().contains(name))
        || (m_flow.runInputs && m_flow.runInputs->contains(name))) {
        m_error->setText(tr("变量「%1」已声明").arg(name));
        m_error->show();
        return;
    }
    m_error->hide();
    m_flow.locals.append({name, QString()});
    rebuild();
}

void FlowDialog::switchToCode()
{
    if (m_pages->currentIndex() == 1) {
        m_codeTab->setChecked(true);
        m_visualTab->setChecked(false);
        return;
    }
    m_flow.name = m_name->text().trimmed().isEmpty() ? m_flow.id : m_name->text().trimmed();
    m_codeEditor->setPlainText(Automation::FlowCode::format(m_flow));
    m_checkTimer->stop();  // 刚排版出来的代码不用再查
    m_codeEditor->setErrorLine(0);
    m_error->hide();
    m_pages->setCurrentIndex(1);
    m_visualTab->setChecked(false);
    m_codeTab->setChecked(true);
}

bool FlowDialog::checkCode(Flow *parsed)
{
    Flow result;
    QString err;
    int errLine = 0;
    bool ok = Automation::FlowCode::parse(m_codeEditor->toPlainText(), &result, &err, &errLine);
    if (ok && result.id != m_flow.id) {
        if (m_idLocked) {
            ok = false;
            errLine = 1;
            err = tr("流程编号须保持为「%1」（规则和子流程按编号引用它）").arg(m_flow.id);
        } else {
            for (const Flow &other : std::as_const(m_allFlows)) {
                if (other.id == result.id) {
                    ok = false;
                    errLine = 1;
                    err = tr("流程编号「%1」已被流程「%2」使用，请换一个编号").arg(result.id, other.name);
                    break;
                }
            }
        }
    }
    m_codeEditor->setErrorLine(ok ? 0 : errLine);
    m_error->setText(err);
    m_error->setVisible(!ok);
    if (ok && parsed)
        *parsed = std::move(result);
    return ok;
}

bool FlowDialog::syncFromCode()
{
    m_checkTimer->stop();
    Flow parsed;
    if (!checkCode(&parsed))
        return false;
    m_flow = std::move(parsed);
    m_name->setText(m_flow.name);
    m_idLabel->setText(tr("编号 %1").arg(m_flow.id));
    rebuild();
    return true;
}

void FlowDialog::switchToVisual()
{
    if (m_pages->currentIndex() == 0) {
        m_visualTab->setChecked(true);
        m_codeTab->setChecked(false);
        return;
    }
    if (!syncFromCode()) {
        m_codeTab->setChecked(true);
        m_visualTab->setChecked(false);
        return;
    }
    m_pages->setCurrentIndex(0);
    m_visualTab->setChecked(true);
    m_codeTab->setChecked(false);
}

void FlowDialog::formatCode()
{
    if (syncFromCode())
        m_codeEditor->setPlainText(Automation::FlowCode::format(m_flow));
}

Automation::Variables FlowDialog::globalVariables() const
{
    Automation::Variables vars = m_variables;
    for (const Automation::VariableDecl &decl : m_flow.variables)
        vars.insert(decl.name, decl.value);
    return vars;
}

Automation::Variables FlowDialog::effectiveVariables() const
{
    auto vars = globalVariables();
    for (const auto &[pName, def] : m_flow.params)
        vars.insert(pName, def.isEmpty() ? tr("参数") : def);
    for (const auto &[lName, init] : m_flow.locals)
        vars.insert(lName, init.isEmpty() ? tr("局部变量") : init);
    return vars;
}

void FlowDialog::addStepList(std::vector<Step> *steps, const QString &numberPrefix, QVBoxLayout *layout)
{
    for (int i = 0; i < int(steps->size()); ++i) {
        const QString number = numberPrefix + QString::number(i + 1);
        layout->addWidget(createStepCard(steps, i, number));

        Step &step = (*steps)[i];
        if (step.type == Step::Type::Repeat) {
            // 循环：下面缩进放循环里的步骤 + 添加按钮
            auto *body = new QWidget;
            auto *bodyLayout = new QVBoxLayout(body);
            bodyLayout->setContentsMargins(kBranchIndent, 0, 0, 4);
            bodyLayout->setSpacing(6);
            bodyLayout->addWidget(branchTitle(tr("循环体")));
            addStepList(&step.repeatSteps, number + QStringLiteral("."), bodyLayout);
            bodyLayout->addWidget(createAddButton(&step.repeatSteps), 0, Qt::AlignLeft);
            layout->addWidget(body);
            continue;
        }
        if (step.type != Step::Type::If)
            continue;
        // 判断：下面缩进放两个分支，各自一串步骤 + 添加按钮
        auto *branches = new QWidget;
        auto *branchLayout = new QVBoxLayout(branches);
        branchLayout->setContentsMargins(kBranchIndent, 0, 0, 4);
        branchLayout->setSpacing(6);
        branchLayout->addWidget(branchTitle(tr("满足时")));
        addStepList(&step.thenSteps, number + QStringLiteral("."), branchLayout);
        branchLayout->addWidget(createAddButton(&step.thenSteps), 0, Qt::AlignLeft);
        branchLayout->addWidget(branchTitle(tr("不满足时")));
        addStepList(&step.elseSteps, number + QStringLiteral("."), branchLayout);
        branchLayout->addWidget(createAddButton(&step.elseSteps), 0, Qt::AlignLeft);
        layout->addWidget(branches);
    }
    if (numberPrefix.isEmpty())
        layout->addWidget(createAddButton(steps), 0, Qt::AlignLeft);  // 分支的添加按钮上面已经放了
}

// 一张卡片：编号、类型、内容，右边 ↑ ↓ ⚙ ✕。
// lambda 里记的是"哪一串步骤(指针) + 第几个"，点按钮时按它找到这一步；
// 改完马上 rebuild，所以这些指针只会在卡片还有效的时候用到
QWidget *FlowDialog::createStepCard(std::vector<Step> *steps, int index, const QString &number)
{
    const Step &step = (*steps)[index];

    auto *card = new QFrame;
    card->setProperty("role", "commandRow");
    RevealHover::attach(card);

    auto *numberLabel = new QLabel(number, card);
    numberLabel->setProperty("role", "commandContent");
    numberLabel->setMinimumWidth(28);
    auto *type = new QLabel(Automation::stepTypeTitle(step.type), card);
    type->setProperty("role", "commandTag");
    type->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    QString text = Automation::describeStep(step, m_commands, &m_allFlows, m_files);
    if (!step.id.isEmpty())
        text = QStringLiteral("%1 · %2").arg(step.id, text);
    // 说明里的 ${变量} 显示成强调色的变量名加现在的值(富文本)，不用看一串 ${...}
    auto *content = new QLabel(variablesRichText(text, effectiveVariables()), card);
    connect(this, &FlowDialog::globalValueChanged, content, [this, text, content] {
        content->setText(variablesRichText(text, effectiveVariables()));
    });
    content->setTextFormat(Qt::RichText);
    // 太长就换行显示，卡片跟着变高；水平方向设成 Ignored，长文字不会把窗口撑宽。
    // 换行的 QLabel 按"给多宽就算出要多高"(heightForWidth)排版，网格布局会照这个高度给它留地方
    content->setWordWrap(true);
    content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *up = cardButton(QStringLiteral("arrow-up"), 13, tr("上移"), card);
    auto *down = cardButton(QStringLiteral("arrow-down"), 13, tr("下移"), card);
    auto *edit = cardButton(QStringLiteral("settings"), 13, tr("修改"), card);
    auto *remove = cardButton(QStringLiteral("close"), 11, tr("删除"), card, QStringLiteral("danger"));
    remove->setObjectName(QStringLiteral("closeButton"));
    up->setEnabled(index > 0);
    down->setEnabled(index + 1 < int(steps->size()));

    connect(up, &QToolButton::clicked, this, [this, steps, index] {
        std::swap((*steps)[index], (*steps)[index - 1]);
        rebuild();
    });
    connect(down, &QToolButton::clicked, this, [this, steps, index] {
        std::swap((*steps)[index], (*steps)[index + 1]);
        rebuild();
    });
    connect(edit, &QToolButton::clicked, this, [this, steps, index] {
        if (editStep((*steps)[index]))
            rebuild();
    });
    connect(remove, &QToolButton::clicked, this, [this, steps, index] {
        steps->erase(steps->begin() + index);  // 判断步骤连同两个分支一起删
        rebuild();
    });

    auto *grid = new QGridLayout(card);
    grid->setContentsMargins(10, 6, 6, 6);
    grid->setHorizontalSpacing(8);
    grid->addWidget(numberLabel, 0, 0);
    grid->addWidget(type, 0, 1, Qt::AlignVCenter);
    grid->addWidget(content, 0, 2);
    grid->setColumnStretch(2, 1);
    grid->addWidget(up, 0, 3);
    grid->addWidget(down, 0, 4);
    grid->addWidget(edit, 0, 5);
    grid->addWidget(remove, 0, 6);
    return card;
}

// 「＋ 添加步骤」，点开是步骤类型的菜单
QWidget *FlowDialog::createAddButton(std::vector<Step> *steps)
{
    auto *button = new QPushButton(tr("＋ 添加步骤"));
    button->setProperty("size", "small");
    auto *menu = new QMenu(button);
    const std::pair<Step::Type, QString> types[] = {
        {Step::Type::Send, tr("发送 —— 发一条命令")},
        {Step::Type::ChannelSend, tr("通道发送 —— 启动、停止或发送一次当前值")},
        {Step::Type::Wait, tr("等待 —— 等设备回一行满足条件的数据，或者一串字节(二进制应答)")},
        {Step::Type::Modbus, tr("Modbus 读写 —— 读写寄存器或线圈，等应答确认，读到的值存入变量")},
        {Step::Type::Delay, tr("延时")},
        {Step::Type::If, tr("条件判断 —— 按等到的那一行、变量或表达式分两路")},
        {Step::Type::Repeat, tr("循环 —— 里面的步骤执行几遍，或者按条件循环")},
        {Step::Type::Break, tr("跳出循环 —— 立即结束当前循环")},
        {Step::Type::Continue, tr("继续循环 —— 跳过本次循环剩余步骤，进入下一轮")},
        {Step::Type::Goto, tr("跳转 —— 跳到流程里的某一步")},
        {Step::Type::Set, tr("变量赋值 —— 运行中给变量赋值，后面用 ${名字} 取")},
        {Step::Type::Transfer, tr("文件传输 —— XMODEM / YMODEM / 原样发送文件区里的文件")},
        {Step::Type::Checksum, tr("计算校验 —— 计算文件或数据的 CRC，存入变量并可核对期望值")},
        {Step::Type::File, tr("文件操作 —— 标签、移动、改名、收藏、导入、上传、同步文件区中的文件")},
        {Step::Type::Call, tr("调用子流程 —— 执行另一个流程，支持传参与接收返回值")},
        {Step::Type::Log, tr("日志 —— 在终端写一句话")},
        {Step::Type::Sound, tr("提示音 —— 播放声音，例如在流程完成时提醒")},
        {Step::Type::Notify, tr("弹窗提示 —— 弹一个提示框，可以等你点「继续」")},
        {Step::Type::Record, tr("写入表格 —— 往 CSV 追加一行(序列号、读到的值、结果)")},
        {Step::Type::Run, tr("执行程序 —— 调用电脑上的程序或脚本，并等待其运行结束")},
        {Step::Type::Http, tr("HTTP 请求 —— 把结果传给服务器(MES)，或者取参数")},
        {Step::Type::Script, tr("执行脚本 —— 写一段 JavaScript 处理复杂的判断、解析")},
        {Step::Type::Return, tr("返回 —— 结束这个流程，成功或失败")},
    };
    for (const auto &[type, text] : types) {  // 结构化绑定(C++17)：把 pair 的两个成员直接拆成两个变量
        connect(menu->addAction(text), &QAction::triggered, this, [this, steps, type = type] { addStep(steps, type); });
    }
    button->setMenu(menu);
    return button;
}

void FlowDialog::addStep(std::vector<Step> *steps, Step::Type type)
{
    // 新步骤的默认值：尽量填成"直接能用"的样子
    Step step;
    step.type = type;
    switch (type) {
    case Step::Type::Wait:
        step.condition.op = Automation::Condition::Op::Contains;
        break;
    case Step::Type::Delay:
        step.ms = 500;
        break;
    case Step::Type::Run:
        step.timeoutMs = 60000;
        break;
    case Step::Type::Script:
        step.code = QStringLiteral("log(line);");
        break;
    case Step::Type::Http:
        step.timeoutMs = 10000;
        break;
    case Step::Type::Modbus:
        step.timeoutMs = Step::kDefaultModbusTimeoutMs;
        step.modbusRequest = QStringLiteral("R03 40001");
        step.saveAs = QStringLiteral("VALUE");
        break;
    case Step::Type::Record:
        step.file = QStringLiteral("测试记录.csv");
        step.columns = {{tr("结果"), tr("通过")}};
        break;
    case Step::Type::Repeat:
        step.times = 3;
        break;
    case Step::Type::Transfer:
        if (m_files && m_files->count() > 0)
            step.file = m_files->at(0).id;
        break;
    case Step::Type::File:
        // 最常见的用法：在「遍历文件夹」循环里，把旧的校验码标签换成刚算出的
        step.file = QStringLiteral("${F}");
        step.tagRemovePrefix = QStringLiteral("CRC:");
        step.tagsAdd = {QStringLiteral("CRC:${CRC}")};
        break;
    case Step::Type::Checksum:
        // 文件区有文件就默认算第一个，否则默认直接输入十六进制字节
        if (m_files && m_files->count() > 0) {
            step.file = m_files->at(0).name;
            step.fileBy = FileStore::Match::Name;
        } else {
            step.checksumSource = Step::ChecksumSource::Hex;
        }
        step.saveAs = QStringLiteral("CRC");
        break;
    case Step::Type::Call:
        for (const Flow &flow : std::as_const(m_allFlows)) {
            if (flow.id != m_flow.id) {
                step.flow = flow.id;
                break;
            }
        }
        break;
    default:
        break;
    }
    if (!editStep(step))
        return;
    steps->push_back(step);
    rebuild();
}

bool FlowDialog::editStep(Step &step)
{
    // 跳转能选的目标：流程里所有起了备注名的步骤；能插入的变量还要加上运行中赋值的
    QStringList ids;
    std::function<void(const std::vector<Step> &)> collect = [&](const std::vector<Step> &steps) {
        for (const Step &item : steps) {
            if (!item.id.isEmpty() && !ids.contains(item.id))
                ids.append(item.id);
            collect(item.thenSteps);
            collect(item.elseSteps);
            collect(item.repeatSteps);
        }
    };
    collect(m_flow.steps);
    collect(m_flow.cleanup);  // 收尾里只能跳到收尾里的步骤，跳错了保存时会提示
    StepDialog dialog(step, m_allFlows, m_flow.id, m_commands, m_files, effectiveVariables(), this, ids,
                      Automation::runtimeVariableNames(m_flow));
    if (dialog.exec() != QDialog::Accepted)
        return false;
    step = dialog.step();
    return true;
}

void FlowDialog::save()
{
    if (m_pages->currentIndex() == 1) {
        if (!syncFromCode())
            return;
    }
    else {
        m_flow.name = m_name->text().trimmed().isEmpty() ? m_flow.id : m_name->text().trimmed();
    }
    const QStringList problems = m_apply(m_flow);
    if (problems.isEmpty()) {
        accept();
        return;
    }
    m_error->setText(problems.join('\n'));
    m_error->show();
}
