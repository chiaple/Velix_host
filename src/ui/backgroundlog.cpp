#include "ui/backgroundlog.h"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>

#include "ui/screenstyle.h"
#include "ui/theme.h"

namespace {

constexpr int kMaxLines = 400;

// 标记的颜色跟命令行一样
QColor markerColor(const QString &marker)
{
    if (marker == QStringLiteral("←"))
        return Theme::color(QStringLiteral("consoleReceived"));
    if (marker == QStringLiteral("→"))
        return Theme::color(QStringLiteral("consoleSent"));
    if (marker == QStringLiteral("⚙"))
        return Theme::color(QStringLiteral("automationLog"));
    return Theme::color(QStringLiteral("infoLog"));
}

}  // namespace

BackgroundLog::BackgroundLog(QObject *parent)
    : QObject(parent)
{
    m_throttle.setSingleShot(true);
    m_throttle.setInterval(100);
    connect(&m_throttle, &QTimer::timeout, this, &BackgroundLog::changed);
}

void BackgroundLog::append(const QString &marker, const QString &text)
{
    const QDateTime now = QDateTime::currentDateTime();
    // 一条里有换行(设备一次发了几行)：拆开，各占一行
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty())
            m_lines.push_back({now, marker, trimmed});
    }
    while (int(m_lines.size()) > kMaxLines)
        m_lines.pop_front();
    if (!m_throttle.isActive())
        m_throttle.start();
}

void BackgroundLog::clear()
{
    m_lines.clear();
    emit changed();
}

void BackgroundLog::paint(QPainter &painter, const QRect &area, bool detailed, int opacityPercent) const
{
    if (m_lines.empty() || area.isEmpty())
        return;
    const QFont font = ScreenStyle::font(13);
    const QFontMetricsF metrics(font);
    const double lineHeight = metrics.height() * 1.45;
    const double left = area.left() + 24;
    const double width = area.width() - 48;
    const int visible = std::max(1, int((area.height() - 24) / lineHeight));
    const double strength = std::clamp(opacityPercent, 1, 100) / 100.0;
    const QColor text = Theme::color(QStringLiteral("text"));
    const QString timeWidth = QStringLiteral("00:00:00.000  ");

    painter.save();
    painter.setFont(font);
    double y = area.bottom() - 12 - lineHeight;
    int drawn = 0;
    // 从最新的往上画，简化模式跳过发出的
    for (auto it = m_lines.rbegin(); it != m_lines.rend() && drawn < visible; ++it) {
        if (!detailed && it->marker == QStringLiteral("→"))
            continue;
        // 最新的最清楚，往上越旧越淡(到最上面剩三成)
        const double fade = strength * (1.0 - 0.7 * double(drawn) / visible);
        double x = left;
        if (detailed) {
            QColor time = text;
            time.setAlphaF(float(fade * 0.6));
            painter.setPen(time);
            painter.drawText(QPointF(x, y + metrics.ascent()), it->time.toString(QStringLiteral("hh:mm:ss.zzz")));
            x += metrics.horizontalAdvance(timeWidth);
            QColor mark = markerColor(it->marker);
            mark.setAlphaF(float(fade));
            painter.setPen(mark);
            painter.drawText(QPointF(x, y + metrics.ascent()), it->marker);
            x += metrics.horizontalAdvance(QStringLiteral("←  "));
        }
        QColor color = detailed ? text : markerColor(it->marker).lighter(130);
        color.setAlphaF(float(fade));
        painter.setPen(color);
        painter.drawText(QPointF(x, y + metrics.ascent()),
                         metrics.elidedText(it->text, Qt::ElideRight, left + width - x));
        y -= lineHeight;
        ++drawn;
    }
    painter.restore();
}
