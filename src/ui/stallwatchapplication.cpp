#include "ui/stallwatchapplication.h"
#include "data/perfmonitor.h"

#include <QDebug>
#include <QEvent>
#include <QMetaEnum>
#include <QPointer>
#include <QThread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

StallWatchApplication::StallWatchApplication(int &argc, char **argv)
    : QApplication(argc, argv)
{
}

qint64 StallWatchApplication::threadCpuNs()
{
#ifdef Q_OS_WIN
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
        return -1;
    auto ticks = [](const FILETIME &t) { return (qint64(t.dwHighDateTime) << 32) | qint64(t.dwLowDateTime); };
    return (ticks(kernel) + ticks(user)) * 100;  // 单位是 100 ns
#else
    timespec now{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0)
        return -1;
    return qint64(now.tv_sec) * 1000000000 + now.tv_nsec;
#endif
}

bool StallWatchApplication::notify(QObject *receiver, QEvent *event)
{
#ifdef Q_OS_WASM
    return QApplication::notify(receiver, event);
#else
    QThread *current = QThread::currentThread();
    if (current != thread() || !receiver || !event)
        return QApplication::notify(receiver, event);  // 只看主线程

    // 现在的事件循环层数比外面那层事件开始时多：外面那层里跑了一层事件循环(菜单、对话框)，它的耗时不算卡
    const int level = current->loopLevel();
    for (auto frame = m_frames.rbegin(); frame != m_frames.rend() && frame->loopLevel < level; ++frame)
        frame->nestedLoop = true;

    m_frames.push_back({});
    m_frames.back().clock.start();
    m_frames.back().cpuStartNs = threadCpuNs();
    m_frames.back().loopLevel = level;
    const QEvent::Type type = event->type();  // 事件处理完可能已经被删掉，先记下来
    // 菜单打开原生对话框、DeferredDelete 等都可能在 notify 返回前销毁接收者。
    const QPointer<QObject> targetObject(receiver);
    const bool result = QApplication::notify(receiver, event);

    const Frame frame = m_frames.back();
    m_frames.pop_back();
    const qint64 elapsed = frame.clock.elapsed();
    if (elapsed >= kStallMs && !frame.nestedLoop && !frame.reported && targetObject) {
        // 外面套着的事件也一样慢，是因为里面这个：只记这一个
        for (Frame &outer : m_frames)
            outer.reported = true;
        // 这段时间主线程真正算了多久。不到三成：程序是被系统停住了(屏幕唤醒、App Nap)，不是自己在忙
        const qint64 cpuEnd = threadCpuNs();
        const qint64 cpuMs = frame.cpuStartNs >= 0 && cpuEnd >= 0 ? (cpuEnd - frame.cpuStartNs) / 1000000 : -1;
        const bool paused = cpuMs >= 0 && cpuMs * 10 < elapsed * 3;
        // 卡顿提示：主窗口每秒取一次，跟这一秒谁占得多一起提示(系统停住的不算)
        const QString objectName = targetObject->objectName();
        const QString className = QString::fromLatin1(targetObject->metaObject()->className());
        if (!paused)
            PerfMonitor::reportStall(int(elapsed), objectName.isEmpty() ? className : objectName);
        if (!m_lastReport.isValid() || m_lastReport.elapsed() >= 1000) {
            m_lastReport.start();
            const char *name = QMetaEnum::fromType<QEvent::Type>().valueToKey(type);
            const QString target = objectName.isEmpty() ? className : QStringLiteral("%1「%2」").arg(className, objectName);
            QString message = QStringLiteral("主线程卡住 %1 ms：处理 %2 事件 → %3")
                                  .arg(elapsed)
                                  .arg(name ? QString::fromLatin1(name) : QString::number(int(type)))
                                  .arg(target);
            if (paused)
                message += QStringLiteral(" · 其中真正在算 %1 ms，是系统把程序停住了(屏幕唤醒、App Nap 这类)，不是程序在忙").arg(cpuMs);
            else if (cpuMs >= 0)
                message += QStringLiteral(" · 其中在算 %1 ms").arg(cpuMs);
            // 排队到事件处理完再记：写日志会通知命令行、背景日志重画，不在这里套着处理
            QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
        }
    }
    return result;
#endif
}
