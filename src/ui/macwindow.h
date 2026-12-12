#pragma once

#include <QSize>
#include <QStringList>

class QWidget;

// macOS 专用的窗口小设置(标题栏、毛玻璃)，Qt 没有直接的接口，要调 macOS 自己的 AppKit。
// 只在 macOS 上编译(macwindow.mm)，调用的地方用 #ifdef Q_OS_MACOS 包起来
namespace MacWindow {

// 标题栏跟工具栏合成一条时，系统标题栏这边要做的调整：
//   - 不画窗口名(「Velix 上位机」那几个字)。窗口名本身还在：「窗口」菜单、程序坞、调度中心照常显示
//   - 红黄绿按钮上下居中：系统标题栏只有 28pt 高，按钮贴在顶上；挂一个空的「统一工具栏」，
//     系统就把标题栏区域当成 52pt 高的工具栏，按钮放在正中，跟下面的工具栏对齐
void adjustTitleBar(QWidget *window);
// 全屏时隐藏为普通窗口红黄绿按钮预留高度的原生工具栏。
void setTitleBarToolbarVisible(QWidget *window, bool visible);

// 主窗口实际使用的系统圆角半径，覆盖窗口按这个值绘制才能对得上。
qreal windowCornerRadius(QWidget *window);

// 启动幕布扫光期间隐藏 / 恢复左上角的红黄绿按钮。
// 它们是系统标题栏画的，Qt 子控件盖不住，只能直接隐藏。
void setTrafficLightsHidden(QWidget *window, bool hidden);

// 窗口毛玻璃：在窗口所有内容的最底下垫一层系统的模糊效果(NSVisualEffectView，访达侧边栏就是它)，
// 透出后面被模糊过的桌面。on 为 false 时藏起来。
// 要看得到，窗口得在创建前设了 Qt::WA_TranslucentBackground，而且主窗口底色是透明的
void setBehindWindowBlur(QWidget *window, bool on);

// 拖窗口边缘缩放时由系统锁定长宽比(NSWindow.contentAspectRatio)：拖动过程中系统自己按比例算，不抖。
// size 是要保持的宽高(按它的比例)；空的就解除锁定
void setAspectRatio(QWidget *window, QSize size);

// 用户正在拖窗口边缘缩放(还没松手)
bool inLiveResize(QWidget *window);

// 系统的「打开」面板，文件和文件夹都能选、可多选(Qt 的文件对话框只能二选一)。
// prompt 是确认按钮上的字。返回选中的路径，取消返回空列表
QStringList chooseFilesOrFolders(const QString &title, const QString &prompt, const QString &directory);

} // namespace MacWindow
