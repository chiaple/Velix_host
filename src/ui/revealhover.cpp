#include "ui/revealhover.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QEvent>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QRadialGradient>
#include <QRegion>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include "ui/theme.h"

namespace RevealHover {

namespace {

// 覆盖层只留边上一圈(亮边只画在这里)：里面的内容(示波器每帧)重画时不和覆盖层重叠，不用连带重画它
void fitOverlay(QWidget *overlay, const QRect &rect)
{
    overlay->setGeometry(rect);
    const QRect local(QPoint(0, 0), rect.size());
    overlay->setMask(QRegion(local).subtracted(QRegion(local.adjusted(3, 3, -3, -3))));
}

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
        QPointer<QWidget> overlay;  // attachOverlay：亮边画在这个覆盖层上(widget 是被照亮的控件)
        bool paintAfter = false;    // 先让控件画完(背景、边框)再画亮边，免得被控件自己的边框盖住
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
        m_entries.append({widget, radius, cornerRadius, false, {}});
        widget->installEventFilter(m_widgetFilter);
    }

    void attachOverlay(QWidget *widget, qreal radius, qreal cornerRadius)
    {
        if (!widget)
            return;
        for (const auto &entry : m_entries)
            if (entry.widget == widget)
                return;
        auto *overlay = new QWidget(widget);
        overlay->setObjectName(QStringLiteral("revealOverlay"));
        overlay->setAttribute(Qt::WA_TransparentForMouseEvents);  // 鼠标穿过去，不影响控件操作
        overlay->setAttribute(Qt::WA_NoSystemBackground);
        overlay->setAttribute(Qt::WA_TranslucentBackground);
        fitOverlay(overlay, widget->rect());
        overlay->show();
        overlay->raise();
        m_entries.append({widget, radius, cornerRadius, false, overlay});
        widget->installEventFilter(m_widgetFilter);   // 跟着改变大小、新加子控件时回到最上层
        overlay->installEventFilter(m_widgetFilter);  // 在覆盖层的绘制里画亮边
    }

    // 覆盖层变成了原生视图：控件里放进了原生内容(比如 WKWebView 这类原生视图)，Qt 把同级的覆盖层也变成原生视图，
    // 原生视图上「不接鼠标」不起作用，点击会被覆盖层接走。去掉覆盖层，亮边改画在控件本身的边框上(内容外面那一圈)
    void dropNativeOverlay(QWidget *overlay)
    {
        for (auto &entry : m_entries) {
            if (entry.overlay != overlay)
                continue;
            entry.overlay = nullptr;
            entry.paintAfter = true;
            overlay->hide();
            overlay->deleteLater();
            if (entry.widget)
                entry.widget->update();
        }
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

        default:
            return false;
        }
    }

private:
    class WidgetFilter : public QObject
    {
    public:
        explicit WidgetFilter(RevealTracker *owner) : QObject(owner), m_owner(owner) {}

    protected:
        bool eventFilter(QObject *watched, QEvent *event) override
        {
            switch (event->type()) {
            case QEvent::Paint:
                if (auto *w = qobject_cast<QWidget *>(watched)) {
                    if (!m_inPaint && m_owner->paintsAfter(w)) {
                        // 在这次绘制里先把事件交给控件自己画，再叠上亮边
                        m_inPaint = true;
                        QCoreApplication::sendEvent(w, event);
                        m_inPaint = false;
                        m_owner->paintIfRegistered(w);
                        return true;
                    }
                    if (!m_inPaint)
                        m_owner->paintIfRegistered(w);
                }
                return false;

            case QEvent::WinIdChange:
                if (auto *w = qobject_cast<QWidget *>(watched); w && w->objectName() == QLatin1String("revealOverlay")
                                                               && w->internalWinId())
                    m_owner->dropNativeOverlay(w);
                return false;

            case QEvent::Resize:
                if (auto *w = qobject_cast<QWidget *>(watched))
                    if (QWidget *overlay = m_owner->overlayOf(w))
                        fitOverlay(overlay, w->rect());
                return false;

            case QEvent::ChildAdded:
                if (auto *w = qobject_cast<QWidget *>(watched)) {
                    if (QWidget *overlay = m_owner->overlayOf(w)) {
                        // 子控件可能是在构造之后加进来的(子类的内容)：等它们都加完再回到最上层
                        QPointer<QWidget> guard(overlay);
                        QTimer::singleShot(0, overlay, [guard] {
                            if (guard)
                                guard->raise();
                        });
                    }
                }
                return false;

            default:
                return false;
            }
        }

    private:
        RevealTracker *m_owner;
        bool m_inPaint = false;
    };

    explicit RevealTracker(QObject *parent)
        : QObject(parent)
        , m_widgetFilter(new WidgetFilter(this))
    {}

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
                updateTarget(entry);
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
                updateTarget(entry);
            }
        }
    }

    bool paintsAfter(QWidget *w) const
    {
        for (const auto &entry : m_entries)
            if (entry.widget == w)
                return entry.paintAfter;
        return false;
    }

    QWidget *overlayOf(QWidget *w) const
    {
        for (const auto &entry : m_entries)
            if (entry.widget == w)
                return entry.overlay;
        return nullptr;
    }

    // 请求重画：普通控件整块；覆盖层只重画边框那一圈(里面是示波器之类的内容，整块重画太费)
    static void updateTarget(const Entry &entry)
    {
        if (!entry.overlay) {
            entry.widget->update();
            return;
        }
        const QRect outer = entry.overlay->rect();
        const QRegion ring = QRegion(outer).subtracted(QRegion(outer.adjusted(3, 3, -3, -3)));
        entry.overlay->update(ring);
    }

    void paintIfRegistered(QWidget *w) const
    {
        if (!m_hasCursor)
            return;
        for (const auto &entry : m_entries) {
            const bool onOverlay = entry.overlay && entry.overlay == w;
            if (entry.widget != w && !onOverlay)
                continue;
            if (!onOverlay && entry.overlay)
                return;  // 控件本身：亮边画在覆盖层上
            QWidget *target = entry.widget;
            if (!target || target->property("selected").toBool() || target->property("looping").toBool())
                return;
            if (!entry.wasLit)
                return;
            const QPointF local = w->mapFromGlobal(m_cursorGlobal);
            QPainter painter(w);
            paintBorder(&painter, QRectF(w->rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                        local, entry.radius, entry.cornerRadius);
            return;
        }
    }

    WidgetFilter *m_widgetFilter = nullptr;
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

void attachOverlay(QWidget *widget, qreal radius, qreal cornerRadius)
{
    if (auto *tracker = RevealTracker::instance())
        tracker->attachOverlay(widget, radius, cornerRadius);
}

void paintBorder(QPainter *painter, const QRectF &rect, const QPointF &cursorLocal,
                 qreal radius, qreal cornerRadius, const QColor &color)
{
    if (!painter || rect.width() <= 1.0 || rect.height() <= 1.0 || radius <= 1.0)
        return;
    if (!rect.adjusted(-radius, -radius, radius, radius).contains(cursorLocal))
        return;

    const QColor base = color.isValid() ? color : revealColor();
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
