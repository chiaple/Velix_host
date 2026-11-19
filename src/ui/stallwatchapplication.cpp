#include "ui/stallwatchapplication.h"
#include "data/perfmonitor.h"

#include <QDebug>
#include <QEvent>
#include <QMetaEnum>
#include <QThread>

StallWatchApplication::StallWatchApplication(int &argc, char **argv)
    : QApplication(argc, argv)
{
}

bool StallWatchApplication::notify(QObject *receiver, QEvent *event)
{
    QThread *current = QThread::currentThread();
    if (current != thread() || !receiver || !event)
        return QApplication::notify(receiver, event);  // 只看主线程

    // 现在的事件循环层数比外面那层事件开始时多：外面那层里跑了一层事件循环(菜单、对话框)，它的耗时不算卡
    const int level = current->loopLevel();
    for (auto frame = m_frames.rbegin(); frame != m_frames.rend() && frame->loopLevel < level; ++frame)
        frame->nestedLoop = true;

    m_frames.push_back({});
    m_frames.back().clock.start();
    m_frames.back().loopLevel = level;
    const QEvent::Type type = event->type();  // 事件处理完可能已经被删掉，先记下来
    const bool result = QApplication::notify(receiver, event);

    const Frame frame = m_frames.back();
    m_frames.pop_back();
    const qint64 elapsed = frame.clock.elapsed();
    if (elapsed >= kStallMs && !frame.nestedLoop && !frame.reported) {
        // 外面套着的事件也一样慢，是因为里面这个：只记这一个
        for (Frame &outer : m_frames)
            outer.reported = true;
        // 卡顿提示：主窗口每秒取一次，跟这一秒谁占得多一起提示
        PerfMonitor::reportStall(int(elapsed), receiver->objectName().isEmpty()
                                                   ? QString::fromLatin1(receiver->metaObject()->className())
                                                   : receiver->objectName());
        if (!m_lastReport.isValid() || m_lastReport.elapsed() >= 1000) {
            m_lastReport.start();
            const char *name = QMetaEnum::fromType<QEvent::Type>().valueToKey(type);
            const QString target = receiver->objectName().isEmpty()
                ? QString::fromLatin1(receiver->metaObject()->className())
                : QStringLiteral("%1「%2」").arg(QString::fromLatin1(receiver->metaObject()->className()),
                                                receiver->objectName());
            const QString message = QStringLiteral("主线程卡住 %1 ms：处理 %2 事件 → %3")
                                        .arg(elapsed)
                                        .arg(name ? QString::fromLatin1(name) : QString::number(int(type)))
                                        .arg(target);
            // 排队到事件处理完再记：写日志会通知命令行、背景日志重画，不在这里套着处理
            QMetaObject::invokeMethod(this, [message] { qInfo().noquote() << message; }, Qt::QueuedConnection);
        }
    }
    return result;
}
