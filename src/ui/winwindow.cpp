#include "ui/winwindow.h"

#include <QOperatingSystemVersion>
#include <QWidget>

// windows.h 要在 dwmapi.h 前面：dwmapi.h 里用到的类型(HWND、BOOL……)在 windows.h 里定义
#include <windows.h>
#include <dwmapi.h>

namespace {

// 这几个编号在新的 Windows SDK 里有名字(DWMWA_SYSTEMBACKDROP_TYPE 等)，
// Qt 自带的 MinGW 头文件比较旧，可能还没有，所以直接写数字(微软文档里的值，不会变)
constexpr DWORD kUseImmersiveDarkMode = 20;  // DWMWA_USE_IMMERSIVE_DARK_MODE：标题栏和亚克力用深色
constexpr DWORD kSystemBackdropType = 38;    // DWMWA_SYSTEMBACKDROP_TYPE：窗口底下垫哪种系统效果
constexpr int kBackdropNone = 1;             // DWMSBT_NONE：不垫
constexpr int kBackdropAcrylic = 3;          // DWMSBT_TRANSIENTWINDOW：亚克力
constexpr DWORD kWindowCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr int kCornerRound = 2;                // DWMWCP_ROUND：系统默认大小的圆角

} // namespace

namespace WinWindow {

bool backdropSupported()
{
    // QOperatingSystemVersion 的第四个数在 Windows 上是系统的版本号(build)
    return QOperatingSystemVersion::current()
           >= QOperatingSystemVersion(QOperatingSystemVersion::Windows, 10, 0, 22621);
}

void setBackdrop(QWidget *window, bool on, bool dark)
{
    if (!backdropSupported())
        return;
    // winId()：Qt 窗口对应的系统窗口句柄。Windows 上就是 HWND，跟单片机 HAL 里的句柄一个意思
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());

    const BOOL darkMode = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kUseImmersiveDarkMode, &darkMode, sizeof darkMode);

    // 把系统画的窗口边框"延伸"到整个窗口里面(四边都填 -1 表示整个窗口)，
    // 亚克力才会铺满窗口，而不是只在标题栏那一条
    const MARGINS margins = on ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    const int type = on ? kBackdropAcrylic : kBackdropNone;
    DwmSetWindowAttribute(hwnd, kSystemBackdropType, &type, sizeof type);
}

void setRoundedCorners(QWidget *window)
{
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    const int preference = kCornerRound;
    DwmSetWindowAttribute(hwnd, kWindowCornerPreference, &preference, sizeof preference);  // Windows 10 上返回失败，忽略
}

} // namespace WinWindow
