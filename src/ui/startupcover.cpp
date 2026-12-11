#include "ui/startupcover.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QGraphicsOpacityEffect>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QVariantAnimation>

#include "ui/theme.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif

namespace {
constexpr int kSweepMs = 1800;
constexpr int kRevealMs = 420;
constexpr qreal kEdgeWidth = 2.0;
}

void StartupCover::play(QWidget *mainWindow)
{
    if (!mainWindow)
        return;
    // 主窗口还没显示时，macOS 的原生窗口还没按最终标题栏 / 屏幕位置调整，
    // frameGeometry() 可能不是最终值。先透明显示一次，拿到真实 frameGeometry，再隐藏。
    const qreal opacity = mainWindow->windowOpacity();
    mainWindow->setWindowOpacity(0.0);
    mainWindow->show();
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    const QRect frame = mainWindow->geometry();
    mainWindow->hide();
    mainWindow->setWindowOpacity(opacity);

    qreal cornerRadius = 10.0;
#ifdef Q_OS_MACOS
    const qreal nativeRadius = MacWindow::windowCornerRadius(mainWindow);
    if (nativeRadius > 0.0)
        cornerRadius = nativeRadius;
#endif
    auto *cover = new StartupCover(mainWindow, frame, cornerRadius);
    cover->show();
    cover->raise();
    cover->start();
}

StartupCover::StartupCover(QWidget *mainWindow, const QRect &geometry, qreal cornerRadius)
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
    , m_mainWindow(mainWindow)
    , m_cornerRadius(cornerRadius)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_DeleteOnClose);
    setFocusPolicy(Qt::NoFocus);
    setGeometry(geometry);
}

void StartupCover::start()
{
    m_animation = new QVariantAnimation(this);
    m_animation->setStartValue(0.0);
    m_animation->setEndValue(1.0);
    m_animation->setDuration(kSweepMs);
    m_animation->setEasingCurve(QEasingCurve::InOutSine);
    connect(m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        m_progress = value.toReal();
        update();
    });
    connect(m_animation, &QVariantAnimation::finished, this, &StartupCover::beginReveal);
    m_animation->start(QAbstractAnimation::DeleteWhenStopped);
}

void StartupCover::beginReveal()
{
    if (m_revealing || m_finished)
        return;
    m_revealing = true;

    // 先让真正的主窗口出现在覆盖窗口下面，再淡出覆盖窗口：
    // 这样淡出过程中露出的是主窗口，而不是桌面，切换是无缝的。
    if (m_mainWindow) {
        // 主窗口在膜下面从透明淡到原来的不透明度，和膜的淡出同时进行
        const qreal target = m_mainWindow->windowOpacity();
        m_mainWindow->setWindowOpacity(0.0);
        m_mainWindow->show();
        m_mainWindow->raise();
        auto *mainFade = new QPropertyAnimation(m_mainWindow, "windowOpacity", m_mainWindow);
        mainFade->setStartValue(0.0);
        mainFade->setEndValue(target);
        mainFade->setDuration(kRevealMs);
        mainFade->setEasingCurve(QEasingCurve::InOutQuad);
        mainFade->start(QAbstractAnimation::DeleteWhenStopped);
    }
    raise();  // 覆盖窗口仍然压在真正的主窗口上面

    auto *effect = new QGraphicsOpacityEffect(this);
    setGraphicsEffect(effect);
    auto *fade = new QPropertyAnimation(effect, "opacity", this);
    fade->setStartValue(1.0);
    fade->setEndValue(0.0);
    fade->setDuration(kRevealMs);
    connect(fade, &QPropertyAnimation::finished, this, &StartupCover::finish);
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void StartupCover::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    if (m_mainWindow)
        m_mainWindow->activateWindow();
    close();
}

void StartupCover::mousePressEvent(QMouseEvent *event)
{
    Q_UNUSED(event);
    if (m_animation)
        m_animation->stop();
    beginReveal();
}

void StartupCover::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRectF outerRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath windowPath;
    windowPath.addRoundedRect(outerRect, m_cornerRadius, m_cornerRadius);
    painter.fillPath(windowPath, Theme::color(QStringLiteral("windowBg")));

    auto ring = [&](qreal width) {
        QPainterPath inner;
        inner.addRoundedRect(outerRect.adjusted(width, width, -width, -width),
                             qMax<qreal>(0.0, m_cornerRadius - width),
                             qMax<qreal>(0.0, m_cornerRadius - width));
        return windowPath.subtracted(inner);
    };

    const qreal band = qMax<qreal>(90.0, height() * 0.22);
    const qreal y = -band + m_progress * (height() + 2.0 * band);
    const qreal fade = m_progress > 0.75 ? qMax<qreal>(0.0, (1.0 - m_progress) / 0.25) : 1.0;
    auto paintBand = [&](qreal half, double alpha) {
        QLinearGradient gradient(QPointF(0, y - half), QPointF(0, y + half));
        QColor tint(198, 226, 255);
        QColor clear = tint;
        clear.setAlpha(0);
        tint.setAlphaF(alpha * fade);
        gradient.setColorAt(0.0, clear);
        gradient.setColorAt(0.5, tint);
        gradient.setColorAt(1.0, clear);
        painter.fillRect(rect(), gradient);
    };

    painter.save();
    painter.setClipPath(ring(kEdgeWidth));
    paintBand(band * 0.55, 0.88);
    painter.restore();
}
