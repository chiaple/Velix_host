#include "ui/sendmenus.h"

#include <QHash>
#include <QMenu>

#include "data/commandstore.h"
#include "data/filestore.h"
#include "ui/consolepanel.h"

namespace SendMenus {

void fillCommands(QMenu *menu, ConsolePanel *console)
{
    menu->clear();
    const CommandStore *commands = console->commandStore();
    for (int i = 0; commands && i < commands->count(); ++i) {
        const Command &command = commands->at(i);
        const QString id = command.id;
        QAction *action = menu->addAction(QObject::tr("%1  ·  %2").arg(command.name, command.content));
        QObject::connect(action, &QAction::triggered, console, [console, id] { console->requestSendCommand(id); });
    }
    if (menu->isEmpty())
        menu->addAction(QObject::tr("暂无指令，请在「指令」标签中新建"))->setEnabled(false);
}

void fillFiles(QMenu *menu, ConsolePanel *console)
{
    menu->clear();  // clear() 会删掉上次建的子菜单(它们的父对象是 menu)
    if (const FileStore *files = console->fileStore()) {
        // 文件夹做成子菜单。folders() 已经按树的顺序排好，父文件夹总在子文件夹前面
        QHash<QString, QMenu *> menus;  // 文件夹路径 → 它的子菜单；未分类("")就是最外层
        menus.insert(QString(), menu);
        const QStringList folders = files->folders();
        for (const QString &folder : folders) {
            if (folder.isEmpty())
                continue;
            QMenu *parentMenu = menus.value(FileStore::folderParent(folder), menu);
            menus.insert(folder, parentMenu->addMenu(FileStore::folderName(folder)));
        }
        for (int i = 0; i < files->count(); ++i) {
            const FileEntry &file = files->at(i);
            const QString id = file.id;
            QAction *action = menus.value(file.folder, menu)->addAction(file.name);  // 点了弹窗口选传输方式
            QObject::connect(action, &QAction::triggered, console, [console, id] { console->requestSendFile(id); });
        }
        // 空文件夹(里面和子文件夹里都没有文件)灰掉。倒着查：先查到子文件夹
        for (auto it = folders.crbegin(); it != folders.crend(); ++it) {
            QMenu *sub = it->isEmpty() ? nullptr : menus.value(*it);
            if (!sub)
                continue;
            bool hasFile = false;
            for (const QAction *action : sub->actions())
                hasFile = hasFile || action->isEnabled();
            if (!hasFile) {
                sub->menuAction()->setEnabled(false);
                sub->setTitle(QObject::tr("%1(空)").arg(sub->title()));
            }
        }
    }
    if (!menu->isEmpty())
        menu->addSeparator();
    QObject::connect(menu->addAction(QObject::tr("添加文件…")), &QAction::triggered, console,
                     [console] { console->requestAddFile(); });
}

} // namespace SendMenus
