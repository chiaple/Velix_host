#pragma once

class QMenu;
class ConsolePanel;

// 「指令」「文件」两个菜单的内容：终端的右键菜单和串口助手共用。
// 每次弹出前按指令台、文件区现在的内容重新填(在 aboutToShow 里调)，选了一项交给终端本体去发
namespace SendMenus {

void fillCommands(QMenu *menu, ConsolePanel *console);
void fillFiles(QMenu *menu, ConsolePanel *console);

} // namespace SendMenus
