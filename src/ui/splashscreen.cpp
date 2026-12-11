#include "ui/splashscreen.h"

#include <QGuiApplication>
#include <QIcon>
#include <QLabel>
#include <QPauseAnimation>
#include <QPropertyAnimation>
#include <QScreen>
#include <QSequentialAnimationGroup>
#include <QVBoxLayout>

#include "ui/windowglow.h"

namespace {

constexpr int kLogoSize = 320;      // logo 显示多大(逻辑像素，Retina 屏会自动取 2 倍的图)
constexpr int kFadeInMs = 450;      // logo 淡入
constexpr int kHoldMs = 900;        // 停多久
constexpr int kFadeOutMs = 450;     // logo 淡出
constexpr int kMainFadeInMs = 350;  // 主窗口淡入

// 让一个窗口的不透明度从 from 变到 to。
// QPropertyAnimation：按时间一点点改对象的某个属性(这里是 windowOpacity，0 全透明、1 不透明)，
// 有点像单片机里用定时器中断一步步改 PWM 占空比做呼吸灯
QPropertyAnimation *fade(QWidget *window, double from, double to, int ms)
{
    auto *animation = new QPropertyAnimation(window, "windowOpacity");
    animation->setStartValue(from);
    animation->setEndValue(to);
    animation->setDuration(ms);
    animation->setEasingCurve(QEasingCurve::InOutQuad);  // 两头慢中间快，看着顺
    return animation;
}

} // namespace

SplashScreen::SplashScreen(QWidget *parent)
    : QWidget(parent)
{
    // 无边框、透明背景、显示在最上面；SplashScreen 类型的窗口不会在 Dock / 任务栏里多出一个图标
    setWindowFlags(Qt::SplashScreen | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("单击跳过"));

    auto *logo = new QLabel(this);
    // 原图 400×400，按屏幕像素密度取图，缩小显示不会糊
    logo->setPixmap(QIcon(QStringLiteral(":/icon/source.png")).pixmap(QSize(kLogoSize, kLogoSize), devicePixelRatioF()));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(logo);
    adjustSize();
}

void SplashScreen::play(QWidget *mainWindow)
{
    m_mainWindow = mainWindow;

    // 放在主屏幕正中间
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        QRect area(QPoint(0, 0), size());
        area.moveCenter(screen->availableGeometry().center());
        move(area.topLeft());
    }
    setWindowOpacity(0.0);
    show();

    // 依次播放：淡入、停一会儿、淡出。QSequentialAnimationGroup 是"排队"的动画，一个放完放下一个
    m_animation = new QSequentialAnimationGroup(this);
    m_animation->addAnimation(fade(this, 0.0, 1.0, kFadeInMs));
    m_animation->addPause(kHoldMs);
    m_animation->addAnimation(fade(this, 1.0, 0.0, kFadeOutMs));
    connect(m_animation, &QSequentialAnimationGroup::finished, this, &SplashScreen::finish);
    m_animation->start();
}

void SplashScreen::mousePressEvent(QMouseEvent *)
{
    // 跳过：停掉排队的动画，从现在的透明度直接淡出
    if (!m_animation || m_finished)
        return;
    m_animation->stop();
    QPropertyAnimation *out = fade(this, windowOpacity(), 0.0, 200);
    connect(out, &QPropertyAnimation::finished, this, &SplashScreen::finish);
    out->start(QAbstractAnimation::DeleteWhenStopped);
}

void SplashScreen::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    hide();

    if (m_mainWindow) {
        // 淡入到主窗口原来的透明度，不是固定淡到 1(主窗口要是事先设成了半透明，固定淡到 1 会把它盖掉)
        const qreal target = m_mainWindow->windowOpacity();
        m_mainWindow->setWindowOpacity(0.0);
        m_mainWindow->show();
        // 动画挂在主窗口上，跟着主窗口活；放完自己删掉(DeleteWhenStopped)
        fade(m_mainWindow, 0.0, target, kMainFadeInMs)->start(QAbstractAnimation::DeleteWhenStopped);
        // 淡入的同时，沿着窗口边缘从左往右扫一道轮廓光
        WindowGlowOverlay::sweep(m_mainWindow, true);
    }
    deleteLater();  // 启动画面用完了
}
