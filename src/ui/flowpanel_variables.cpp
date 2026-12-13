// 自动化面板的「变量」部分：变量卡片、新建、修改值、⚙ 里的运行前询问 / 可选值 / 范围、删除
#include "ui/flowpanel.h"
#include "ui/revealhover.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTableWidget>
#include <QHeaderView>
#include <QToolButton>

#include <utility>

#include "automation/automationstore.h"
#include "automation/variables.h"
#include "data/filestore.h"
#include "ui/folderchooser.h"
#include "ui/elidedlabel.h"
#include "ui/theme.h"
#include "ui/variablecompleter.h"
#include "ui/variableprompt.h"

// 一行：
//   FLASH_TARGET · 保留   [7583              ]  ⚙ ✕
// 变量就是一个名字一个值。保留值、运行前询问、可选值、范围在 ⚙ 里设；有可选值的是下拉框。
// 打字时提示文件区里的标签和文件名(固件按 CRC 打标签，变量写 CRC，「传输文件」写 ${变量})，但变量不分「文件类型」：
// 按标签还是按文件名找文件是「传输文件」步骤自己的设置
QWidget *FlowPanel::createVariableRow(const QString &name, const QString &value)
{
    auto *row = new QFrame;
    row->setProperty("role", "commandRow");
    RevealHover::attach(row);

    // 变量名没有空格(FLASH_TARGET_CRC)，折行折不开：放不下时末尾变「…」，不把整个列表撑宽
    auto *label = new ElidedLabel(name, row);
    label->setProperty("role", "commandName");
    const Automation::VariableInput input = m_store->variableInput(name);
    QStringList marks;
    if (m_store->isKept(name))
        marks.append(tr("共享"));  // 控件绑定了它(或者老配置开了保留值)：控件和流程改的值都记住
    if (input.ask)
        marks.append(tr("运行前询问"));
    if (!marks.isEmpty())
        label->setFullText(QStringLiteral("%1 · %2").arg(name, marks.join(QStringLiteral(" · "))));
    label->setToolTip(input.label.isEmpty() ? tr("流程里写 ${%1}").arg(name) : tr("%1\n流程里写 ${%2}").arg(input.label, name));

    QWidget *valueWidget = nullptr;
    if (!input.choicesScript.isEmpty() || input.allowCustom) {
        auto *box = new VariablePrompt::ChoiceBox(row);
        box->setChoices(input, value);
        box->refreshChoices = [this, name, box] {
            box->setChoices(m_store->variableInput(name), m_store->variables().value(name));
        };
        connect(box, &QComboBox::activated, this, [this, name, box] {
            setVariable(name, box->value(), m_store->isKept(name));
        });
        if (auto *edit = box->lineEdit()) {
            connect(edit, &QLineEdit::editingFinished, this, [this, name, box] {
                setVariable(name, box->value(), m_store->isKept(name));
            });
        }
        valueWidget = box;
    } else if (!input.choices.isEmpty() && input.choicesFrom == QLatin1String("fileFolders")) {
        // 文件夹：不要把所有层级平铺成一大串——点开先列一级文件夹，鼠标停在有子文件夹的那项上才展开
        auto *box = new FolderComboBox(row);
        box->setFolders(input.choices);
        box->addItem(value.isEmpty() ? tr("选择文件夹…") : value);
        box->setCurrentIndex(0);
        connect(box, &FolderComboBox::folderPicked, this, [this, name](const QString &path) {
            setVariable(name, path, m_store->isKept(name));
        });
        valueWidget = box;
    } else if (!input.choices.isEmpty()) {
        // 有可选值：只能从里面选
        auto *box = new QComboBox(row);
        box->addItems(input.choices);
        if (!value.isEmpty() && box->findText(value) < 0)
            box->insertItem(0, value);  // 当前值已不在可选值里(如文件夹改名了)：照实显示
        box->setCurrentIndex(qMax(0, box->findText(value)));
        connect(box, &QComboBox::activated, this, [this, name, box] { setVariable(name, box->currentText(), m_store->isKept(name)); });
        valueWidget = box;
    } else {
        auto *edit = new QLineEdit(value, row);
        edit->setPlaceholderText(tr("变量的值"));
        if (input.min || input.max) {
            QStringList range;
            if (input.min) range.append(tr("最小 %1").arg(*input.min));
            if (input.max) range.append(tr("最大 %1").arg(*input.max));
            edit->setPlaceholderText(range.join(QStringLiteral("，")));
            edit->setToolTip(tr("数字，%1").arg(range.join(QStringLiteral("，"))));
        }
        // 打字时提示文件区里的标签和文件名(区分「标签 / 文件」角标并提示对应文件 / 标签)
        VariableCompleter::attach(edit, {}, m_files, [this, name](const QString &picked) {
            setVariable(name, picked, m_store->isKept(name));
        });
        connect(edit, &QLineEdit::editingFinished, this, [this, name, edit] { setVariable(name, edit->text(), m_store->isKept(name)); });
        edit->setProperty("variableName", name);  // 保留的变量被流程改了：按名字找到这一格更新(见构造函数)
        valueWidget = edit;
    }
    // 值一般很短(数字、模式名)：值框窄一点，宽度留给变量名，名字不至于被挤成「…」
    valueWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    valueWidget->setMinimumWidth(64);
    valueWidget->setMaximumWidth(120);

    auto *settings = new QToolButton(row);
    settings->setObjectName(QStringLiteral("variableSettings"));
    settings->setAutoRaise(true);
    Theme::setButtonIcon(settings, QStringLiteral("settings"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
    settings->setToolTip(tr("运行前询问、可选值、数字范围"));
    connect(settings, &QToolButton::clicked, this, [this, name] { editVariableInput(name); });
    auto *remove = new QToolButton(row);
    remove->setObjectName(QStringLiteral("closeButton"));
    remove->setAutoRaise(true);
    Theme::setButtonIcon(remove, QStringLiteral("close"), QStringLiteral("mutedText"), 11, QStringLiteral("danger"));
    remove->setToolTip(tr("删除"));
    connect(remove, &QToolButton::clicked, this, [this, name] { removeVariable(name); });

    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(8, 5, 4, 5);
    layout->setSpacing(6);
    layout->addWidget(label, 1);
    layout->addWidget(valueWidget);
    layout->addWidget(settings);
    layout->addWidget(remove);
    return row;
}

void FlowPanel::newVariable()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("新建变量"),
                                               tr("变量名(字母、数字、下划线，例如 FLASH_TARGET)："),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!Automation::isValidVariableName(name)) {
        QMessageBox::warning(this, tr("未新建"), tr("变量名「%1」只能用字母、数字、下划线，不能以数字开头").arg(name));
        return;
    }
    if (m_store->variables().contains(name)) {
        QMessageBox::warning(this, tr("未新建"), tr("变量「%1」已存在").arg(name));
        return;
    }
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    variables.insert(name, QString());  // 初始值为空，可在该行直接填写
    applyVariables(variables, tr("未新建"));
}

void FlowPanel::setVariable(const QString &name, const QString &value, bool keep)
{
    if (m_settingVariable || (m_store->variables().value(name) == value && m_store->isKept(name) == keep))
        return;
    // QScopedValueRollback：这个函数结束时(不管从哪返回)把 m_settingVariable 改回原来的值，
    // 跟进临界区关中断、出来再开一个意思，不会忘了恢复
    const QScopedValueRollback guard(m_settingVariable, true);
    const auto input = m_store->variableInput(name, {{name, value}});
    if (!input.choicesScript.isEmpty()) {
        const QString problem = input.check(value);
        if (!problem.isEmpty()) {
            QMessageBox::warning(this, tr("未修改"), problem);
            rebuild();
            return;
        }
    }
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    // 从原来的写法改：运行前询问、可选值、范围这些设置留着
    QJsonObject object = variables.value(name).isObject() ? variables.value(name).toObject() : QJsonObject();
    object.insert("value", value);
    object.remove("static");
    object.remove("keep");
    if (keep)
        object.insert("static", true);
    if (object.size() == 1)
        variables.insert(name, value);  // 只有值：照简单写法
    else
        variables.insert(name, object);
    if (!applyVariables(variables, tr("未修改")))
        rebuild();  // 换不上：输入框里还是刚才打的字，按配置重新显示
}

void FlowPanel::editVariableInput(const QString &name)
{
    const Automation::VariableInput input = m_store->variableInput(name);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("变量「%1」").arg(name));
    auto *ask = new QCheckBox(tr("运行前询问"), &dialog);
    ask->setToolTip(tr("每次运行使用该变量的流程前弹窗填写（如序列号、批次、型号）"));
    ask->setChecked(input.ask);
    auto *label = new QLineEdit(input.label, &dialog);
    label->setPlaceholderText(tr("询问时显示的说明，例如「板子序列号」；留空则显示变量名"));
    const QString folderScript = QStringLiteral("return ctx.files.folders();");
    const QString checksumScript = QStringLiteral("return ctx.checksumModels();");
    // 把旧配置呈现为可编辑的代码，未修改时保留原来的存储格式。
    QString originalScript = input.choicesScript;
    if (input.choicesFrom == QLatin1String("fileFolders"))
        originalScript = folderScript;
    else if (input.choicesFrom == QLatin1String("checksumModels"))
        originalScript = checksumScript;
    else if (originalScript.isEmpty() && !input.choices.isEmpty())
        originalScript = QStringLiteral("return %1;").arg(QString::fromUtf8(
            QJsonDocument(QJsonArray::fromStringList(input.choices)).toJson(QJsonDocument::Compact)));
    auto *script = new QPlainTextEdit(originalScript, &dialog);
    script->setObjectName(QStringLiteral("variableChoicesScript"));
    script->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    script->setMinimumSize(300, 100);
    script->setPlaceholderText(QStringLiteral("return [\"A\", \"B\"];"));
    auto *scriptHint = new QLabel(tr("留空可直接填写变量值。也可用 JavaScript 返回数组，支持 {label, value}、"
                                    "ctx.var(\"变量名\")、ctx.files.folders() 和 ctx.checksumModels()。"), &dialog);
    scriptHint->setWordWrap(true);
    scriptHint->setProperty("role", "note");
    auto *allowCustom = new QCheckBox(tr("允许手动输入"), &dialog);
    allowCustom->setChecked(input.allowCustom);
    auto *preview = new QPushButton(tr("预览候选值"), &dialog);
    preview->setAutoDefault(false);
    auto *previewList = new QTableWidget(0, 2, &dialog);
    previewList->setHorizontalHeaderLabels({tr("显示名称"), tr("实际值")});
    previewList->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    previewList->verticalHeader()->hide();
    previewList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewList->setMinimumHeight(110);
    previewList->hide();
    auto *previewMessage = new QLabel(&dialog);
    previewMessage->setWordWrap(true);
    previewMessage->hide();
    auto *minimum = new QLineEdit(input.min ? QString::number(*input.min, 'g', 15) : QString(), &dialog);
    minimum->setPlaceholderText(tr("不限"));
    auto *maximum = new QLineEdit(input.max ? QString::number(*input.max, 'g', 15) : QString(), &dialog);
    maximum->setPlaceholderText(tr("不限"));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(ask);
    form->addRow(tr("提示文字"), label);
    form->addRow(tr("可选值"), script);
    form->addRow(scriptHint);
    form->addRow(allowCustom, preview);
    form->addRow(previewMessage);
    form->addRow(previewList);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(buttons);
    const auto scriptText = [script] { return script->toPlainText().trimmed(); };
    const auto choiceSettings = [&](const QString &text) {
        Automation::VariableInput candidate;
        if (text == folderScript) {
            candidate.choicesFrom = QStringLiteral("fileFolders");
        } else if (text == checksumScript) {
            candidate.choicesFrom = QStringLiteral("checksumModels");
        } else if (text.startsWith(QLatin1String("return ")) && text.endsWith(QLatin1Char(';'))) {
            const auto array = QJsonDocument::fromJson(text.mid(7, text.size() - 8).toUtf8()).array();
            for (const QJsonValue &value : array) {
                if (!value.isString() || value.toString().isEmpty()) {
                    candidate.choices.clear();
                    break;
                }
                if (!candidate.choices.contains(value.toString()))
                    candidate.choices.append(value.toString());
            }
            if (candidate.choices.isEmpty())
                candidate.choicesScript = text;
        } else {
            candidate.choicesScript = text;
        }
        return candidate;
    };
    const auto updateFields = [&] {
        const bool hasChoices = !scriptText().isEmpty();
        allowCustom->setEnabled(hasChoices);
        preview->setEnabled(hasChoices);
        form->setRowVisible(minimum, !hasChoices);
        form->setRowVisible(maximum, !hasChoices);
        previewList->hide();
        previewMessage->hide();
    };
    connect(script, &QPlainTextEdit::textChanged, &dialog, updateFields);
    updateFields();
    const auto resolve = [&] {
        if (scriptText() == originalScript && input.choicesScript.isEmpty())
            return m_store->variableInput(name);
        return Automation::resolveVariableChoices(choiceSettings(scriptText()), m_store->variables());
    };
    const auto showPreview = [&](const Automation::VariableInput &candidate) {
        previewMessage->setText(candidate.choiceError.isEmpty()
                                    ? tr("当前有 %n 个候选值", nullptr, candidate.choices.size())
                                    : candidate.choiceError);
        previewMessage->show();
        previewList->setRowCount(candidate.choices.size());
        for (qsizetype i = 0; i < candidate.choices.size(); ++i) {
            const QString &value = candidate.choices.at(i);
            previewList->setItem(i, 0, new QTableWidgetItem(candidate.choiceLabels.value(value, value)));
            previewList->setItem(i, 1, new QTableWidgetItem(value));
        }
        previewList->setVisible(!candidate.choices.isEmpty());
    };
    connect(preview, &QPushButton::clicked, &dialog, [&] { showPreview(resolve()); });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!scriptText().isEmpty() && (scriptText() != originalScript || !input.choicesScript.isEmpty())) {
            const auto candidate = resolve();
            if (!candidate.choiceError.isEmpty()) {
                showPreview(candidate);
                return;
            }
        }
        dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted)
        return;

    QJsonObject variables = m_store->toJson().value("variables").toObject();
    QJsonObject object = variables.value(name).isObject() ? variables.value(name).toObject()
                                                          : QJsonObject{{"value", variables.value(name)}};
    for (const char *key : {"ask", "label", "allowCustom", "fileBy"})
        object.remove(QLatin1String(key));  // 保留("static")不在这里改：控件绑定了就保留
    if (ask->isChecked())
        object.insert("ask", true);
    if (!label->text().trimmed().isEmpty())
        object.insert("label", label->text().trimmed());
    const QString editedScript = scriptText();
    if (editedScript != originalScript) {
        object.remove("choices");
        object.remove("choicesFrom");
        object.remove("choicesScript");
        if (!editedScript.isEmpty()) {
            const auto candidate = choiceSettings(editedScript);
            if (!candidate.choicesFrom.isEmpty())
                object.insert("choicesFrom", candidate.choicesFrom);
            else if (!candidate.choices.isEmpty())
                object.insert("choices", QJsonArray::fromStringList(candidate.choices));
            else
                object.insert("choicesScript", candidate.choicesScript);
            object.remove("min");
            object.remove("max");
        }
    }
    if (!editedScript.isEmpty() && allowCustom->isChecked())
        object.insert("allowCustom", true);
    // 范围：填了不是数字的，原样写成文字，读配置时会说清楚哪里不对
    for (const auto &[key, edit] : {std::pair{"min", minimum}, std::pair{"max", maximum}}) {
        const QString text = edit->text().trimmed();
        if (!editedScript.isEmpty())
            continue;
        object.remove(QLatin1String(key));
        if (text.isEmpty())
            continue;
        bool ok = false;
        const double number = text.toDouble(&ok);
        object.insert(QLatin1String(key), ok ? QJsonValue(number) : QJsonValue(text));
    }
    variables.insert(name, object);
    applyVariables(variables, tr("未修改"));
}

void FlowPanel::removeVariable(const QString &name)
{
    if (QMessageBox::question(this, tr("删除变量"), tr("删除变量「%1」？").arg(name)) != QMessageBox::Yes)
        return;
    QJsonObject variables = m_store->toJson().value("variables").toObject();
    variables.remove(name);
    applyVariables(variables, tr("未删除"));  // 还有流程在用的话会说是哪个
}

bool FlowPanel::applyVariables(const QJsonObject &variables, const QString &failTitle)
{
    QJsonObject json = m_store->toJson();
    json.insert("variables", variables);
    const QStringList errors = applyConfig(json);
    if (errors.isEmpty())
        return true;
    QMessageBox::warning(this, failTitle, errors.join('\n'));
    return false;
}
