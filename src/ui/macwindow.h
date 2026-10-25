#pragma once

class QWidget;

// macOS 专用的窗口小设置，Qt 没有直接的接口，要调 macOS 自己的 AppKit。
// 只在 macOS 上编译(macwindow.mm)，调用的地方用 #ifdef Q_OS_MACOS 包起来
namespace MacWindow {

// 标题栏上不画窗口名(「Velix 上位机」那几个字)。窗口名本身还在：
// 「窗口」菜单、程序坞右键菜单、调度中心里照样显示
void hideTitleText(QWidget *window);

} // namespace MacWindow
