#include <QApplication>
#include <QPainter>
#include <QShortcut>
#include <QWidget>

#include "ui/splashscreen.h"
#include "ui/theme.h"

namespace {

// 轻量模拟工作台底图，用于在预览窗口中观察启动动画淡出露出主界面的过渡效果
class PreviewWorkbenchWindow : public QWidget
{
public:
    explicit PreviewWorkbenchWindow(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        refreshTitle();
        resize(1200, 760);
    }

    void refreshTitle()
    {
        const QString modeText = Theme::isDark() ? QStringLiteral("深色") : QStringLiteral("浅色");
        setWindowTitle(QStringLiteral("Velix 启动动画预览 [%1]（单击重播 · T 切换深浅色 · Esc 退出）").arg(modeText));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));

        const QColor surface = Theme::color(QStringLiteral("surfaceBg"));
        const QColor border = Theme::color(QStringLiteral("border"));
        p.setPen(QPen(border, 1.0));
        p.setBrush(surface);

        // 模拟顶栏 + 左侧栏 + 工作台卡片轮廓
        const int topH = 40;
        const int sideW = 240;
        const int pad = 12;
        p.drawRect(QRectF(0, 0, width(), topH));
        p.drawRect(QRectF(0, topH, sideW, height() - topH));

        const qreal gx = sideW + pad;
        const qreal gy = topH + pad;
        const qreal gw = qMax<qreal>(120.0, width() - gx - pad);
        const qreal gh = qMax<qreal>(120.0, height() - gy - pad);
        const qreal cw = (gw - pad) * 0.5;
        const qreal ch = (gh - pad) * 0.5;
        p.drawRoundedRect(QRectF(gx, gy, cw, ch), 8, 8);
        p.drawRoundedRect(QRectF(gx + cw + pad, gy, cw, ch), 8, 8);
        p.drawRoundedRect(QRectF(gx, gy + ch + pad, gw, ch), 8, 8);
    }
};

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication::setOrganizationName(QStringLiteral("Velix"));
    QCoreApplication::setApplicationName(QStringLiteral("VelixHost"));

    QApplication app(argc, argv);
    QApplication::setApplicationVersion(QStringLiteral(VELIX_VERSION));
    Theme::apply(app);

    PreviewWorkbenchWindow window;
    auto *esc = new QShortcut(Qt::Key_Escape, &window);
    QObject::connect(esc, &QShortcut::activated, &window, &QWidget::close);

    // 按 T 键临时预览深色/浅色切换（save=false，不改写用户保存的外观配置）
    auto *toggleTheme = new QShortcut(Qt::Key_T, &window);
    QObject::connect(toggleTheme, &QShortcut::activated, &window, [&window]() {
        Theme::Settings s = Theme::settings();
        s.mode = Theme::isDark() ? Theme::Mode::Light : Theme::Mode::Dark;
        Theme::setSettings(s, false);
        window.refreshTitle();
        window.update();
    });

    auto *splash = new SplashScreen;
    splash->setLoop(true);
    splash->play(&window);

    return QApplication::exec();
}
