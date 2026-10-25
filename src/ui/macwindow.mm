// .mm 是 Objective-C++ 文件：C++ 里可以直接写 Objective-C(macOS 原生接口用的语言)。
// [对象 方法:参数] 是 Objective-C 调方法的写法，相当于 C++ 的 对象->方法(参数)；
// 对象.属性 = 值 是它给属性赋值的简写
#include "ui/macwindow.h"

#include <QWidget>

#import <AppKit/AppKit.h>

namespace MacWindow {

void adjustTitleBar(QWidget *window)
{
    // winId()：Qt 窗口背后那个系统窗口的句柄(还没建会先建出来)。在 macOS 上它是一个 NSView 指针，
    // NSView 的 window 属性就是装着它的 NSWindow(系统窗口，标题栏归它管)
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    NSWindow *nsWindow = view.window;

    nsWindow.titleVisibility = NSWindowTitleHidden;

    // 空的工具栏：里面什么都不放，只为了让系统按「统一工具栏」的高度摆红黄绿按钮。
    // [[NSToolbar alloc] init] 相当于 C++ 的 new NSToolbar()
    NSToolbar *toolbar = [[NSToolbar alloc] init];
    toolbar.showsBaselineSeparator = NO;
    nsWindow.toolbar = toolbar;
    nsWindow.toolbarStyle = NSWindowToolbarStyleUnified;
    // 标题栏下面不画分隔线，分隔线由我们自己的工具栏画(样式表里的 border-bottom)
    nsWindow.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
}

} // namespace MacWindow
