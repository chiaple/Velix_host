// 自动化面板的全局变量：创建、编辑值和删除。
#include "ui/flowpanel.h"
#include "ui/revealhover.h"

#include <QAction>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QToolButton>

#include <utility>

#include "automation/automationstore.h"
#include "automation/variables.h"
#include "data/filestore.h"
#include "ui/elidedlabel.h"
#include "ui/folderchooser.h"
#include "ui/theme.h"
#include "ui/variablecompleter.h"

namespace {

bool hasChoiceSource(const Automation::VariableInput &input)
{
    return !input.choices.isEmpty() || !input.choicesFrom.isEmpty() || !input.choicesScript.isEmpty();
}

} // namespace

// 一行：
//   FLASH_TARGET · 共享   [7583              ]  ✕
// 运行前询问和候选规则在各流程的编辑窗口里配置。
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
    QStringList marks;
    if (m_store->isKept(name))
        marks.append(tr("共享"));  // 控件绑定了它(或者老配置开了保留值)：控件和流程改的值都记住
    if (!marks.isEmpty())
        label->setFullText(QStringLiteral("%1 · %2").arg(name, marks.join(QStringLiteral(" · "))));
    label->setToolTip(tr("流程里写 ${%1}").arg(name));

    auto *edit = new QLineEdit(value, row);
    edit->setPlaceholderText(tr("变量的值"));
    // 变量仍可以用文件名和标签联想，也可以从流程当前的候选值中选择。
    VariableCompleter::attach(edit, {}, m_files, [this, name](const QString &picked) {
        setVariable(name, picked, m_store->isKept(name));
    });
    connect(edit, &QLineEdit::editingFinished, this, [this, name, edit] {
        setVariable(name, edit->text(), m_store->isKept(name));
    });
    edit->setProperty("variableName", name);
    edit->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    edit->setMinimumWidth(64);
    edit->setMaximumWidth(120);

    QList<QPair<QString, QString>> choiceFlows;
    bool hasFlowInput = false;
    for (const Automation::Flow &flow : m_store->flows()) {
        if (!flow.runInputs || !flow.runInputs->contains(name))
            continue;
        hasFlowInput = true;
        if (hasChoiceSource(flow.runInputs->value(name)))
            choiceFlows.append({flow.id, flow.name.isEmpty() ? flow.id : flow.name});
    }
    // 尚未迁移到流程设置的旧变量仍可直接选值。
    if (!hasFlowInput && hasChoiceSource(m_store->variableInputSettings(name)))
        choiceFlows.append({QString(), QString()});
    if (!choiceFlows.isEmpty()) {
        auto *choices = edit->addAction(Theme::icon(QStringLiteral("chevron-down"), QStringLiteral("mutedText"), 12),
                                        QLineEdit::TrailingPosition);
        choices->setObjectName(QStringLiteral("variableChoices_") + name);
        choices->setText(tr("选择候选值"));
        choices->setToolTip(tr("选择候选值"));
        connect(choices, &QAction::triggered, this, [this, name, edit, choiceFlows] {
            auto *menu = new FolderMenu(this);
            menu->setObjectName(QStringLiteral("variableChoicesMenu"));
            connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
            menu->setMinimumWidth(edit->width());
            const auto pick = [this, name](const QString &value) {
                setVariable(name, value, m_store->isKept(name));
            };
            connect(menu, &FolderMenu::folderPicked, this, pick);
            const auto fill = [this, name, pick](FolderMenu *target, const QString &flowId) {
                target->clear();
                const auto input = m_store->flowVariableInput(flowId, name);
                if (!input.choiceError.isEmpty() || input.choices.isEmpty()) {
                    const QString message = input.choiceError.isEmpty() ? tr("当前没有可选值") : input.choiceError;
                    target->addAction(message)->setEnabled(false);
                    return;
                }
                const QString current = m_store->variables().value(name);
                const QStringList folders = m_files ? m_files->folders() : QStringList();
                const QSet<QString> fileFolders(folders.cbegin(), folders.cend());
                const bool folderSource = input.choicesFrom == QLatin1String("fileFolders");
                QStringList paths;
                target->setToolTipsVisible(true);
                for (const QString &value : input.choices) {
                    if (folderSource || fileFolders.contains(value)) {
                        paths.append(value);
                        continue;
                    }
                    const QString label = input.choiceLabels.value(value, value);
                    auto *action = target->addAction(QString(label).replace(QLatin1Char('&'), QStringLiteral("&&")));
                    action->setData(value);
                    if (label != value)
                        action->setToolTip(value);
                    action->setCheckable(true);
                    action->setChecked(value == current);
                    connect(action, &QAction::triggered, this, [pick, value] { pick(value); });
                }
                target->addFolders(paths, input.choiceLabels, current);
            };
            if (choiceFlows.size() == 1) {
                fill(menu, choiceFlows.first().first);
            } else {
                QStringList titles;
                for (const auto &source : choiceFlows)
                    titles.append(source.second);
                for (const auto &[id, title] : choiceFlows) {
                    QString group = titles.count(title) > 1 ? QStringLiteral("%1 (%2)").arg(title, id) : title;
                    auto *sub = new FolderMenu(menu);
                    sub->setTitle(group.replace(QLatin1Char('&'), QStringLiteral("&&")));
                    menu->addMenu(sub);
                    connect(sub, &FolderMenu::folderPicked, this, pick);
                    sub->addAction(tr("正在读取…"))->setEnabled(false);
                    connect(sub, &QMenu::aboutToShow, this, [fill, sub, id] { fill(sub, id); });
                }
            }
            menu->popup(edit->mapToGlobal(QPoint(0, edit->height())));
        });
    }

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
    layout->addWidget(edit);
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
