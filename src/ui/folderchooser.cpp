#include "ui/folderchooser.h"

#include <QAction>
#include <QHash>
#include <QMenu>
#include <QMouseEvent>

#include <functional>

namespace {

// 带子菜单的那一项：鼠标停在上面会展开子文件夹，直接点这一项就是「选这个文件夹」——
// 不用再进子菜单点一次(QMenu 默认点带子菜单的项只会展开子菜单)
class FolderMenu : public QMenu
{
public:
    using QMenu::QMenu;

    std::function<void(QAction *)> onFolderClicked;

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            QAction *action = actionAt(event->position().toPoint());
            if (action && action->menu() && onFolderClicked) {
                onFolderClicked(action);
                close();
                return;
            }
        }
        QMenu::mouseReleaseEvent(event);
    }
};

} // namespace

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

    // 不能把 this 设成父对象：menu 是栈对象，下拉框在菜单打开期间被销毁时，
    // Qt 的父对象机制会 delete 一个栈地址，触发 malloc 崩溃。
    FolderMenu menu;
    menu.onFolderClicked = [this](QAction *action) { pick(action->data().toString()); };
    std::function<void(FolderMenu *, const QString &)> fill = [&](FolderMenu *target, const QString &parent) {
        for (const QString &name : children.value(parent)) {
            const QString full = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
            if (!children.value(full).isEmpty()) {
                auto *sub = new FolderMenu(target);
                sub->setTitle(name);
                sub->onFolderClicked = menu.onFolderClicked;
                target->addMenu(sub);
                sub->menuAction()->setData(full);  // 点这一项 = 选它自己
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
