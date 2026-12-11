#include "ui/windowglow.h"

#include <QGraphicsOpacityEffect>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QTimer>
#include <QVariantAnimation>

#include "ui/theme.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif

namespace {

constexpr int kDurationMs = 1800;  // 整道扫过去要多久
constexpr qreal kCornerRadius = 10.0;  // 窗口圆角(Windows 11 原生窗口就是这个量级)
constexpr qreal kGlowWidth = 14.0;     // 往里渗的柔光多宽
constexpr qreal kEdgeWidth = 3.5;      // 最亮的那一道边多宽

} // namespace

WindowGlowOverlay::WindowGlowOverlay(QWidget *window)
    : QWidget(window)
    , m_window(window)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setGeometry(window->rect());
}

WindowGlowOverlay::~WindowGlowOverlay()
{
#ifdef Q_OS_MACOS
    if (m_coverContent && m_window)
        MacWindow::setTrafficLightsHidden(m_window, false);
#endif
}

void WindowGlowOverlay::sweep(QWidget *window, bool coverContent)
{
    if (!window)
        return;
    auto *overlay = new WindowGlowOverlay(window);
    overlay->m_coverContent = coverContent;
    if (coverContent) {
        overlay->setAttribute(Qt::WA_OpaquePaintEvent);
#ifdef Q_OS_MACOS
        MacWindow::setTrafficLightsHidden(window, true);
#endif
    }
    overlay->show();
    overlay->raise();
    overlay->start();
}

void WindowGlowOverlay::start()
{
    auto *animation = new QVariantAnimation(this);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);
    animation->setDuration(kDurationMs);
    animation->setEasingCurve(QEasingCurve::InOutSine);
    connect(animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        m_progress = value.toReal();
        update();
    });
    // 扫光期间持续置顶：启动过程中还会有控件显示 / 恢复，后显示的子控件可能盖到幕布上面
    auto *raiseTimer = new QTimer(this);
    raiseTimer->setInterval(30);
    connect(raiseTimer, &QTimer::timeout, this, [this] { raise(); });
    raiseTimer->start();

    connect(animation, &QVariantAnimation::finished, this, [this, raiseTimer] {
        raiseTimer->stop();
        // 扫光结束后，幕布再淡出一小段，避免界面突然跳出来
        if (!m_coverContent) {
            deleteLater();
            return;
        }
        auto *effect = new QGraphicsOpacityEffect(this);
        setGraphicsEffect(effect);
        auto *fadeOut = new QPropertyAnimation(effect, "opacity", this);
        fadeOut->setStartValue(1.0);
        fadeOut->setEndValue(0.0);
        fadeOut->setDuration(220);
        connect(fadeOut, &QPropertyAnimation::finished, this, [this] {
#ifdef Q_OS_MACOS
            if (m_window)
                MacWindow::setTrafficLightsHidden(m_window, false);
#endif
            deleteLater();
        });
        fadeOut->start(QAbstractAnimation::DeleteWhenStopped);
    });
    animation->start(QAbstractAnimation::DeleteWhenStopped);
    update();
}

void WindowGlowOverlay::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // 启动幕布：扫光期间挡住主窗口内容，扫完再淡出。
    // 以后启动动画可以画在这里。
    if (m_coverContent)
        painter.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));

    // 窗口边上的那一圈：外框减去往里缩 width 的内框
    const QRectF outerRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    auto ring = [&](qreal width) {
        QPainterPath outer;
        outer.addRoundedRect(outerRect, kCornerRadius, kCornerRadius);
        QPainterPath inner;
        inner.addRoundedRect(outerRect.adjusted(width, width, -width, -width),
                             qMax<qreal>(0.0, kCornerRadius - width), qMax<qreal>(0.0, kCornerRadius - width));
        return outer.subtracted(inner);
    };

    // 亮带从顶部中间往下扫到底边中间；最后四分之一淡出
    const qreal band = qMax<qreal>(90.0, height() * 0.22);
    const qreal y = -band + m_progress * (height() + 2.0 * band);
    const qreal fade = m_progress > 0.75 ? qMax<qreal>(0.0, (1.0 - m_progress) / 0.25) : 1.0;
    auto paintBand = [&](qreal half, double alpha) {
        QLinearGradient gradient(QPointF(0, y - half), QPointF(0, y + half));
        QColor tint(198, 226, 255);  // 淡淡的蓝白，比主题色亮一点，像一道光
        QColor clear = tint;
        clear.setAlpha(0);
        tint.setAlphaF(alpha * fade);
        gradient.setColorAt(0.0, clear);
        gradient.setColorAt(0.5, tint);
        gradient.setColorAt(1.0, clear);
        painter.fillRect(rect(), gradient);
    };

    QColor edge = Theme::color(QStringLiteral("accent"));
    edge.setAlphaF(0.12 * fade);
    painter.save();
    painter.setClipPath(ring(kGlowWidth));
    painter.fillRect(rect(), edge);
    paintBand(band, 0.22);  // 往里渗的柔光
    painter.restore();

    painter.save();
    painter.setClipPath(ring(kEdgeWidth));
    paintBand(band * 0.55, 0.88);  // 最亮的那一道边
    painter.restore();
}
