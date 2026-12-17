#include "ui/winwindow.h"

#include <QOperatingSystemVersion>
#include <QVariant>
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
constexpr char kCustomTitleBarProp[] = "winCustomTitleBar";

// 动态取按 DPI 换算的系统度量(Windows 10 1607+)，旧头文件或旧系统退回普通 GetSystemMetrics
int systemMetricForWindow(HWND hwnd, int index)
{
    using GetDpiForWindowFn = UINT (WINAPI *)(HWND);
    using GetSystemMetricsForDpiFn = int (WINAPI *)(int, UINT);
    static const auto getDpi = reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    static const auto getMetricForDpi = reinterpret_cast<GetSystemMetricsForDpiFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi"));
    if (getDpi && getMetricForDpi) {
        if (const UINT dpi = getDpi(hwnd); dpi > 0)
            return getMetricForDpi(index, dpi);
    }
    return GetSystemMetrics(index);
}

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
    // 亚克力才会铺满窗口，而不是只在标题栏那一条。
    // 关掉亚克力时若启用了自定义标题栏，仍保留 1px 顶边延伸以维持系统阴影和圆角
    const bool customTitleBar = window->property(kCustomTitleBarProp).toBool();
    const MARGINS margins = on ? MARGINS{-1, -1, -1, -1}
                               : (customTitleBar ? MARGINS{0, 0, 1, 0} : MARGINS{0, 0, 0, 0});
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

void enableCustomTitleBar(QWidget *window)
{
    window->setProperty(kCustomTitleBarProp, true);
    const HWND hwnd = reinterpret_cast<HWND>(window->winId());
    setRoundedCorners(window);
    // 没开亚克力时也需要把 DWM 边框往里延伸 1 像素，Windows 才会保留窗口阴影和圆角
    const MARGINS margins{0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    // 通知系统立刻重算非客户区(触发 WM_NCCALCSIZE)，去掉系统标题栏
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool handleCustomTitleBarEvent(QWidget *window, const QByteArray &eventType, void *message, qintptr *result,
                               const std::function<bool(const QPoint &)> &isCaptionAt)
{
    if (!window || !window->property(kCustomTitleBarProp).toBool())
        return false;
    if (eventType != QByteArrayLiteral("windows_generic_MSG")
        && eventType != QByteArrayLiteral("windows_dispatcher_MSG")) {
        return false;
    }

    auto *msg = static_cast<MSG *>(message);
    if (!msg)
        return false;

    if (msg->message == WM_NCCALCSIZE) {
        if (msg->wParam == TRUE && msg->lParam != 0 && IsZoomed(msg->hwnd) && !window->isFullScreen()) {
            // 最大化时系统会把窗口外扩一个边框宽度，扣掉它内容才不会溢到屏幕外面
            const int pad = systemMetricForWindow(msg->hwnd, SM_CXPADDEDBORDER);
            const int bx = systemMetricForWindow(msg->hwnd, SM_CXSIZEFRAME) + pad;
            const int by = systemMetricForWindow(msg->hwnd, SM_CYSIZEFRAME) + pad;
            auto *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg->lParam);
            params->rgrc[0].left += bx;
            params->rgrc[0].top += by;
            params->rgrc[0].right -= bx;
            params->rgrc[0].bottom -= by;
        }
        *result = 0;
        return true;
    }

    if (msg->message == WM_NCHITTEST) {
        if (window->isFullScreen())
            return false;

        const int x = static_cast<short>(LOWORD(msg->lParam));
        const int y = static_cast<short>(HIWORD(msg->lParam));

        if (!IsZoomed(msg->hwnd)) {
            RECT winRect{};
            GetWindowRect(msg->hwnd, &winRect);
            const int pad = systemMetricForWindow(msg->hwnd, SM_CXPADDEDBORDER);
            const int borderX = systemMetricForWindow(msg->hwnd, SM_CXSIZEFRAME) + pad;
            const int borderY = qMax(4, qMin(6, systemMetricForWindow(msg->hwnd, SM_CYSIZEFRAME) + pad));
            const bool left = x >= winRect.left && x < winRect.left + borderX;
            const bool right = x < winRect.right && x >= winRect.right - borderX;
            const bool top = y >= winRect.top && y < winRect.top + borderY;
            const bool bottom = y < winRect.bottom && y >= winRect.bottom - borderX;

            if (top && left) { *result = HTTOPLEFT; return true; }
            if (top && right) { *result = HTTOPRIGHT; return true; }
            if (bottom && left) { *result = HTBOTTOMLEFT; return true; }
            if (bottom && right) { *result = HTBOTTOMRIGHT; return true; }
            if (left) { *result = HTLEFT; return true; }
            if (right) { *result = HTRIGHT; return true; }
            if (top) { *result = HTTOP; return true; }
            if (bottom) { *result = HTBOTTOM; return true; }
        }

        if (isCaptionAt) {
            POINT pt{x, y};
            ScreenToClient(msg->hwnd, &pt);
            const qreal dpr = qMax<qreal>(1.0, window->devicePixelRatioF());
            if (isCaptionAt(QPoint(qRound(pt.x / dpr), qRound(pt.y / dpr)))) {
                *result = HTCAPTION;
                return true;
            }
        }
    }

    return false;
}

} // namespace WinWindow
