#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <functional>

class QWidget;
class QWindow;

// 同一顶层窗口共用 QWindow::requestUpdate。Cocoa 由 Qt 的 display-link 交付，
// 不用把 144/165 Hz 的周期取整成 7/6 ms。其它平台的波形仍保留原定时器路径。
class DisplayFrameClock : public QObject
{
    Q_OBJECT
public:
    static DisplayFrameClock *forWidget(QWidget *widget);
    void subscribe(QWidget *widget, std::function<bool(quint64)> tick);
    void unsubscribe(QWidget *widget);
    void requestFrame();
    bool isPending() const { return m_pending; }
    quint64 deliveredFrames() const { return m_frames; }

protected:
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    friend class TestReference;
    DisplayFrameClock(QWidget *root, QWindow *handle);
    struct Entry { QPointer<QWidget> widget; std::function<bool(quint64)> tick; QMetaObject::Connection destroyed; };
    QPointer<QWidget> m_root;
    QPointer<QWindow> m_handle;
    QHash<QWidget *, Entry> m_entries;
    bool m_pending = false;
    quint64 m_frames = 0;
    QElapsedTimer m_clock;
    qint64 m_lastDeliveryNs = 0;
    qint64 m_lastSlowReportMs = -10000;
    bool m_active = false;
    double m_lastWorkMs = 0;
};
