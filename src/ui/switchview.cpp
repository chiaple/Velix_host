#include "ui/switchview.h"

#include <QEnterEvent>
#include <QPainter>
#include <QVariantAnimation>

#include "ui/theme.h"

namespace {

// 两个颜色按 t(0 ~ 1)混合：t = 0 是 a，t = 1 是 b
QColor mix(const QColor &a, const QColor &b, double t)
{
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t, a.alphaF() + (b.alphaF() - a.alphaF()) * t);
}

}  // namespace

SwitchView::SwitchView(QWidget *parent)
    : QAbstractButton(parent)
    , m_animation(new QVariantAnimation(this))
{
    setCursor(Qt::PointingHandCursor);
    setFixedSize(48, 26);
    // QVariantAnimation：在一段时间里把一个数从起点平滑地变到终点，每变一次发 valueChanged。
    // 这里让圆钮的位置(0 = 左，1 = 右)在 120 ms 里滑过去，每一步重画一次
    m_animation->setDuration(120);
    m_animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        m_position = value.toDouble();
        update();
    });
    // 切换白天 / 夜间、改颜色后重画(颜色是画的时候现取的)
    connect(Theme::notifier(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
}

void SwitchView::setOn(bool on)
{
    if (on == m_on)
        return;
    m_on = on;
    m_animation->stop();
    if (!isVisible()) {  // 还没显示(刚建好时设初值)：直接到位，不播动画
        m_position = on ? 1.0 : 0.0;
        update();
        return;
    }
    m_animation->setStartValue(m_position);
    m_animation->setEndValue(on ? 1.0 : 0.0);
    m_animation->start();
}

void SwitchView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // 槽：关的时候是按钮底色加一圈边框，开的时候整条变成强调色。滑到一半时两种颜色按位置混合
    const QRectF track = QRectF(rect()).adjusted(1, 1, -1, -1);
    const double radius = track.height() / 2;
    const QColor offFill = Theme::color(QStringLiteral("buttonBg"));
    const QColor onFill = Theme::color(QStringLiteral("accent"));
    const QColor border = underMouse() ? Theme::color(QStringLiteral("buttonHoverBorder"))
                                       : Theme::color(QStringLiteral("strongBorder"));
    painter.setPen(QPen(mix(border, onFill, m_position), 1));
    painter.setBrush(mix(offFill, onFill, m_position));
    painter.drawRoundedRect(track, radius, radius);

    // 圆钮：关的时候是次要文字的灰色，开的时候是强调色上的白色。圆钮离槽边的空隙按高度算
    const double gap = qMax(2.0, track.height() / 8);
    const double knob = track.height() - 2 * gap;
    const double left = track.left() + gap;
    const double right = track.right() - gap - knob;
    const QRectF knobRect(left + (right - left) * m_position, track.top() + gap, knob, knob);
    painter.setPen(Qt::NoPen);
    painter.setBrush(mix(Theme::color(QStringLiteral("mutedText")), Theme::color(QStringLiteral("onAccent")), m_position));
    painter.drawEllipse(knobRect);
}

void SwitchView::enterEvent(QEnterEvent *event)
{
    QAbstractButton::enterEvent(event);
    update();
}

void SwitchView::leaveEvent(QEvent *event)
{
    QAbstractButton::leaveEvent(event);
    update();
}
