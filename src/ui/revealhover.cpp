#include "ui/revealhover.h"

#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QRadialGradient>
#include <QVector>
#include <QWidget>

#include "ui/theme.h"

namespace RevealHover {

namespace {

QColor revealColor()
{
    const QColor text = Theme::color(QStringLiteral("text"));
    const QColor accent = Theme::color(QStringLiteral("accent"));
    if (Theme::isDark()) {
        // 夜间：柔和冷白混入一点强调色，清透不刺眼
        return QColor(int(text.red() * 0.72 + accent.red() * 0.28),
                      int(text.green() * 0.72 + accent.green() * 0.28),
                      int(text.blue() * 0.72 + accent.blue() * 0.28));
    }
    // 白天：强调色混入一点深字色，清晰且柔和
    return QColor(int(accent.red() * 0.65 + text.red() * 0.35),
                  int(accent.green() * 0.65 + text.green() * 0.35),
                  int(accent.blue() * 0.65 + text.blue() * 0.35));
}

class RevealTracker : public QObject
{
public:
    struct Entry
    {
        QPointer<QWidget> widget;
        qreal radius = 110.0;
        qreal cornerRadius = 6.0;
        bool wasLit = false;
    };

    static RevealTracker *instance()
    {
        static RevealTracker *s_tracker = nullptr;
        if (!s_tracker && qApp) {
            s_tracker = new RevealTracker(qApp);
            qApp->installEventFilter(s_tracker);
        }
        return s_tracker;
    }

    void attachWidget(QWidget *widget, qreal radius, qreal cornerRadius)
    {
        if (!widget)
            return;
        for (auto &entry : m_entries) {
            if (entry.widget == widget) {
                entry.radius = radius;
                entry.cornerRadius = cornerRadius;
                return;
            }
        }
        m_entries.append({widget, radius, cornerRadius, false});
        widget->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::MouseMove:
        case QEvent::HoverMove:
            onCursorMoved(QCursor::pos());
            return false;

        case QEvent::ApplicationDeactivate:
            clearCursor();
            return false;

        case QEvent::Leave:
            if (auto *w = qobject_cast<QWidget *>(watched); w && w->isWindow())
                clearCursor();
            return false;

        case QEvent::Paint:
            if (auto *w = qobject_cast<QWidget *>(watched))
                paintIfRegistered(w);
            return false;

        default:
            return false;
        }
    }

private:
    explicit RevealTracker(QObject *parent) : QObject(parent) {}

    static bool isNear(QWidget *w, const QPoint &globalPos, qreal radius)
    {
        const QPointF local = w->mapFromGlobal(globalPos);
        return QRectF(w->rect()).adjusted(-radius, -radius, radius, radius).contains(local);
    }

    void onCursorMoved(const QPoint &globalPos)
    {
        if (m_hasCursor && globalPos == m_cursorGlobal)
            return;
        m_hasCursor = true;
        m_cursorGlobal = globalPos;

        QWidget *activeWin = QApplication::activeWindow();
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            auto &entry = m_entries[i];
            if (!entry.widget) {
                m_entries.removeAt(i);
                continue;
            }
            QWidget *w = entry.widget;
            const bool lit = w->isVisible()
                && (!activeWin || w->window() == activeWin)
                && isNear(w, globalPos, entry.radius);
            if (lit || entry.wasLit) {
                entry.wasLit = lit;
                w->update();
            }
        }
    }

    void clearCursor()
    {
        if (!m_hasCursor)
            return;
        m_hasCursor = false;
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            auto &entry = m_entries[i];
            if (!entry.widget) {
                m_entries.removeAt(i);
                continue;
            }
            if (entry.wasLit) {
                entry.wasLit = false;
                entry.widget->update();
            }
        }
    }

    void paintIfRegistered(QWidget *w) const
    {
        if (!m_hasCursor)
            return;
        if (w->property("selected").toBool() || w->property("looping").toBool())
            return;
        for (const auto &entry : m_entries) {
            if (entry.widget != w)
                continue;
            if (!entry.wasLit)
                return;
            const QPointF local = w->mapFromGlobal(m_cursorGlobal);
            QPainter painter(w);
            paintBorder(&painter, QRectF(w->rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                        local, entry.radius, entry.cornerRadius);
            return;
        }
    }

    QVector<Entry> m_entries;
    QPoint m_cursorGlobal;
    bool m_hasCursor = false;
};

} // namespace

void attach(QWidget *widget, qreal radius, qreal cornerRadius)
{
    if (auto *tracker = RevealTracker::instance())
        tracker->attachWidget(widget, radius, cornerRadius);
}

void paintBorder(QPainter *painter, const QRectF &rect, const QPointF &cursorLocal,
                 qreal radius, qreal cornerRadius)
{
    if (!painter || rect.width() <= 1.0 || rect.height() <= 1.0 || radius <= 1.0)
        return;
    if (!rect.adjusted(-radius, -radius, radius, radius).contains(cursorLocal))
        return;

    const QColor base = revealColor();
    const bool dark = Theme::isDark();
    QColor peak = base;
    peak.setAlpha(dark ? 155 : 135);
    QColor mid = base;
    mid.setAlpha(dark ? 52 : 45);
    QColor edge = base;
    edge.setAlpha(0);

    QRadialGradient grad(cursorLocal, radius);
    grad.setColorAt(0.0, peak);
    grad.setColorAt(0.45, mid);
    grad.setColorAt(1.0, edge);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(QPen(QBrush(grad), 1.0));
    painter->setBrush(Qt::NoBrush);
    painter->drawRoundedRect(rect, cornerRadius, cornerRadius);
    painter->restore();
}

} // namespace RevealHover
