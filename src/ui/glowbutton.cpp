#include "ui/glowbutton.h"

#include <QHelpEvent>
#include <QPainter>
#include <QToolTip>
#include <QPainterPath>
#include <QTimer>

#include "ui/glowfader.h"

namespace {

constexpr double kRadius = 6.0;      // 跟 theme.qss 里按钮的 border-radius 一样
constexpr int kGlowWidth = 7;        // 内发光往里渗多深(像素)

} // namespace

GlowButton::GlowButton(QWidget *parent)
    : QPushButton(parent)
    , m_glow(new GlowFader(this))
    , m_toolTipTimer(new QTimer(this))
{
    connect(m_glow, &GlowFader::changed, this, qOverload<>(&QWidget::update));  // 亮度变了就重画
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
}

void GlowButton::setGlowColor(const QColor &color)
{
    m_glow->setTarget(color, true);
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
    if (!m_glow->isOn())
        return;
    const QColor color = m_glow->color();
    const double level = m_glow->level();            // 开灯程度：亮起 / 熄灭时渐变
    const double brightness = m_glow->brightness();  // 再乘上呼吸

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

    // 内发光：从边上往里画一圈圈圆角矩形，越往里越淡。叠起来就是一层柔和的光晕
    for (int i = 0; i < kGlowWidth; ++i) {
        QColor ring = color;
        const double fade = 1.0 - double(i) / kGlowWidth;  // 1 → 0
        ring.setAlphaF(float(0.32 * fade * fade * brightness));
        painter.setPen(QPen(ring, 1.0));
        painter.setBrush(Qt::NoBrush);
        const double inset = i + 1.0;
        painter.drawRoundedRect(outer.adjusted(inset, inset, -inset, -inset), qMax(0.0, kRadius - inset),
                                qMax(0.0, kRadius - inset));
    }

    // 边框：换成发光颜色，盖住原来的灰边框
    QColor border = color;
    border.setAlphaF(float(0.55 * level + 0.45 * brightness));
    painter.setPen(QPen(border, 1.5));
    painter.drawRoundedRect(outer.adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
}
