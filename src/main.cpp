#include <QApplication>
#include <QIcon>
#include <QSysInfo>
#include <QtGlobal>

#include "ui/mainwindow.h"
#include "ui/windowglow.h"
#include "ui/stallwatchapplication.h"
#include "ui/standardbuttontext.h"
#include "ui/theme.h"
#include "ui/smoothing.h"
#include "ui/logsettings.h"
#include "data/applog.h"
#include "data/language.h"

int main(int argc, char *argv[])
{
    // 网页类控件(视频播放器、浏览器)要用原生视图。Qt 默认会把原生视图的同级部件也变成原生视图，
    // 那些部件再把外层(控件、工作台、滚动区)一路变成原生视图：macOS 上之后整个工作台每帧都走
    // 子视图的慢速复制，示波器帧率减半，删掉控件也恢复不了。只让明确设了的部件成为原生视图
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    // 组织名和程序名决定设置和布局文件存在哪里(下面建 QApplication 之前就要读一项设置，先设好)
    QCoreApplication::setOrganizationName(QStringLiteral("Velix"));
    QCoreApplication::setApplicationName(QStringLiteral("VelixHost"));
    // 示波器用显卡绘制时，窗口从一开始就用显卡合成(macOS 上是 Metal)。不然第一个示波器出现时 Qt 要把已经建好的
    // 窗口换成显卡合成的，会重建窗口，macOS 标题栏的调整、毛玻璃(Windows 的亚克力)就没了
    const QByteArray forcedGpu = qgetenv("VELIX_WAVEFORM_GPU");
    if ((forcedGpu == "1" || (Smoothing::waveformGpu() && forcedGpu != "0")) && !qEnvironmentVariableIsSet("QT_WIDGETS_RHI"))
        qputenv("QT_WIDGETS_RHI", "1");
    // 整个程序只有一个 QApplication，负责事件循环(鼠标、键盘、定时器、串口数据都从这里分发)。
    // 用的是它的子类：主线程处理某个事件太久时记进运行日志，查界面卡顿用
    StallWatchApplication app(argc, argv);
    // 版本号由 CMake 传进来(VELIX_VERSION)，「检查更新」拿它跟最新版本比，「配置」菜单里也显示
    QApplication::setApplicationVersion(QStringLiteral(VELIX_VERSION));
    // 运行日志：从这里开始，qInfo / qWarning(包括 Qt 自己的警告)都记进「运行日志」，只留最近 7 天
    AppLog::install(LogSettings::appLogFolder(), LogSettings::kAppLogKeepDays);
    qInfo().noquote() << QStringLiteral("启动 Velix %1 · Qt %2 · %3 (%4)")
                             .arg(QCoreApplication::applicationVersion(), QString::fromLatin1(qVersion()),
                                  QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture());
    // 界面语言：选了别的语言就装它的翻译表；中文时 Qt 自带按钮(OK / Cancel …)也显示中文
    if (Language::install(app) == 0)
        StandardButtonText::install(app);
    Theme::apply(app);
    app.setWindowIcon(QIcon(QStringLiteral(":/icon/app-icon.png")));

    // 主窗口先建好(读设置、布局都在这时候)。不再单独显示启动图片：
    // 先给窗口盖上幕布，再直接显示窗口，让边缘扫光在幕布上播放。
    MainWindow window;
    // 先暂停主窗口刷新，幕布和窗口一起合成第一帧，避免先闪出子控件
    window.setUpdatesEnabled(false);
    WindowGlowOverlay::sweep(&window, true);
    window.show();
    window.setUpdatesEnabled(true);

    // 进入事件循环，直到最后一个窗口关闭才返回
    const int code = QApplication::exec();
    qInfo().noquote() << QStringLiteral("退出");
    return code;
}
