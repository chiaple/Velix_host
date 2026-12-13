#include "ui/variableprompt.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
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

bool edit(QWidget *parent, const QString &name, Automation::VariableInput &input,
          const Automation::Variables &variables)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("运行参数「%1」").arg(name));
    auto *label = new QLineEdit(input.label, &dialog);
    label->setPlaceholderText(QObject::tr("询问时显示的说明，例如「板子序列号」；留空则显示变量名"));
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
    auto *scriptHint = new QLabel(QObject::tr("留空可直接填写变量值。也可用 JavaScript 返回数组，支持 {label, value}、"
                                    "ctx.var(\"变量名\")、ctx.files.folders() 和 ctx.checksumModels()。"), &dialog);
    scriptHint->setWordWrap(true);
    scriptHint->setProperty("role", "note");
    auto *allowCustom = new QCheckBox(QObject::tr("允许手动输入"), &dialog);
    allowCustom->setChecked(input.allowCustom);
    auto *preview = new QPushButton(QObject::tr("预览候选值"), &dialog);
    preview->setAutoDefault(false);
    auto *previewList = new QTableWidget(0, 2, &dialog);
    previewList->setHorizontalHeaderLabels({QObject::tr("显示名称"), QObject::tr("实际值")});
    previewList->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    previewList->verticalHeader()->hide();
    previewList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewList->setMinimumHeight(110);
    previewList->hide();
    auto *previewMessage = new QLabel(&dialog);
    previewMessage->setWordWrap(true);
    previewMessage->hide();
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
    form->addRow(QObject::tr("可选值"), script);
    form->addRow(scriptHint);
    form->addRow(allowCustom, preview);
    form->addRow(previewMessage);
    form->addRow(previewList);
    form->addRow(QObject::tr("最小值"), minimum);
    form->addRow(QObject::tr("最大值"), maximum);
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
    QObject::connect(script, &QPlainTextEdit::textChanged, &dialog, updateFields);
    updateFields();
    const auto resolve = [&] {
        const auto candidate = scriptText() == originalScript ? input : choiceSettings(scriptText());
        return Automation::resolveVariableChoices(candidate, variables);
    };
    const auto showPreview = [&](const Automation::VariableInput &candidate) {
        previewMessage->setText(candidate.choiceError.isEmpty()
                                    ? QObject::tr("当前有 %n 个候选值", nullptr, candidate.choices.size())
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
    QObject::connect(preview, &QPushButton::clicked, &dialog, [&] { showPreview(resolve()); });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString text = scriptText();
        Automation::VariableInput updated = text == originalScript ? input : choiceSettings(text);
        updated.ask = true;
        updated.label = label->text().trimmed();
        updated.allowCustom = !text.isEmpty() && allowCustom->isChecked();

        QJsonObject settings = updated.settingsJson();
        if (text.isEmpty()) {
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
            showPreview(updated);
            return;
        }
        if (!updated.choicesScript.isEmpty() && text != originalScript) {
            const auto resolved = Automation::resolveVariableChoices(updated, variables);
            if (!resolved.choiceError.isEmpty()) {
                showPreview(resolved);
                return;
            }
        }
        input = updated;
        dialog.accept();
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
