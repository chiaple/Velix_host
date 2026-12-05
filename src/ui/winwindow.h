#pragma once

class QWidget;

// Windows 专用的窗口毛玻璃，Qt 没有直接的接口，要调 Windows 的 DWM(桌面窗口管理器)。
// 只在 Windows 上编译(winwindow.cpp)，调用的地方用 #ifdef Q_OS_WIN 包起来。
//
// 用的是 Windows 11 的「亚克力」(Acrylic)：透出窗口后面被模糊过的桌面，跟 macOS 的毛玻璃是一类效果。
// (还有一种「云母」(Mica)只透出桌面壁纸的颜色、不跟着后面的窗口变，不像 macOS，没用它)
namespace WinWindow {

// 这台电脑能不能做：要 Windows 11 22H2(版本号 22621)以上，Windows 10 没有这个接口
bool backdropSupported();

// 打开 / 关掉亚克力。dark：夜间模式，亚克力用深色调，否则浅色调。
// 要看得到，窗口得在创建前设了 Qt::WA_TranslucentBackground，而且主窗口底色是透明的(跟 macOS 一样)
void setBackdrop(QWidget *window, bool on, bool dark);

// Windows 11 的系统圆角(DWMWA_WINDOW_CORNER_PREFERENCE)：给无边框的不透明窗口用。
// 无边框窗口要是设成透明(WA_TranslucentBackground)，Qt 会用分层窗口，每帧由 CPU 合成，放视频、示波器会卡；
// 不透明 + 系统圆角就没有这个问题。Windows 10 没有这个接口，什么都不做(直角)
void setRoundedCorners(QWidget *window);

} // namespace WinWindow
