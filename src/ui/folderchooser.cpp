#include "ui/folderchooser.h"

#include <QAction>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPointer>
#include <QSet>

#include "automation/automationstore.h"
#include "data/filestore.h"

QList<VariableChoiceSource> variableChoiceSources(const QString &name, const QList<Automation::Flow> &flows,
                                                  const Automation::VariableInput &legacy,
                                                  const Automation::Flow *draft)
{
    const auto hasChoices = [](const Automation::VariableInput &input) {
        return !input.choices.isEmpty() || !input.choicesFrom.isEmpty() || !input.choicesScript.isEmpty();
    };
    QList<VariableChoiceSource> sources;
    bool hasFlowInput = false;
    const auto addFlow = [&](const Automation::Flow &flow) {
        if (!flow.runInputs || !flow.runInputs->contains(name))
            return;
        hasFlowInput = true;
        const auto input = flow.runInputs->value(name);
        if (hasChoices(input))
            sources.append({flow.id, flow.name.isEmpty() ? flow.id : flow.name, input});
    };
    if (draft)
        addFlow(*draft);
    for (const auto &flow : flows) {
        if (!draft || flow.id != draft->id)
            addFlow(flow);
    }
    if (!hasFlowInput && hasChoices(legacy))
        sources.append({{}, {}, legacy});
    return sources;
}

void showVariableChoices(QLineEdit *edit, const QList<VariableChoiceSource> &sources,
                         const Automation::Variables &values, const FileStore *files,
                         const std::function<void(const QString &)> &pick)
{
    if (sources.isEmpty())
        return;
    auto *menu = new FolderMenu(edit);
    menu->setObjectName(QStringLiteral("variableChoicesMenu"));
    menu->setMinimumWidth(edit->width());
    QObject::connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    QObject::connect(menu, &FolderMenu::folderPicked, edit, pick);
    const QStringList folders = files ? files->folders() : QStringList();
    const QSet<QString> fileFolders(folders.cbegin(), folders.cend());
    const auto fill = [values, fileFolders, current = edit->text(), pick](FolderMenu *target,
                                                                        const Automation::VariableInput &settings) {
        target->clear();
        const auto input = Automation::resolveVariableChoices(settings, values);
        if (!input.choiceError.isEmpty() || input.choices.isEmpty()) {
            const QString message = input.choiceError.isEmpty() ? QObject::tr("当前没有可选值") : input.choiceError;
            target->addAction(message)->setEnabled(false);
            return;
        }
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
            QObject::connect(action, &QAction::triggered, target, [pick, value] { pick(value); });
        }
        target->addFolders(paths, input.choiceLabels, current);
    };
    if (sources.size() == 1) {
        fill(menu, sources.first().input);
    } else {
        QStringList titles;
        for (const auto &source : sources)
            titles.append(source.title);
        for (const auto &[id, title, input] : sources) {
            auto *sub = new FolderMenu(menu);
            const QString group = titles.count(title) > 1 ? QStringLiteral("%1 (%2)").arg(title, id) : title;
            sub->setTitle(QString(group).replace(QLatin1Char('&'), QStringLiteral("&&")));
            menu->addMenu(sub);
            QObject::connect(sub, &FolderMenu::folderPicked, menu, &FolderMenu::folderPicked);
            sub->addAction(QObject::tr("正在读取…"))->setEnabled(false);
            QObject::connect(sub, &QMenu::aboutToShow, sub, [fill, sub, settings = input] { fill(sub, settings); });
        }
    }
    menu->popup(edit->mapToGlobal(QPoint(0, edit->height())));
}

void FolderMenu::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && pickFolderAction(actionAt(event->position().toPoint())))
        return;
    QMenu::mouseReleaseEvent(event);
}

void FolderMenu::keyPressEvent(QKeyEvent *event)
{
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && pickFolderAction(activeAction()))
        return;
    QMenu::keyPressEvent(event);
}

// 悬停或按方向键展开子菜单，点击或回车选择文件夹本身。
bool FolderMenu::pickFolderAction(const QAction *action)
{
    if (!action || !action->isEnabled() || !action->menu() || !action->data().isValid())
        return false;
    const QString path = action->data().toString();
    QMenu *root = this;
    while (auto *parent = qobject_cast<QMenu *>(root->parentWidget()))
        root = parent;
    const QPointer<QMenu> guard(root);
    emit folderPicked(path);
    if (guard)
        guard->close();
    return true;
}

void FolderMenu::addFolders(const QStringList &paths, const QHash<QString, QString> &labels, const QString &current)
{
    const QSet<QString> selectable(paths.cbegin(), paths.cend());
    QHash<QString, QStringList> children;
    QSet<QString> visited;
    for (const QString &path : paths) {
        QString parent;
        for (const QString &part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
            const QString prefix = parent.isEmpty() ? part : parent + QLatin1Char('/') + part;
            if (!visited.contains(prefix)) {
                children[parent].append(prefix);
                visited.insert(prefix);
            }
            parent = prefix;
        }
    }

    const auto markChoice = [&](QAction *action, const QString &path) {
        action->setData(path);
        action->setToolTip(path);
        action->setCheckable(true);
        action->setChecked(path == current);
    };
    const auto addChoice = [&](FolderMenu *target, const QString &label, const QString &path) {
        auto *action = target->addAction(label);
        markChoice(action, path);
        connect(action, &QAction::triggered, target, [target, path] { emit target->folderPicked(path); });
    };
    std::function<void(FolderMenu *, const QString &)> fill = [&](FolderMenu *target, const QString &parent) {
        target->setToolTipsVisible(true);
        for (const QString &path : children.value(parent)) {
            const QString component = path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
            QString label = labels.value(path, component);
            if (label == path)
                label = component;
            label.replace(QLatin1Char('&'), QStringLiteral("&&"));
            if (children.contains(path)) {
                auto *sub = new FolderMenu(target);
                sub->setTitle(label);
                target->addMenu(sub);
                connect(sub, &FolderMenu::folderPicked, target, &FolderMenu::folderPicked);
                if (selectable.contains(path))
                    markChoice(sub->menuAction(), path);
                fill(sub, path);
            } else if (selectable.contains(path)) {
                addChoice(target, label, path);
            }
        }
    };
    fill(this, QString());
}

FolderComboBox::FolderComboBox(QWidget *parent)
    : QComboBox(parent)
{
}

void FolderComboBox::showPopup()
{
    // 菜单为栈对象：控件重建时不能由 Qt 的父子机制销毁。
    FolderMenu menu;
    menu.addFolders(m_folders, {}, currentText());
    connect(&menu, &FolderMenu::folderPicked, this, &FolderComboBox::pick);
    if (menu.isEmpty())
        menu.addAction(tr("文件区里还没有文件夹"))->setEnabled(false);
    menu.exec(mapToGlobal(QPoint(0, height())));
}

void FolderComboBox::pick(const QString &path)
{
    if (findText(path) < 0)
        insertItem(0, path);  // 选中的不在列表里(比如刚建的文件夹)：插一条用来显示
    setCurrentIndex(findText(path));
    emit folderPicked(path);
}
