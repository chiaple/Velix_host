#include "ui/timelineslider.h"

#include <QEnterEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

#include "ui/theme.h"

namespace {

constexpr double kMinThumb = 24.0;  // 滑块最短多少像素：数据再多也拖得着
constexpr double kInset = 2.0;      // 滑块离滑轨边框的空隙

}  // namespace

TimelineSlider::TimelineSlider(QWidget *parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(14);
    setMouseTracking(true);  // 没按着也收鼠标移动：鼠标在滑块上时滑块亮一点
    connect(Theme::notifier(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));  // 换配色重画
}

void TimelineSlider::setState(double maxBack, double page, double back)
{
    maxBack = qMax(0.0, maxBack);
    page = qMax(1.0, page);
    back = qBound(0.0, back, maxBack);
    // 滑块变化不到 0.25 像素就不重画：数据一直进来时每秒问 60 次，滑块每次只缩一点点，
    // 每次都重画会连带后面的背景一起画(Mac 毛玻璃、高分屏上不便宜)，挤占波形的时间。
    // 0.25 像素抗锯齿以后几乎看不出来，攒够了再画，看着还是连续的
    const double perPixel = (maxBack + page) / qMax(1.0, innerRect().width());
    const double eps = perPixel * 0.25;
    if (std::abs(maxBack - m_maxBack) < eps && std::abs(page - m_page) < eps && std::abs(back - m_back) < eps)
        return;
    m_maxBack = maxBack;
    m_page = page;
    m_back = back;
    setEnabled(m_maxBack > 0.0);  // 数据还不够一屏，没什么好拖的
    update();
}

QRectF TimelineSlider::innerRect() const
{
    return QRectF(rect()).adjusted(kInset + 0.5, kInset + 0.5, -kInset - 0.5, -kInset - 0.5);
}

QRectF TimelineSlider::thumbRect(double back) const
{
    const QRectF inner = innerRect();
    const double span = m_maxBack + m_page;
    const double width = qBound(qMin(kMinThumb, inner.width()), inner.width() * m_page / span, inner.width());
    const double travel = inner.width() - width;
    // 最右是最新(back = 0)，往左是往回翻
    const double ratio = m_maxBack > 0.0 ? (m_maxBack - back) / m_maxBack : 1.0;
    return QRectF(inner.left() + travel * ratio, inner.top(), width, inner.height());
}

double TimelineSlider::backAt(double thumbLeft) const
{
    const QRectF inner = innerRect();
    const double travel = inner.width() - thumbRect(0.0).width();
    if (travel <= 0.0)
        return 0.0;
    const double ratio = qBound(0.0, (thumbLeft - inner.left()) / travel, 1.0);
    return m_maxBack * (1.0 - ratio);
}

void TimelineSlider::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // 滑轨：跟卡片同一种底色和边框
    const QRectF track = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(Theme::color(QStringLiteral("cardBorder")), 1.0));
    painter.setBrush(Theme::color(QStringLiteral("surfaceBg")));
    painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);

    // 滑块：强调色，鼠标放上去 / 拖的时候亮一点，没数据可拖时灰色
    const QRectF thumb = thumbRect(m_dragging ? m_dragBack : m_back);
    const QString color = !isEnabled() ? QStringLiteral("border")
                          : (m_hovered || m_dragging) ? QStringLiteral("accentHover")
                                                      : QStringLiteral("accent");
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::color(color));
    painter.drawRoundedRect(thumb, thumb.height() / 2, thumb.height() / 2);
}

void TimelineSlider::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !isEnabled())
        return;
    const double x = event->position().x();
    const QRectF thumb = thumbRect(m_back);
    if (x >= thumb.left() && x <= thumb.right()) {  // 按在滑块上：开始拖
        m_dragging = true;
        m_grabOffset = x - thumb.left();
        m_dragBack = m_back;
        update();
        return;
    }
    emit paged(x < thumb.left() ? m_page : -m_page);  // 按在滑块左边往更早翻一屏，右边往更新翻
}

void TimelineSlider::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_dragging) {
        const QRectF thumb = thumbRect(m_back);
        const bool over = isEnabled() && event->position().x() >= thumb.left() && event->position().x() <= thumb.right();
        if (over != m_hovered) {
            m_hovered = over;
            update();
        }
        return;
    }
    m_dragBack = backAt(event->position().x() - m_grabOffset);
    update();
    emit dragged(m_dragBack);
}

void TimelineSlider::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_dragging)
        return;
    m_dragging = false;
    m_back = m_dragBack;  // 松手的地方：画面还在往这里滑，滑块先停这儿(TimelineBar 会接着给目标位置)
    update();
    emit released();
}

void TimelineSlider::leaveEvent(QEvent *event)
{
    QWidget::leaveEvent(event);
    m_hovered = false;
    update();
}
