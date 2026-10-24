#include "ui/splashscreen.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QScreen>
#include <QSequentialAnimationGroup>
#include <QVariantAnimation>

#include <cmath>

namespace {

constexpr int kLogoSize = 280;       // 大 logo 的直径(逻辑像素)
constexpr int kFadeInMs = 650;       // 1. 圆 logo 淡入
constexpr int kHoldMs = 800;         // 2. 停多久
constexpr int kMorphMs = 1200;       // 3. 缩小、飞到左上角、界面展开
constexpr int kTitleFadeMs = 400;    // 4. 标题栏淡入

// 一段 0 → 1 的动画，每一帧把当前值交给 apply。
// QVariantAnimation：按时间算出中间值，自己不改任何属性，值怎么用由 valueChanged 决定。
// 有点像单片机里定时器每次中断算一个新的 PWM 占空比，算出来的数交给谁用是另一回事
QVariantAnimation *ramp(QObject *parent, int ms, QEasingCurve curve, std::function<void(qreal)> apply)
{
    auto *animation = new QVariantAnimation(parent);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);
    animation->setDuration(ms);
    animation->setEasingCurve(curve);
    QObject::connect(animation, &QVariantAnimation::valueChanged, parent,
                     [apply](const QVariant &value) { apply(value.toReal()); });
    return animation;
}

qreal lerp(qreal from, qreal to, qreal t)
{
    return from + (to - from) * t;
}

// 把 logo 裁成圆形。用图片当画刷去画一个圆，圆的边缘是抗锯齿的(直接用裁剪区域边缘会有锯齿)
QImage roundImage(const QPixmap &source)
{
    QImage round(source.size(), QImage::Format_ARGB32_Premultiplied);
    round.setDevicePixelRatio(source.devicePixelRatio());
    round.fill(Qt::transparent);  // 圆外面透明，logo 原图透明的地方也还是透明
    QPainter painter(&round);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    QBrush brush(source.toImage());
    brush.setTransform(QTransform::fromScale(1 / source.devicePixelRatio(), 1 / source.devicePixelRatio()));
    painter.setBrush(brush);
    const QSizeF size = source.deviceIndependentSize();
    painter.drawEllipse(QRectF(QPointF(0, 0), size));
    return round;
}

} // namespace

SplashScreen::SplashScreen(QWidget *parent)
    : QWidget(parent)
{
    // 无边框、透明背景、在最上面；SplashScreen 类型的窗口不会在 Dock / 任务栏里多出一个图标
    setWindowFlags(Qt::SplashScreen | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("点一下跳过"));
}

void SplashScreen::play(QWidget *mainWindow)
{
    m_mainWindow = mainWindow;
    prepare();
    if (m_snapshot.isNull()) {  // 截不到图：不放动画
        mainWindow->show();
        deleteLater();
        return;
    }
    show();
    raise();

    m_animation = new QSequentialAnimationGroup(this);
    m_animation->addAnimation(ramp(this, kFadeInMs, QEasingCurve::OutCubic, [this](qreal t) {
        m_logoOpacity = t;
        update();
    }));
    m_animation->addPause(kHoldMs);
    m_animation->addAnimation(ramp(this, kMorphMs, QEasingCurve::InOutCubic, [this](qreal t) {
        m_progress = t;
        update();
    }));
    connect(m_animation, &QAbstractAnimation::finished, this, &SplashScreen::showTitleBar);
    m_animation->start();
}

void SplashScreen::prepare()
{
    QWidget *window = m_mainWindow;
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!window || !screen)
        return;

    // 第一次运行没有记下的位置：放在屏幕正中(平时由系统在 show 的时候摆，这里要提前知道位置)
    if (!window->testAttribute(Qt::WA_Moved)) {
        QRect area(QPoint(0, 0), window->size());
        area.moveCenter(screen->availableGeometry().center());
        window->move(area.topLeft());
    }
    if (QScreen *at = QGuiApplication::screenAt(window->geometry().center()))
        screen = at;

    // 拍截图：WA_DontShowOnScreen 让窗口"显示"一下(布局、样式都算好)但不真的出现在屏幕上
    window->setAttribute(Qt::WA_DontShowOnScreen, true);
    window->show();
    // 先把排着队的事都做完再拍：布局要等事件循环跑一下才算好，
    // 主窗口还有用 singleShot(0) 推迟的事(恢复侧边栏宽度)，不等的话截图跟真窗口对不上
    for (int i = 0; i < 3; ++i)
        QCoreApplication::processEvents();
    const QPixmap shot = window->grab();
    QRect logoGlobal;
    if (auto *logo = window->findChild<QLabel *>(QStringLiteral("brandLogo")))
        logoGlobal = QRect(logo->mapTo(window, QPoint(0, 0)) + window->geometry().topLeft(), logo->size());
    window->hide();
    window->setAttribute(Qt::WA_DontShowOnScreen, false);
    if (shot.isNull() || logoGlobal.isEmpty())
        return;
    m_snapshot = shot.toImage();

    // 动画层盖住整块屏幕(去掉菜单栏、任务栏)，所有坐标都换成动画层自己的
    const QRect area = screen->availableGeometry();
    setGeometry(area);
    m_client = window->geometry().translated(-area.topLeft());
    m_logoEnd = QRectF(logoGlobal.translated(-area.topLeft()));
    const qreal size = qMin<qreal>(kLogoSize, qMin(m_client.width(), m_client.height()) * 0.6);
    m_logoStart = QRectF(0, 0, size, size);
    m_logoStart.moveCenter(QRectF(m_client).center());

    const qreal dpr = screen->devicePixelRatio();
    m_roundLogo = roundImage(QIcon(QStringLiteral(":/icon/source.png")).pixmap(QSize(kLogoSize, kLogoSize), dpr));
}

QRectF SplashScreen::logoRect() const
{
    return QRectF(lerp(m_logoStart.x(), m_logoEnd.x(), m_progress), lerp(m_logoStart.y(), m_logoEnd.y(), m_progress),
                  lerp(m_logoStart.width(), m_logoEnd.width(), m_progress),
                  lerp(m_logoStart.height(), m_logoEnd.height(), m_progress));
}

void SplashScreen::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    const QRectF logo = logoRect();

    // 界面：以 logo 中心为圆心，露出截图的一个圆。半径从 logo 那么大一直长到盖住整个内容区
    if (m_progress > 0 || m_revealed) {
        const QPointF center = logo.center();
        qreal farthest = 0;  // 圆心到内容区最远的角有多远，半径长到这么大就全露出来了
        for (const QPointF corner : {QPointF(m_client.topLeft()), QPointF(m_client.topRight()),
                                     QPointF(m_client.bottomLeft()), QPointF(m_client.bottomRight())}) {
            farthest = qMax(farthest, std::hypot(corner.x() - center.x(), corner.y() - center.y()));
        }
        // 从 0 开始长，前 15% 的进度里截图慢慢显出来：logo 原图有透明的地方，
        // 一开始就整块露出界面的话 logo 会突然变暗、跳一下
        const qreal radius = m_revealed ? farthest + 2 : lerp(0, farthest + 2, m_progress);
        const qreal reveal = m_revealed ? 1.0 : qMin<qreal>(1.0, m_progress / 0.15);

        // 截图当画刷，画一个圆(边缘抗锯齿)，再用内容区的矩形裁掉圆伸出去的部分
        QBrush brush(m_snapshot);
        const qreal dpr = m_snapshot.devicePixelRatio();
        brush.setTransform(QTransform::fromTranslate(m_client.x(), m_client.y()).scale(1 / dpr, 1 / dpr));
        painter.save();
        painter.setOpacity(reveal);
        painter.setClipRect(m_client);
        painter.setPen(Qt::NoPen);
        painter.setBrush(brush);
        painter.drawEllipse(center, radius, radius);
        painter.restore();
    }

    // 圆 logo 盖在最上面。快到终点时慢慢变透明，露出截图里工具栏那个原样的小 logo
    if (!m_revealed) {
        const qreal fadeOut = m_progress < 0.7 ? 1.0 : 1.0 - (m_progress - 0.7) / 0.3;
        painter.setOpacity(m_logoOpacity * fadeOut);
        painter.drawImage(logo, m_roundLogo);
    }
}

void SplashScreen::mousePressEvent(QMouseEvent *)
{
    showTitleBar();  // 跳过：直接把界面整个露出来，进第 4 段
}

void SplashScreen::showTitleBar()
{
    if (m_titleStarted || !m_mainWindow)
        return;
    m_titleStarted = true;
    if (m_animation)
        m_animation->stop();
    m_revealed = true;
    m_progress = 1;
    update();

    // 真窗口从全透明淡入。动画层还在它上面、内容区画着同样的截图，所以只看得出标题栏在变
    QWidget *window = m_mainWindow;
    window->setWindowOpacity(0.0);
    window->show();
    window->activateWindow();
    raise();  // 动画层留在真窗口上面

    // 真窗口(还是全透明的)再拍一张，换掉动画层上的截图：焦点框、系统摆窗口时的位置微调
    // 这些只有真显示了才有，换成这张，动画层撤掉时跟真窗口一模一样，不会跳
    QCoreApplication::processEvents();
    const QPixmap shot = window->grab();
    if (!shot.isNull()) {
        m_snapshot = shot.toImage();
        m_client = window->geometry().translated(-geometry().topLeft());
        repaint();
    }
    auto *fade = new QPropertyAnimation(window, "windowOpacity", this);
    fade->setStartValue(0.0);
    fade->setEndValue(1.0);
    fade->setDuration(kTitleFadeMs);
    connect(fade, &QPropertyAnimation::finished, this, &SplashScreen::finish);
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void SplashScreen::finish()
{
    if (m_mainWindow)
        m_mainWindow->setWindowOpacity(1.0);
    hide();
    deleteLater();  // 动画层用完了
}
