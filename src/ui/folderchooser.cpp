#include "ui/folderchooser.h"

#include <QAction>
#include <QMouseEvent>
#include <QPointer>
#include <QSet>

#include <functional>

// 带子菜单的那一项：鼠标停在上面会展开子文件夹，直接点这一项就是「选这个文件夹」——
// 不用再进子菜单点一次(QMenu 默认点带子菜单的项只会展开子菜单)
void FolderMenu::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const QAction *action = actionAt(event->position().toPoint());
        if (action && action->menu() && action->data().isValid()) {
            const QString path = action->data().toString();
            QMenu *root = this;
            while (auto *parent = qobject_cast<QMenu *>(root->parentWidget()))
                root = parent;
            const QPointer<QMenu> guard(root);
            emit folderPicked(path);
            if (guard)
                guard->close();
            return;
        }
    }
    QMenu::mouseReleaseEvent(event);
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
                if (selectable.contains(path)) {
                    markChoice(sub->menuAction(), path);  // 点父项可直接选择；键盘也可在子菜单内选择
                    addChoice(sub, tr("选择此文件夹"), path);
                    sub->addSeparator();
                }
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
