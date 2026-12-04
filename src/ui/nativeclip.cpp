#include "ui/nativeclip.h"

#include <QEvent>
#include <QWidget>

NativeClipWatcher::NativeClipWatcher(QWidget *target, Apply apply)
    : QObject(target)
    , m_target(target)
    , m_apply(std::move(apply))
{
    target->installEventFilter(this);
    watchAncestors();
}

QRect NativeClipWatcher::visibleRect(const QWidget *target)
{
    QRect visible = target->rect();
    for (const QWidget *p = target->parentWidget(); p; p = p->parentWidget()) {
        visible &= QRect(target->mapFrom(p, QPoint(0, 0)), p->size());
        if (p->isWindow())
            break;
    }
    return visible;
}

void NativeClipWatcher::watchAncestors()
{
    for (const QPointer<QWidget> &w : std::as_const(m_watched))
        if (w)
            w->removeEventFilter(this);
    m_watched.clear();
    if (!m_target)
        return;
    for (QWidget *p = m_target->parentWidget(); p; p = p->parentWidget()) {
        p->installEventFilter(this);
        m_watched.append(p);
        if (p->isWindow())
            break;
    }
    refresh();
}

void NativeClipWatcher::refresh()
{
    if (!m_target)
        return;
    const QRect visible = visibleRect(m_target);
    if (m_hasLast && visible == m_last)
        return;
    m_last = visible;
    m_hasLast = true;
    if (m_apply)
        m_apply(visible);
}

bool NativeClipWatcher::eventFilter(QObject *, QEvent *event)
{
    switch (event->type()) {
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
        refresh();
        break;
    case QEvent::ParentChange:
        watchAncestors();
        break;
    default:
        break;
    }
    return false;
}
