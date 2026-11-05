#include "ui/glowbutton.h"

#include <QHelpEvent>
#include <QPainter>
#include <QToolTip>
#include <QPainterPath>
#include <QTimer>
#include <QVariantAnimation>

namespace {

constexpr double kRadius = 6.0;      // 跟 theme.qss 里按钮的 border-radius 一样
constexpr int kGlowWidth = 7;        // 内发光往里渗多深(像素)
constexpr int kBreathMs = 1600;      // 一明一暗一个来回多久

} // namespace

GlowButton::GlowButton(QWidget *parent)
    : QPushButton(parent)
    , m_animation(new QVariantAnimation(this))
    , m_toolTipTimer(new QTimer(this))
{
    // 提示开着：每半秒按 provider 重算一次文字(同一个控件的提示 showText 是原地改字，不会闪)；
    // 提示关了或鼠标移走就停
    m_toolTipTimer->setInterval(500);
    connect(m_toolTipTimer, &QTimer::timeout, this, [this] {
        if (!QToolTip::isVisible() || !underMouse() || !m_toolTipProvider) {
            m_toolTipTimer->stop();
            return;
        }
        QToolTip::showText(m_toolTipPos, m_toolTipProvider(), this);
    });
    // QVariantAnimation：在一段时间里把一个数从起点慢慢变到终点，每变一次发 valueChanged。
    // 这里让亮度 1 → 0.45 → 1 循环，配合 InOutSine 曲线，变化是柔和的，不是一跳一跳的
    m_animation->setDuration(kBreathMs);
    m_animation->setStartValue(1.0);
    m_animation->setKeyValueAt(0.5, 0.45);
    m_animation->setEndValue(1.0);
    m_animation->setEasingCurve(QEasingCurve::InOutSine);
    m_animation->setLoopCount(-1);  // -1：一直循环
    connect(m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        m_breath = value.toDouble();
        update();  // 请求重画，Qt 稍后调 paintEvent
    });
}

void GlowButton::setGlowColor(const QColor &color)
{
    if (color == m_color)
        return;
    m_color = color;
    if (m_color.isValid()) {
        if (m_animation->state() != QAbstractAnimation::Running)
            m_animation->start();
    } else {
        m_animation->stop();
        m_breath = 1.0;
    }
    update();
}

// event()：控件收到的所有事件都先经过这里。ToolTip 事件(鼠标停住一会儿)时自己弹提示
bool GlowButton::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip && m_toolTipProvider) {
        m_toolTipPos = static_cast<QHelpEvent *>(event)->globalPos();
        QToolTip::showText(m_toolTipPos, m_toolTipProvider(), this);
        m_toolTipTimer->start();
        return true;
    }
    return QPushButton::event(event);
}

void GlowButton::paintEvent(QPaintEvent *event)
{
    QPushButton::paintEvent(event);  // 先按样式表画好普通按钮(底色、边框、文字)
    if (!m_color.isValid())
        return;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

    // 内发光：从边上往里画一圈圈圆角矩形，越往里越淡。叠起来就是一层柔和的光晕
    for (int i = 0; i < kGlowWidth; ++i) {
        QColor ring = m_color;
        const double fade = 1.0 - double(i) / kGlowWidth;  // 1 → 0
        ring.setAlphaF(0.32 * fade * fade * m_breath);
        painter.setPen(QPen(ring, 1.0));
        painter.setBrush(Qt::NoBrush);
        const double inset = i + 1.0;
        painter.drawRoundedRect(outer.adjusted(inset, inset, -inset, -inset), qMax(0.0, kRadius - inset),
                                qMax(0.0, kRadius - inset));
    }

    // 边框：换成发光颜色，盖住原来的灰边框
    QColor border = m_color;
    border.setAlphaF(0.55 + 0.45 * m_breath);
    painter.setPen(QPen(border, 1.5));
    painter.drawRoundedRect(outer.adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
}
