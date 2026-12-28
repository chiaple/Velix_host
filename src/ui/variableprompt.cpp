#include "automation/choiceapi.h"
#include "ui/variableprompt.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QAbstractItemView>
#include <QMenu>
#include <QPainter>
#include <QTextCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

#include "automation/automationstore.h"
#include "ui/folderchooser.h"
#include "ui/theme.h"

namespace VariablePrompt {

ChoiceBox::ChoiceBox(QWidget *parent) : QComboBox(parent)
{
    setInsertPolicy(QComboBox::NoInsert);
    setPlaceholderText(QObject::tr("请选择…"));
}

QString ChoiceBox::value() const
{
    if (isEditable() && (currentIndex() < 0 || currentText() != itemText(currentIndex())))
        return currentText().trimmed();
    return currentData().toString();
}

void ChoiceBox::setChoices(const Automation::VariableInput &input, const QString &selected)
{
    setToolTip(input.choiceError);
    if (m_initialized && m_choices == input.choices && m_labels == input.choiceLabels
        && isEditable() == input.allowCustom && value() == selected)
        return;
    const QSignalBlocker blocker(this);
    m_initialized = true;
    m_choices = input.choices;
    m_labels = input.choiceLabels;
    setEditable(input.allowCustom);
    clear();
    for (const QString &choice : input.choices)
        addItem(input.choiceLabels.value(choice, choice), choice);
    const int index = findData(selected);
    setCurrentIndex(index);
    if (index < 0 && !selected.isEmpty()) {
        if (isEditable()) {
            setEditText(selected);
        } else {
            insertItem(0, selected, selected);
            setCurrentIndex(0);
        }
    }
}

void ChoiceBox::showPopup()
{
    if (refreshChoices)
        refreshChoices();
    QComboBox::showPopup();
}

namespace {

// 保留 QMenu 原生的子菜单、键盘操作和选中效果，右侧另绘等宽接口名。
class ChoiceMenu final : public QMenu
{
public:
    using QMenu::QMenu;

    void fitCodeColumn()
    {
        const QFontMetrics metrics(codeFont);
        int width = 0;
        for (auto *action : actions())
            width = qMax(width, metrics.horizontalAdvance(action->data().toString()));
        setMinimumWidth(sizeHint().width() + width + 16);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QMenu::paintEvent(event);
        QPainter painter(this);
        painter.setFont(codeFont);
        painter.setPen(Theme::color(QStringLiteral("mutedText")));
        for (auto *action : actions()) {
            const QRect row = actionGeometry(action);
            const int margin = action->menu() ? 28 : 12;
            painter.drawText(row.adjusted(0, 0, -margin, 0), Qt::AlignRight | Qt::AlignVCenter,
                             action->data().toString());
        }
    }

private:
    const QFont codeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
};

QString groupTitle(const QString &group)
{
    const QMap<QString, QString> titles{
        {"ctx", QObject::tr("变量与校验")},
        {"ctx.serial", QObject::tr("串口设备")},
        {"ctx.time", QObject::tr("时间")},
        {"ctx.system", QObject::tr("系统信息")},
        {"ctx.files", QObject::tr("文件系统")},
        {"ctx.channels", QObject::tr("数据通道")},
        {"ctx.connection", QObject::tr("连接状态")},
        {"ctx.modbus", QObject::tr("Modbus 点位")},
        {"ctx.commands", QObject::tr("快捷指令")},
        {"ctx.flows", QObject::tr("自动化流程")},
        {"ctx.profile", QObject::tr("当前方案")},
    };
    return titles.value(group, group.section('.', -1));
}

const QString kFolderScript = QStringLiteral("return ctx.files.folders();");
const QString kChecksumScript = QStringLiteral("return ctx.checksumModels();");

QString scriptForChoices(const Automation::VariableInput &input)
{
    if (input.choicesFrom == QLatin1String("fileFolders"))
        return kFolderScript;
    if (input.choicesFrom == QLatin1String("checksumModels"))
        return kChecksumScript;
    if (input.choicesScript.isEmpty() && !input.choices.isEmpty())
        return QStringLiteral("return %1;").arg(QString::fromUtf8(
            QJsonDocument(QJsonArray::fromStringList(input.choices)).toJson(QJsonDocument::Compact)));
    return input.choicesScript;
}

Automation::VariableInput settingsForScript(const QString &text)
{
    Automation::VariableInput input;
    if (text == kFolderScript) {
        input.choicesFrom = QStringLiteral("fileFolders");
    } else if (text == kChecksumScript) {
        input.choicesFrom = QStringLiteral("checksumModels");
    } else {
        if (text.startsWith(QLatin1String("return ")) && text.endsWith(QLatin1Char(';'))) {
            const auto array = QJsonDocument::fromJson(text.mid(7, text.size() - 8).toUtf8()).array();
            for (const QJsonValue &value : array) {
                if (!value.isString() || value.toString().isEmpty()) {
                    input.choices.clear();
                    break;
                }
                if (!input.choices.contains(value.toString()))
                    input.choices.append(value.toString());
            }
        }
        if (input.choices.isEmpty())
            input.choicesScript = text;
    }
    return input;
}

class ChoiceScriptEdit : public QPlainTextEdit
{
public:
    using QPlainTextEdit::QPlainTextEdit;
    QCompleter *completion = nullptr;

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        // QCompleter 先把按键转给编辑器，忽略确认键后才会选中补全项。
        if (completion && completion->popup()->isVisible()
            && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter
                || event->key() == Qt::Key_Tab || event->key() == Qt::Key_Escape)) {
            event->ignore();
            return;
        }
        QPlainTextEdit::keyPressEvent(event);
    }
};

class ChoiceEditor : public QWidget
{
public:
    ChoiceEditor(const Automation::VariableInput &input, const Automation::Variables &variables,
                 bool showManualEntry, QWidget *parent)
        : QWidget(parent), original(input), originalScript(scriptForChoices(input)), values(variables)
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        script = new ChoiceScriptEdit(originalScript, this);
        script->setObjectName(QStringLiteral("variableChoicesScript"));
        script->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        script->setMinimumSize(300, 100);
        script->setPlaceholderText(QStringLiteral("return [\"A\", \"B\"];"));
        auto *insert = new QPushButton(QObject::tr("插入接口"), this);
        insert->setAutoDefault(false);
        auto *menu = new ChoiceMenu(insert);
        insert->setMenu(menu);
        QStringList calls;
        menu->setToolTipsVisible(true);
        QMap<QString, ChoiceMenu *> groups;
        for (const auto &api : Automation::choiceApis()) {
            const QString call = api.call;
            const QString example = api.example;
            const QString path = call.section('(', 0, 0);
            const QString group = path.section('.', 0, -2);
            if (!groups.contains(group)) {
                auto *sub = new ChoiceMenu(groupTitle(group), menu);
                menu->addMenu(sub)->setData(group);
                sub->setToolTipsVisible(true);
                groups.insert(group, sub);
            }
            calls.append(call);
            const QString title = QObject::tr(api.title.toUtf8().constData());
            auto *action = groups.value(group)->addAction(title);
            action->setObjectName(call);
            action->setData(path.section('.', -1) + QStringLiteral("()"));
            const QString signature = path + '(' + api.parameters + ')';
            action->setToolTip(QStringLiteral("%1\n%2\n\n%3\n%4  %5\n\n%6\n%7")
                                   .arg(title, signature, QObject::tr(api.help.toUtf8().constData()),
                                        QObject::tr("返回类型"), QObject::tr(api.resultType.toUtf8().constData()),
                                        QObject::tr("示例"), example));
            connect(action, &QAction::triggered, this, [this, call, example] {
                if (text().isEmpty())
                    script->selectAll();
                script->insertPlainText(text().isEmpty() ? example : call);
                script->setFocus();
            });
        }
        menu->fitCodeColumn();
        for (auto *sub : std::as_const(groups))
            sub->fitCodeColumn();
        layout->addWidget(insert, 0, Qt::AlignRight);
        layout->addWidget(script);
        auto *hint = new QLabel(QObject::tr("留空可直接填写。表达式返回值数组或 {label, value} 对象数组。"), this);
        hint->setWordWrap(true);
        hint->setProperty("role", "note");
        layout->addWidget(hint);

        auto *completion = new QCompleter(calls, script);
        script->completion = completion;
        completion->setWidget(script);
        connect(completion, qOverload<const QString &>(&QCompleter::activated), this,
                [this, completion](const QString &call) {
            script->insertPlainText(call.mid(completion->completionPrefix().size()));
        });
        connect(script, &QPlainTextEdit::textChanged, this, [this, completion] {
            if (!script->hasFocus())
                return;
            QTextCursor cursor = script->textCursor();
            cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
            const QString line = cursor.selectedText();
            const auto start = line.lastIndexOf(QStringLiteral("ctx."));
            if (start < 0) {
                completion->popup()->hide();
                return;
            }
            completion->setCompletionPrefix(line.mid(start));
            if (completion->completionCount() > 0 && completion->currentCompletion() != line.mid(start)) {
                QRect area = script->cursorRect();
                area.setWidth(300);
                completion->complete(area);
                completion->popup()->setCurrentIndex(completion->completionModel()->index(0, 0));
            } else {
                completion->popup()->hide();
            }
        });
        auto *actions = new QHBoxLayout;
        allowCustom = new QCheckBox(QObject::tr("允许手动输入"), this);
        allowCustom->setChecked(input.allowCustom);
        allowCustom->setVisible(showManualEntry);
        auto *preview = new QPushButton(QObject::tr("预览候选值"), this);
        preview->setObjectName(QStringLiteral("previewVariableChoices"));
        preview->setAutoDefault(false);
        actions->addWidget(allowCustom);
        actions->addStretch();
        actions->addWidget(preview);
        layout->addLayout(actions);
        previewMessage = new QLabel(this);
        previewMessage->setWordWrap(true);
        layout->addWidget(previewMessage);
        previewList = new QTableWidget(0, 2, this);
        previewList->setObjectName(QStringLiteral("variableChoicePreviewList"));
        previewList->setHorizontalHeaderLabels({QObject::tr("显示名称"), QObject::tr("实际值")});
        previewList->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        previewList->verticalHeader()->hide();
        previewList->setEditTriggers(QAbstractItemView::NoEditTriggers);
        previewList->setMinimumHeight(110);
        layout->addWidget(previewList);

        const auto update = [this, preview] {
            allowCustom->setEnabled(hasChoices());
            preview->setEnabled(hasChoices());
            previewList->hide();
            previewMessage->hide();
        };
        connect(script, &QPlainTextEdit::textChanged, this, update);
        connect(preview, &QPushButton::clicked, this, [this] {
            showPreview(Automation::resolveVariableChoices(settings(), values));
        });
        update();
    }

    QString text() const { return script->toPlainText().trimmed(); }
    bool hasChoices() const { return !text().isEmpty(); }

    Automation::VariableInput settings() const
    {
        const QString current = text();
        auto input = current == originalScript ? original : settingsForScript(current);
        input.allowCustom = !current.isEmpty() && allowCustom->isChecked();
        return input;
    }

    bool validate(const Automation::VariableInput &input)
    {
        if (input.choicesScript.isEmpty() || text() == originalScript)
            return true;
        const auto resolved = Automation::resolveVariableChoices(input, values);
        if (resolved.choiceError.isEmpty())
            return true;
        showPreview(resolved);
        return false;
    }

    void showPreview(const Automation::VariableInput &input)
    {
        previewMessage->setText(input.choiceError.isEmpty()
                                    ? QObject::tr("当前有 %n 个候选值", nullptr, input.choices.size())
                                    : input.choiceError);
        previewMessage->show();
        previewList->setRowCount(input.choices.size());
        for (qsizetype i = 0; i < input.choices.size(); ++i) {
            const QString &value = input.choices.at(i);
            previewList->setItem(i, 0, new QTableWidgetItem(input.choiceLabels.value(value, value)));
            previewList->setItem(i, 1, new QTableWidgetItem(value));
        }
        previewList->setVisible(!input.choices.isEmpty());
    }

    ChoiceScriptEdit *script;

private:
    Automation::VariableInput original;
    QString originalScript;
    Automation::Variables values;
    QCheckBox *allowCustom;
    QLabel *previewMessage;
    QTableWidget *previewList;
};

} // namespace

bool edit(QWidget *parent, const QString &name, Automation::VariableInput &input,
          const Automation::Variables &variables)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("运行参数「%1」").arg(name));
    auto *label = new QLineEdit(input.label, &dialog);
    label->setPlaceholderText(QObject::tr("询问时显示的说明，例如「板子序列号」；留空则显示变量名"));
    auto *choices = new ChoiceEditor(input, variables, true, &dialog);
    auto *minimum = new QLineEdit(input.min ? QString::number(*input.min, 'g', 15) : QString(), &dialog);
    minimum->setPlaceholderText(QObject::tr("不限"));
    auto *maximum = new QLineEdit(input.max ? QString::number(*input.max, 'g', 15) : QString(), &dialog);
    maximum->setPlaceholderText(QObject::tr("不限"));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(QObject::tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QObject::tr("取消"));
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(QObject::tr("提示文字"), label);
    form->addRow(QObject::tr("可选值"), choices);
    form->addRow(QObject::tr("最小值"), minimum);
    form->addRow(QObject::tr("最大值"), maximum);
    form->addRow(buttons);
    const auto updateFields = [=] {
        form->setRowVisible(minimum, !choices->hasChoices());
        form->setRowVisible(maximum, !choices->hasChoices());
    };
    QObject::connect(choices->script, &QPlainTextEdit::textChanged, &dialog, updateFields);
    updateFields();
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        auto updated = choices->settings();
        updated.ask = true;
        updated.label = label->text().trimmed();

        QJsonObject settings = updated.settingsJson();
        if (!choices->hasChoices()) {
            for (const auto &[key, field] : {std::pair{"min", minimum}, std::pair{"max", maximum}}) {
                settings.remove(QLatin1String(key));
                const QString bound = field->text().trimmed();
                if (bound.isEmpty())
                    continue;
                bool ok = false;
                const double number = bound.toDouble(&ok);
                settings.insert(QLatin1String(key), ok ? QJsonValue(number) : QJsonValue(bound));
            }
        }
        const auto problems = Automation::VariableInput::readSettings(settings, updated);
        if (!problems.isEmpty()) {
            updated.choiceError = problems.join(QLatin1Char('\n'));
            choices->showPreview(updated);
            return;
        }
        if (!choices->validate(updated))
            return;
        input = updated;
        dialog.accept();
    });
    return dialog.exec() == QDialog::Accepted;
}

bool editDeclaration(QWidget *parent, Automation::VariableDecl &decl, const Automation::Variables &variables,
                     const Automation::Variables &occupied, const FileStore *files)
{
    const bool isNew = decl.name.isEmpty();
    QDialog dialog(parent);
    dialog.setWindowTitle(isNew ? QObject::tr("新建全局变量") : QObject::tr("编辑全局变量"));
    auto *name = new QLineEdit(decl.name, &dialog);
    name->setObjectName(QStringLiteral("globalName"));
    name->setReadOnly(!isNew);
    auto *value = new QLineEdit(decl.value, &dialog);
    value->setObjectName(QStringLiteral("globalInitialValue"));

    Automation::VariableInput input;
    input.choices = decl.choices;
    input.choicesFrom = decl.choicesFrom;
    input.choicesScript = decl.choicesScript;
    input.allowCustom = decl.allowCustom;
    auto *choices = new ChoiceEditor(input, variables, false, &dialog);
    auto *picker = value->addAction(Theme::icon(QStringLiteral("chevron-down"), QStringLiteral("mutedText"), 12),
                                    QLineEdit::TrailingPosition);
    picker->setToolTip(QObject::tr("选择候选值"));
    QObject::connect(picker, &QAction::triggered, &dialog, [=, &variables] {
        showVariableChoices(value, {{{}, {}, choices->settings()}}, variables, files,
                            [value](const QString &picked) { value->setText(picked); });
    });
    picker->setVisible(choices->hasChoices());
    QObject::connect(choices->script, &QPlainTextEdit::textChanged, &dialog, [choices, picker] {
        picker->setVisible(choices->hasChoices());
    });

    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setProperty("role", "hint");
    error->setProperty("error", true);
    error->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto *form = new QFormLayout(&dialog);
    form->addRow(QObject::tr("变量名"), name);
    form->addRow(isNew ? QObject::tr("初始值（可选）") : QObject::tr("变量的值"), value);
    auto *matchCase = new QCheckBox(QObject::tr("区分大小写"), &dialog);
    matchCase->setObjectName(QStringLiteral("globalCaseSensitive"));
    matchCase->setChecked(decl.caseSensitive);
    matchCase->setToolTip(QObject::tr("适用于文本条件、文件名和标签"));
    form->addRow(QString(), matchCase);
    form->addRow(QObject::tr("候选值表达式"), choices);
    form->addRow(error);
    form->addRow(buttons);

    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString key = name->text().trimmed();
        if (!Automation::isValidVariableName(key)) {
            error->setText(QObject::tr("变量名只能用字母、数字和下划线，且不能以数字开头"));
        } else if (isNew && occupied.contains(key)) {
            error->setText(QObject::tr("变量「%1」已声明").arg(key));
        } else {
            error->hide();
            const auto updated = choices->settings();
            if (!choices->validate(updated))
                return;
            decl.name = key;
            decl.value = value->text();
            decl.caseSensitive = matchCase->isChecked();
            decl.choices = updated.choices;
            decl.choicesFrom = updated.choicesFrom;
            decl.choicesScript = updated.choicesScript;
            decl.allowCustom = updated.allowCustom;
            dialog.accept();
            return;
        }
        error->show();
        name->setFocus();
    });
    return dialog.exec() == QDialog::Accepted;
}

bool ask(QWidget *parent, Automation::AutomationStore *store, const QString &flowName, const QStringList &names,
         const QString &flowId)
{
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("variablePrompt"));
    dialog.setWindowTitle(QObject::tr("运行「%1」").arg(flowName));
    auto *form = new QFormLayout(&dialog);
    auto *note = new QLabel(QObject::tr("运行前请填写以下参数："), &dialog);
    note->setProperty("role", "note");
    form->addRow(note);

    QMap<QString, std::function<QString()>> readers;  // 变量名 → 取现在填的值
    QMap<QString, ChoiceBox *> choiceBoxes;
    bool dynamicChoices = false;
    QWidget *first = nullptr;
    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hintError");
    error->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton *run = buttons->button(QDialogButtonBox::Ok);
    run->setText(QObject::tr("运行"));
    run->setProperty("role", "primary");
    Theme::repolish(run);
    buttons->button(QDialogButtonBox::Cancel)->setText(QObject::tr("取消"));

    // 每改一个字查一遍：哪一项不对写在下面，「运行」灰掉
    auto enteredValues = [&] {
        Automation::Variables values;
        for (auto it = readers.cbegin(); it != readers.cend(); ++it)
            values.insert(it.key(), it.value()());
        return values;
    };
    auto refresh = [&] {
        const auto values = enteredValues();
        QString problem;
        for (auto it = values.cbegin(); it != values.cend(); ++it) {
            const Automation::VariableInput input = store->flowVariableInput(flowId, it.key(), values);
            if (auto *box = choiceBoxes.value(it.key()))
                box->setChoices(input, it.value());
            const QString why = input.check(it.value());
            if (!why.isEmpty() && problem.isEmpty())
                problem = QObject::tr("%1：%2").arg(input.label.isEmpty() ? it.key() : input.label, why);
        }
        error->setText(problem);
        error->setVisible(!problem.isEmpty());
        run->setEnabled(problem.isEmpty());
    };
    QTimer refreshTimer;
    refreshTimer.setSingleShot(true);
    refreshTimer.setInterval(120);
    QObject::connect(&refreshTimer, &QTimer::timeout, &dialog, refresh);
    auto scheduleRefresh = [&] {
        if (dynamicChoices)
            refreshTimer.start();
        else
            refresh();
    };

    for (const QString &name : names) {
        const Automation::VariableInput input = store->flowVariableInput(flowId, name);
        const QString value = store->variables().value(name);
        QWidget *field = nullptr;
        if (!input.choicesScript.isEmpty() || input.allowCustom) {
            dynamicChoices |= !input.choicesScript.isEmpty();
            auto *box = new ChoiceBox(&dialog);
            box->setChoices(input, value);
            box->refreshChoices = refresh;
            QObject::connect(box, &QComboBox::currentIndexChanged, &dialog, scheduleRefresh);
            QObject::connect(box, &QComboBox::editTextChanged, &dialog, scheduleRefresh);
            choiceBoxes.insert(name, box);
            readers.insert(name, [box] { return box->value(); });
            field = box;
        } else if (!input.choices.isEmpty() && input.choicesFrom == QLatin1String("fileFolders")) {
            // 文件夹：一层层的菜单，鼠标停在文件夹上才展开子文件夹
            auto *box = new FolderComboBox(&dialog);
            box->setFolders(input.choices);
            box->addItem(value.isEmpty() ? QObject::tr("选择文件夹…") : value);
            box->setCurrentIndex(0);
            QObject::connect(box, &QComboBox::currentIndexChanged, &dialog, scheduleRefresh);
            readers.insert(name, [box] { return box->currentText(); });
            field = box;
        } else if (!input.choices.isEmpty()) {
            auto *box = new QComboBox(&dialog);
            box->addItems(input.choices);
            box->setCurrentIndex(qMax(0, box->findText(value)));
            QObject::connect(box, &QComboBox::currentIndexChanged, &dialog, scheduleRefresh);
            readers.insert(name, [box] { return box->currentText(); });
            field = box;
        } else {
            auto *edit = new QLineEdit(value, &dialog);
            if (input.min || input.max) {
                QStringList range;
                if (input.min) range.append(QObject::tr("最小 %1").arg(*input.min));
                if (input.max) range.append(QObject::tr("最大 %1").arg(*input.max));
                edit->setPlaceholderText(range.join(QStringLiteral("，")));
            }
            edit->selectAll();  // 一般每次都换(序列号)：直接打字就盖掉上次的
            QObject::connect(edit, &QLineEdit::textChanged, &dialog, scheduleRefresh);
            readers.insert(name, [edit] { return edit->text().trimmed(); });
            field = edit;
        }
        field->setObjectName(QStringLiteral("ask_") + name);
        field->setMinimumWidth(240);
        if (!first) first = field;
        form->addRow(input.label.isEmpty() ? name : input.label, field);
    }
    form->addRow(error);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        refresh();
        if (run->isEnabled())
            dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refresh();
    if (first) first->setFocus();

    if (dialog.exec() != QDialog::Accepted)
        return false;
    return store->setVariableValues(enteredValues(), nullptr, flowId);
}

} // namespace VariablePrompt
