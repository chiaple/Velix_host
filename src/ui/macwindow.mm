// .mm 是 Objective-C++ 文件：C++ 里可以直接写 Objective-C(macOS 原生接口用的语言)。
// [对象 方法:参数] 是 Objective-C 调方法的写法，相当于 C++ 的 对象->方法(参数)；
// 对象.属性 = 值 是它给属性赋值的简写
#include "ui/macwindow.h"

#include <QWidget>

#import <AppKit/AppKit.h>

namespace MacWindow {

void hideTitleText(QWidget *window)
{
    // winId()：Qt 窗口背后那个系统窗口的句柄(还没建会先建出来)。在 macOS 上它是一个 NSView 指针，
    // NSView 的 window 属性就是装着它的 NSWindow(系统窗口，标题栏归它管)
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    view.window.titleVisibility = NSWindowTitleHidden;
}

} // namespace MacWindow
