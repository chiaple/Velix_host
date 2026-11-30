#include "ui/displayframeclock.h"

#include <QCoreApplication>
#include <QEvent>
#include <QDebug>
#include <QGuiApplication>
#include <QScreen>
#include <QWidget>
#include <QWindow>

DisplayFrameClock::DisplayFrameClock(QWidget *root, QWindow *handle)
    : QObject(handle), m_root(root), m_handle(handle)
{
    m_clock.start();
    setObjectName(QStringLiteral("velixDisplayFrameClock"));
    handle->installEventFilter(this);
    if (QGuiApplication::platformName() == QLatin1String("cocoa"))
        qInfo().noquote() << tr("示波器刷新：系统屏幕同步 · %1 Hz").arg(handle->screen() ? handle->screen()->refreshRate() : 0);
}

DisplayFrameClock *DisplayFrameClock::forWidget(QWidget *widget)
{
    QWidget *root = widget->window();
    QWindow *handle = root->windowHandle();
    if (!handle) return nullptr;
    auto *clock = handle->findChild<DisplayFrameClock *>(QStringLiteral("velixDisplayFrameClock"), Qt::FindDirectChildrenOnly);
    return clock ? clock : new DisplayFrameClock(root, handle);
}

void DisplayFrameClock::subscribe(QWidget *widget, std::function<bool(quint64)> tick)
{
    auto found = m_entries.find(widget);
    if (found != m_entries.end()) { found->tick = std::move(tick); return; }
    const auto destroyed = connect(widget, &QObject::destroyed, this, [this, widget] { m_entries.remove(widget); });
    m_entries.insert(widget, {widget, std::move(tick), destroyed});
}

void DisplayFrameClock::unsubscribe(QWidget *widget)
{
    const auto found = m_entries.find(widget);
    if (found == m_entries.end()) return;
    disconnect(found->destroyed);
    m_entries.erase(found);
    if (m_entries.isEmpty()) m_active = false;
}

void DisplayFrameClock::requestFrame()
{
    if (m_pending || m_entries.isEmpty() || !m_handle || !m_handle->isExposed()) return;
    m_pending = true;
    m_handle->requestUpdate();
}

bool DisplayFrameClock::eventFilter(QObject *object, QEvent *event)
{
    if (object != m_handle || event->type() != QEvent::UpdateRequest || !m_pending)
        return QObject::eventFilter(object, event);
    m_pending = false;
    if (!m_handle || !m_handle->isExposed() || !m_root) { m_active = false; return false; }
    const qint64 now = m_clock.nsecsElapsed();
    const double gap = (now - m_lastDeliveryNs) / 1e6;
    const bool wasActive = m_active;
    const double previousWorkMs = m_lastWorkMs;
    m_lastDeliveryNs = now;
    static quint64 serial = 0; // GUI 线程内全局递增，多幅图在这次屏幕刷新中共用一个快照。
    const quint64 frame = ++serial;
    ++m_frames;
    bool again = false;
    int submitted = 0;
    const auto entries = m_entries.values(); // 回调可以隐藏/删除控件，不迭代正在变化的表。
    for (const auto &entry : entries) {
        if (!entry.widget || !entry.widget->isVisible() || !m_entries.contains(entry.widget.data())) continue;
        if (entry.tick(frame) && entry.widget) { again = true; ++submitted; }
    }
    // 上一帧为继续动画 / 收包预约的尾回调，可能已没有新内容。
    // 只有本次确实提交画面、上次也处于活动状态，间隔才表示可见的刷新停顿。
    // 空闲后的唤醒以及断开后的空回调不应当成数据延迟。
    if (wasActive && again && gap >= 50 && now / 1000000 - m_lastSlowReportMs >= 10000) {
        m_lastSlowReportMs = now / 1000000;
        const QString message = tr("界面刷新停顿：间隔 %1 ms · 上帧处理 %2 ms · 活跃示波器 %3")
            .arg(gap, 0, 'f', 1).arg(previousWorkMs, 0, 'f', 1).arg(submitted);
        QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
    }
    m_active = again;
    if (again) requestFrame(); // 在描线前预约下一次，避免渲染耗时挤掉下一次 display-link。
    if (m_root) {
        // QWidgetWindow 的默认 UpdateRequest 会 repaint 整个窗口。
        // 这里仅同步 QWidget 已标记的脏区，保留背景及其它控件的正常更新。
        QEvent sync(QEvent::UpdateRequest);
        QCoreApplication::sendEvent(m_root, &sync);
    }
    m_lastWorkMs = (m_clock.nsecsElapsed() - now) / 1e6;
    return true;
}
