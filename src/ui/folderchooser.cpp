#include "ui/folderchooser.h"

#include <QAction>
#include <QHash>
#include <QMenu>

#include <functional>

FolderComboBox::FolderComboBox(QWidget *parent)
    : QComboBox(parent)
{
}

void FolderComboBox::showPopup()
{
    QStringList paths;
    for (const QString &path : m_folders) {
        if (!path.isEmpty())
            paths.append(path);
    }

    // 父路径 → 直接子文件夹。给的是深度优先的顺序，这里照它的相对顺序分组
    QHash<QString, QStringList> children;
    for (const QString &path : paths) {
        const int slash = path.lastIndexOf(QLatin1Char('/'));
        const QString parent = slash < 0 ? QString() : path.left(slash);
        const QString name = slash < 0 ? path : path.mid(slash + 1);
        children[parent].append(name);
    }

    QMenu menu(this);
    std::function<void(QMenu *, const QString &)> fill = [&](QMenu *target, const QString &parent) {
        for (const QString &name : children.value(parent)) {
            const QString full = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
            if (!children.value(full).isEmpty()) {
                QMenu *sub = target->addMenu(name);
                QAction *self = sub->addAction(tr("选「%1」").arg(name));
                connect(self, &QAction::triggered, this, [this, full] { pick(full); });
                sub->addSeparator();
                fill(sub, full);
            } else {
                QAction *action = target->addAction(name);
                connect(action, &QAction::triggered, this, [this, full] { pick(full); });
            }
        }
    };
    fill(&menu, QString());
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
