#include "ui/variableprompt.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>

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

bool ask(QWidget *parent, Automation::AutomationStore *store, const QString &flowName, const QStringList &names)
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
            const Automation::VariableInput input = store->variableInput(it.key(), values);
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
        const Automation::VariableInput input = store->variableInput(name);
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
    return store->setVariableValues(enteredValues());
}

} // namespace VariablePrompt
