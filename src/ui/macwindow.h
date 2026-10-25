#pragma once

class QWidget;

// macOS 专用的窗口小设置，Qt 没有直接的接口，要调 macOS 自己的 AppKit。
// 只在 macOS 上编译(macwindow.mm)，调用的地方用 #ifdef Q_OS_MACOS 包起来
namespace MacWindow {

// 标题栏跟工具栏合成一条时，系统标题栏这边要做的调整：
//   - 不画窗口名(「Velix 上位机」那几个字)。窗口名本身还在：「窗口」菜单、程序坞、调度中心照常显示
//   - 红黄绿按钮上下居中：系统标题栏只有 28pt 高，按钮贴在顶上；挂一个空的「统一工具栏」，
//     系统就把标题栏区域当成 52pt 高的工具栏，按钮放在正中，跟下面的工具栏对齐
void adjustTitleBar(QWidget *window);

} // namespace MacWindow
