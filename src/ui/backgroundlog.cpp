#include "ui/backgroundlog.h"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>
#include <cmath>

#include "ui/screenstyle.h"
#include "ui/theme.h"

namespace {

constexpr int kMaxLines = 400;
constexpr double kCharMs = 14.0;     // 打字机：一个字多少毫秒
constexpr double kMaxTypeMs = 450.0; // 一行最多打这么久，长的一行打得快一点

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

// 黑客风格的标签：收到 RX ▸、发出 TX ◂、自动化 AUTO、提示 SYS
QString hackerTag(const QString &marker)
{
    if (marker == QStringLiteral("←"))
        return QStringLiteral("RX ▸");
    if (marker == QStringLiteral("→"))
        return QStringLiteral("TX ◂");
    if (marker == QStringLiteral("⚙"))
        return QStringLiteral("AUTO");
    if (marker == QLatin1String("APP")) return QStringLiteral("APP ");
    return QStringLiteral("SYS ");
}

QColor withAlpha(QColor color, double alpha)
{
    color.setAlphaF(float(std::clamp(alpha, 0.0, 1.0)));
    return color;
}

}  // namespace

BackgroundLog::BackgroundLog(QObject *parent)
    : QObject(parent)
{
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this] {
        m_raster = QImage();
        ++m_revision;
    });
    m_clock.start();
    m_throttle.setSingleShot(true);
    m_throttle.setInterval(100);
    connect(&m_throttle, &QTimer::timeout, this, [this] {
        ++m_revision;
        emit changed();
    });
    m_typing.setInterval(40);
    connect(&m_typing, &QTimer::timeout, this, [this] {
        ++m_revision;
        emit animationChanged();
        // 最新的几行都打完了就停
        if (std::none_of(m_lines.begin(), m_lines.end(), [this](const Line &line) { return typedRatio(line) < 1.0; }))
            m_typing.stop();
    });
    m_blink.setInterval(530);
    connect(&m_blink, &QTimer::timeout, this, [this] {
        m_cursorOn = !m_cursorOn;
        if (!m_typing.isActive()) {  // 打字时本来就在重画
            ++m_revision;
            emit animationChanged();
        }
    });
}

void BackgroundLog::setAnimated(bool animated)
{
    if (animated == m_animated)
        return;
    m_animated = animated;
    ++m_revision;
    ++m_contentRevision;
    if (animated) {
        m_blink.start();
        if (std::any_of(m_lines.begin(), m_lines.end(), [this](const Line &line) { return typedRatio(line) < 1.0; }))
            m_typing.start();
    } else {
        m_blink.stop();
        m_typing.stop();
    }
}

void BackgroundLog::append(const QString &marker, const QString &text)
{
    appendAt(marker, text, QDateTime::currentDateTime());
}

void BackgroundLog::appendAt(const QString &marker, const QString &text, const QDateTime &time)
{
    ++m_contentRevision;
    const qint64 elapsed = qMax<qint64>(0, m_clock.elapsed() - time.msecsTo(QDateTime::currentDateTime()));
    // 一条里有换行(设备一次发了几行)：拆开，各占一行
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            const auto at = std::upper_bound(m_lines.begin(), m_lines.end(), time,
                [](const QDateTime &value, const Line &line) { return value < line.time; });
            m_lines.insert(at, {time, elapsed, marker, trimmed, ++m_nextId});
        }
    }
    while (int(m_lines.size()) > kMaxLines)
        m_lines.pop_front();
    if (m_animated) {
        m_cursorOn = true;
        if (!m_typing.isActive())
            m_typing.start();
    } else if (!m_throttle.isActive()) {
        m_throttle.start();
    }
}

void BackgroundLog::setAllLogs(bool on)
{
    setSource(on ? QStringLiteral("all") : QStringLiteral("traffic"));
}
void BackgroundLog::setSource(const QString &source)
{
    if (m_source == source) return;
    m_source = source;
    ++m_revision;
    ++m_contentRevision;
    emit changed();
}
bool BackgroundLog::sourceMatches(const QString &marker, const QString &source, bool detailed)
{
    if (source == QLatin1String("all")) return marker != QStringLiteral("•");
    if (source != QLatin1String("traffic")) return marker == source;
    return marker != QLatin1String("APP") && (detailed || marker != QStringLiteral("→"));
}
bool BackgroundLog::accepts(const Line &line, bool detailed) const
{
    return sourceMatches(line.marker, m_source, detailed);
}
QString BackgroundLog::formatRecord(const Record &record, bool detailed, bool hacker)
{
    if (!hacker)
        return detailed ? record.time.toString(QStringLiteral("hh:mm:ss.zzz  ")) + record.marker + QStringLiteral("  ") + record.text
                        : record.text;
    QString text = QStringLiteral("[%1] %2  ")
        .arg(record.elapsedMs / 1000.0, 9, 'f', 3).arg(hackerTag(record.marker)) + record.text;
    if (detailed) {
        const auto bytes = record.text.toUtf8();
        text += QStringLiteral("    ") + QString::fromLatin1(bytes.left(16).toHex(' ').toUpper());
        if (bytes.size() > 16) text += QStringLiteral(" …");
    }
    return text;
}
QList<BackgroundLog::Record> BackgroundLog::records() const
{
    return QList<Record>(m_lines.begin(), m_lines.end());
}
QStringList BackgroundLog::visibleLines(bool detailed) const
{
    QStringList result;
    for (const auto &line : m_lines)
        if (accepts(line, detailed)) result.append(line.text);
    return result;
}
void BackgroundLog::appendRuntime(quint64 sequence, const QDateTime &time, const QString &text)
{
    if (m_runtimeSeen.contains(sequence)) return;
    m_runtimeSeen.insert(sequence);
    m_runtimeOrder.push_back(sequence);
    while (m_runtimeOrder.size() > 800) {
        m_runtimeSeen.remove(m_runtimeOrder.front());
        m_runtimeOrder.pop_front();
    }
    appendAt(QStringLiteral("APP"), text, time);
}

void BackgroundLog::clear()
{
    m_lines.clear();
    ++m_revision;
    ++m_contentRevision;
    emit changed();
}

double BackgroundLog::typedRatio(const Line &line) const
{
    if (!m_animated)
        return 1.0;
    const double duration = std::min(kMaxTypeMs, line.text.size() * kCharMs);
    if (duration <= 0)
        return 1.0;
    return std::clamp((m_clock.elapsed() - line.elapsedMs) / duration, 0.0, 1.0);
}

QRegion BackgroundLog::repaintRegion(const QRect &area, bool detailed, bool hacker, bool animationOnly) const
{
    const QFontMetricsF metrics(ScreenStyle::font(13));
    const double lineHeight = metrics.height() * (hacker ? 1.35 : 1.45);
    const int visible = std::max(1, int((area.height() - 24) / lineHeight));
    double y = area.bottom() - 12 - lineHeight;
    QRegion region;
    int drawn = 0;
    for (auto it = m_lines.rbegin(); it != m_lines.rend() && drawn < visible; ++it) {
        if (!accepts(*it, detailed)) continue;
        if (!animationOnly || drawn == 0 || typedRatio(*it) < 1.0)
            region += QRect(area.left(), int(std::floor(y)) - 2, area.width(), int(std::ceil(lineHeight)) + 4);
        y -= lineHeight;
        ++drawn;
    }
    return region.intersected(area);
}

void BackgroundLog::paint(QPainter &painter, const QRect &area, bool detailed, int opacityPercent, bool hacker, bool focused) const
{
    if (m_lines.empty() || area.isEmpty())
        return;
    const qreal dpr = painter.device()->devicePixelRatioF();
    bool reset = m_raster.isNull() || m_rasterArea != area || m_raster.devicePixelRatio() != dpr
        || m_rasterDetailed != detailed || m_rasterHacker != hacker || m_rasterFocused != focused
        || m_rasterOpacity != opacityPercent;
    if (reset || m_rasterRevision != m_revision) {
        const QRect bounds = repaintRegion(area, detailed, hacker).boundingRect();
        if (bounds.isEmpty()) {
            m_raster = QImage();
            m_previousAnimation = QRegion();
            return;
        }
        reset = reset || m_rasterBounds != bounds;
        QRegion dirty;
        const QRegion animation = repaintRegion(area, detailed, hacker, true);
        if (reset || m_rasterContentRevision != m_contentRevision) {
            // 一条新记录会让整列上移；动画只改变尚未打完的行和末尾光标。
            dirty = area;
        } else {
            dirty = animation.united(m_previousAnimation);
        }
        if (reset) {
            // 缓存原点对齐物理像素，125%/150% 缩放时合成也不二次重采样文字。
            m_rasterOrigin = QPointF(std::floor(bounds.left() * dpr) / dpr, std::floor(bounds.top() * dpr) / dpr);
            m_raster = QImage(QSize(int(std::ceil((bounds.right() + 1 - m_rasterOrigin.x()) * dpr)),
                                   int(std::ceil((bounds.bottom() + 1 - m_rasterOrigin.y()) * dpr))),
                              QImage::Format_ARGB32_Premultiplied);
            m_raster.setDevicePixelRatio(dpr);
            m_raster.fill(Qt::transparent);
        }
        QPainter cached(&m_raster);
        cached.setRenderHints(painter.renderHints());
        cached.translate(-m_rasterOrigin);
        cached.setClipRegion(dirty);
        cached.setCompositionMode(QPainter::CompositionMode_Source);
        cached.fillRect(area, Qt::transparent);
        cached.setCompositionMode(QPainter::CompositionMode_SourceOver);
        const double strength = focused ? 1.0 : std::clamp(opacityPercent, 1, 100) / 100.0;
        if (hacker) paintHacker(cached, area, detailed, strength, focused);
        else paintPlain(cached, area, detailed, strength, focused);
        cached.end();
        m_rasterArea = area;
        m_rasterBounds = bounds;
        m_rasterDetailed = detailed;
        m_rasterHacker = hacker;
        m_rasterFocused = focused;
        m_rasterOpacity = opacityPercent;
        m_rasterRevision = m_revision;
        m_rasterContentRevision = m_contentRevision;
        m_previousAnimation = animation;
        ++m_rasterBuilds;
    }
    painter.drawImage(m_rasterOrigin, m_raster);
}

void BackgroundLog::paintPlain(QPainter &painter, const QRect &area, bool detailed, double strength, bool focused) const
{
    const QFont font = ScreenStyle::font(13);
    const QFontMetricsF metrics(font);
    const double lineHeight = metrics.height() * 1.45;
    const double left = area.left() + 24;
    const double width = area.width() - 48;
    const int visible = std::max(1, int((area.height() - 24) / lineHeight));
    const QColor text = Theme::color(QStringLiteral("text"));
    const QString timeWidth = QStringLiteral("00:00:00.000  ");

    painter.setFont(font);
    double y = area.bottom() - 12 - lineHeight;
    int drawn = 0;
    // 从最新的往上画，简化模式跳过发出的
    for (auto it = m_lines.rbegin(); it != m_lines.rend() && drawn < visible; ++it) {
        if (!accepts(*it, detailed))
            continue;
        const QRect row(area.left(), int(std::floor(y)) - 2, area.width(), int(std::ceil(lineHeight)) + 4);
        if (painter.hasClipping() && !painter.clipRegion().intersects(row)) {
            y -= lineHeight;
            ++drawn;
            continue;
        }
        // 最新的最清楚，往上越旧越淡(到最上面剩三成)
        const double fade = focused ? 1.0 : strength * (1.0 - 0.7 * double(drawn) / visible);
        double x = left;
        if (detailed) {
            painter.setPen(withAlpha(text, fade * 0.6));
            painter.drawText(QPointF(x, y + metrics.ascent()), it->time.toString(QStringLiteral("hh:mm:ss.zzz")));
            x += metrics.horizontalAdvance(timeWidth);
            painter.setPen(withAlpha(markerColor(it->marker), fade));
            painter.drawText(QPointF(x, y + metrics.ascent()), it->marker);
            x += metrics.horizontalAdvance(it->marker + QStringLiteral("  "));
        }
        painter.setPen(withAlpha(detailed ? text : markerColor(it->marker).lighter(130), fade));
        painter.drawText(QPointF(x, y + metrics.ascent()),
                         metrics.elidedText(it->text, Qt::ElideRight, left + width - x));
        y -= lineHeight;
        ++drawn;
    }
}

void BackgroundLog::paintHacker(QPainter &painter, const QRect &area, bool detailed, double strength, bool focused) const
{
    QFont font = ScreenStyle::font(13);
    const QFontMetricsF metrics(font);
    const double lineHeight = metrics.height() * 1.35;
    const double left = area.left() + 24;
    const int visible = std::max(1, int((area.height() - 24) / lineHeight));
    const QColor green = Theme::color(QStringLiteral("hackerText"));
    // 右边一列原始字节：窗口够宽、详细模式才有
    const QString hexSample = QStringLiteral("00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 …");
    const double hexWidth = metrics.horizontalAdvance(hexSample);
    const bool showHex = detailed && area.width() > hexWidth * 2.6;
    const double hexLeft = area.right() - 24 - hexWidth;
    const double textRight = showHex ? hexLeft - 32 : area.right() - 24;
    const QString prefixSample = QStringLiteral("[00000.000] AUTO  ");
    const double prefixWidth = metrics.horizontalAdvance(prefixSample);

    painter.setFont(font);
    double y = area.bottom() - 12 - lineHeight;
    int drawn = 0;
    bool newest = true;
    for (auto it = m_lines.rbegin(); it != m_lines.rend() && drawn < visible; ++it) {
        if (!accepts(*it, detailed))
            continue;
        const QRect row(area.left(), int(std::floor(y)) - 2, area.width(), int(std::ceil(lineHeight)) + 4);
        if (painter.hasClipping() && !painter.clipRegion().intersects(row)) {
            y -= lineHeight;
            ++drawn;
            newest = false;
            continue;
        }
        // 最新那行最亮(磷光刚打上去)，往上越旧越暗，最上面剩两成
        double fade = focused ? 1.0 : strength * (1.0 - 0.8 * double(drawn) / visible);
        if (newest)
            fade = std::min(1.0, strength * 1.8);
        const double baseline = y + metrics.ascent();

        // [  17.384] RX ▸
        const QString prefix = QStringLiteral("[%1] %2  ")
                                   .arg(it->elapsedMs / 1000.0, 9, 'f', 3)
                                   .arg(hackerTag(it->marker));
        painter.setPen(withAlpha(green, fade * 0.55));
        painter.drawText(QPointF(left, baseline), prefix);

        // 内容：打字机效果，还没打到的字先不画
        const double ratio = focused ? 1.0 : typedRatio(*it);
        const QString full = metrics.elidedText(it->text, Qt::ElideRight, textRight - left - prefixWidth);
        const QString shown = full.left(qsizetype(std::ceil(full.size() * ratio)));
        const QPointF textPos(left + prefixWidth, baseline);
        // 一点点光晕：同一行字往四周各错开一像素淡淡画一遍，像老显示器的磷光
        painter.setPen(withAlpha(green, fade * 0.18));
        for (const QPointF offset : {QPointF(1, 0), QPointF(-1, 0), QPointF(0, 1), QPointF(0, -1)})
            painter.drawText(textPos + offset, shown);
        painter.setPen(withAlpha(green, fade));
        painter.drawText(textPos, shown);
        // 最新那行末尾一个闪烁的方块光标(还在打字时一直亮)
        if (newest && (ratio < 1.0 || m_cursorOn))
            painter.drawText(textPos + QPointF(metrics.horizontalAdvance(shown) + 2, 0), QStringLiteral("█"));

        // 右边：这一行的原始字节，最多 16 个
        if (showHex && ratio >= 1.0) {
            const QByteArray bytes = it->text.toUtf8();
            QString hex = QString::fromLatin1(bytes.left(16).toHex(' ').toUpper());
            if (bytes.size() > 16)
                hex += QStringLiteral(" …");
            painter.setPen(withAlpha(green, fade * 0.35));
            painter.drawText(QPointF(hexLeft, baseline), hex);
        }
        y -= lineHeight;
        ++drawn;
        newest = false;
    }
}
