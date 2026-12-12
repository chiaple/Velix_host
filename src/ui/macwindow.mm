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
    // alloc 出来的对象要自己 release(这个文件没开自动引用计数 ARC)。窗口已经持有它，这里放掉自己那一份
    [toolbar release];
    nsWindow.toolbarStyle = NSWindowToolbarStyleUnified;
    // 标题栏下面不画分隔线，分隔线由我们自己的工具栏画(样式表里的 border-bottom)
    nsWindow.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
}

void setTitleBarToolbarVisible(QWidget *window, bool visible)
{
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    view.window.toolbar.visible = visible ? YES : NO;
}

qreal windowCornerRadius(QWidget *window)
{
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    NSWindow *nsWindow = view.window;
    if (!nsWindow)
        return 0.0;
    // macOS 把圆角画在窗口最外层视图的 layer 上；不同系统版本半径不同
    NSView *frameView = nsWindow.contentView.superview;
    if (frameView.layer)
        return frameView.layer.cornerRadius;
    return nsWindow.contentView.layer.cornerRadius;
}

void setTrafficLightsHidden(QWidget *window, bool hidden)
{
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    NSWindow *nsWindow = view.window;
    if (!nsWindow)
        return;
    for (NSWindowButton button : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton *nsButton = [nsWindow standardWindowButton:button];
        if (nsButton)
            nsButton.hidden = hidden ? YES : NO;
    }
}

void setBehindWindowBlur(QWidget *window, bool on)
{
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    // view 是 Qt 画界面的那一层；它的上一层(superview)是窗口最外层的视图，标题栏、内容都装在里面。
    // 毛玻璃要垫在 Qt 那一层的下面，所以加到最外层里、排在 view 下面
    NSView *frame = view.superview;
    if (!frame)
        return;

    // 用 identifier 认出我们加的那一层，开关多次只加一次
    NSString *const kIdentifier = @"velix.glass";
    NSVisualEffectView *glass = nil;
    for (NSView *sub in frame.subviews) {
        if ([sub.identifier isEqualToString:kIdentifier])
            glass = (NSVisualEffectView *)sub;  // 就是我们加的那个毛玻璃视图，转回它本来的类型
    }
    if (!glass) {
        if (!on)
            return;
        glass = [[NSVisualEffectView alloc] initWithFrame:frame.bounds];
        glass.identifier = kIdentifier;
        glass.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;  // 跟着窗口一起变大变小
        glass.blendingMode = NSVisualEffectBlendingModeBehindWindow;         // 模糊窗口后面的东西(桌面、别的窗口)
        // 「全屏界面」材质：几种系统材质里最通透的(用户比较过选的这个)，跟着深色 / 浅色变
        glass.material = NSVisualEffectMaterialFullScreenUI;
        glass.state = NSVisualEffectStateActive;                             // 窗口不在最前面时也保持模糊
        [frame addSubview:glass positioned:NSWindowBelow relativeTo:view];
        [glass release];  // 最外层视图已经持有它了
    }
    glass.hidden = !on;
}

void setAspectRatio(QWidget *window, QSize size)
{
    NSWindow *nsWindow = reinterpret_cast<NSView *>(window->winId()).window;
    if (!nsWindow)
        return;
    if (size.width() > 0 && size.height() > 0)
        nsWindow.contentAspectRatio = NSMakeSize(size.width(), size.height());
    else
        nsWindow.contentResizeIncrements = NSMakeSize(1, 1);  // 设回缩放步长就解除了长宽比锁定(两者互斥，系统文档的写法)
}

bool inLiveResize(QWidget *window)
{
    NSWindow *nsWindow = reinterpret_cast<NSView *>(window->winId()).window;
    return nsWindow && nsWindow.inLiveResize;
}

QStringList chooseFilesOrFolders(const QString &title, const QString &prompt, const QString &directory)
{
    // openPanel 返回的是自动释放的对象，不用 release
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = YES;
    panel.message = title.toNSString();
    panel.prompt = prompt.toNSString();
    if (!directory.isEmpty())
        panel.directoryURL = [NSURL fileURLWithPath:directory.toNSString()];
    QStringList paths;
    if ([panel runModal] == NSModalResponseOK) {
        for (NSURL *url in panel.URLs)
            paths.append(QString::fromNSString(url.path));
    }
    return paths;
}

} // namespace MacWindow
