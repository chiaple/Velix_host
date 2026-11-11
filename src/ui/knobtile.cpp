#include "ui/knobtile.h"

#include <QMouseEvent>
#include <QPainter>

#include <cmath>

#include "ui/theme.h"

namespace {

// 圆弧从左下(225°)顺时针转到右下(-45°)，一共 270°；下面留 90° 的缺口。角度按数学上的方向：0° 朝右，逆时针为正
constexpr double kStartDegrees = 225.0;
constexpr double kSweepDegrees = 270.0;
constexpr double kPi = 3.14159265358979323846;

} // namespace

KnobView::KnobView(QWidget *parent)
    : QAbstractSlider(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

QRectF KnobView::dialRect() const
{
    const double side = std::min(width(), height()) - 8.0;  // 四周留 4 像素，圆弧的线宽不会被裁掉
    return QRectF((width() - side) / 2.0, (height() - side) / 2.0, side, side);
}

int KnobView::positionAt(const QPointF &pos) const
{
    const QPointF centre = dialRect().center();
    // 屏幕的 y 朝下，取负变成数学上的方向
    double degrees = std::atan2(-(pos.y() - centre.y()), pos.x() - centre.x()) * 180.0 / kPi;
    // 从起点顺时针转过了多少度(0 ~ 360)
    double turned = std::fmod(kStartDegrees - degrees + 720.0, 360.0);
    if (turned > kSweepDegrees) {
        // 在缺口里：靠哪头近就算哪头，但只在已经贴着那一头时才认，不然从最小一下跳到最大
        const bool nearStart = turned > kSweepDegrees + (360.0 - kSweepDegrees) / 2.0;
        const int edge = nearStart ? minimum() : maximum();
        const int span = maximum() - minimum();
        return std::abs(sliderPosition() - edge) <= span / 4 ? edge : -1;
    }
    return minimum() + int(std::lround(turned / kSweepDegrees * double(maximum() - minimum())));
}

void KnobView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QAbstractSlider::mousePressEvent(event);
        return;
    }
    setSliderDown(true);  // 「正在拖」：滑条控件靠它决定松手才发还是边拖边发
    const int position = positionAt(event->position());
    if (position >= 0)
        setSliderPosition(position);
    event->accept();
}

void KnobView::mouseMoveEvent(QMouseEvent *event)
{
    if (!isSliderDown())
        return;
    const int position = positionAt(event->position());
    // 一下转过半圈以上：是鼠标从最大那头越过缺口到了最小那头(或者反过来)，不跟过去
    if (position >= 0 && std::abs(position - sliderPosition()) <= (maximum() - minimum()) / 2 + 1)
        setSliderPosition(position);
}

void KnobView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && isSliderDown())
        setSliderDown(false);  // 会发 sliderReleased
}

void KnobView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF dial = dialRect();
    if (dial.width() < 12)
        return;
    const double thickness = qBound(3.0, dial.width() * 0.09, 8.0);
    const QRectF arc = dial.adjusted(thickness / 2, thickness / 2, -thickness / 2, -thickness / 2);
    const double ratio = maximum() > minimum() ? double(sliderPosition() - minimum()) / double(maximum() - minimum())
                                               : 0.0;

    // drawArc 的角度单位是 1/16 度，正数逆时针；我们是顺时针转，所以张角取负
    QPen track(Theme::color(QStringLiteral("border")), thickness, Qt::SolidLine, Qt::RoundCap);
    painter.setPen(track);
    painter.drawArc(arc, int(kStartDegrees * 16), int(-kSweepDegrees * 16));
    QColor accent = Theme::color(QStringLiteral("accent"));
    if (!isEnabled())
        accent = Theme::color(QStringLiteral("disabledText"));
    if (ratio > 0.0) {
        painter.setPen(QPen(accent, thickness, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(arc, int(kStartDegrees * 16), int(-kSweepDegrees * ratio * 16));
    }

    // 指着现在位置的圆点：在圆弧里面一圈，有焦点(点过，滚轮和方向键能用)时外面多一圈淡的强调色
    const double radians = (kStartDegrees - kSweepDegrees * ratio) * kPi / 180.0;
    const double radius = arc.width() / 2.0 - thickness * 1.6;
    const QPointF dot(dial.center().x() + radius * std::cos(radians), dial.center().y() - radius * std::sin(radians));
    painter.setPen(Qt::NoPen);
    if (hasFocus()) {
        QColor halo = accent;
        halo.setAlphaF(0.25f);
        painter.setBrush(halo);
        painter.drawEllipse(dot, thickness * 1.1, thickness * 1.1);
    }
    painter.setBrush(Theme::color(QStringLiteral("text")));
    painter.drawEllipse(dot, thickness * 0.55, thickness * 0.55);
}

KnobTile::KnobTile(const QString &title, CommandStore *commands, QWidget *parent)
    : SliderTile(title, commands, new KnobView, true, parent)
{
}
