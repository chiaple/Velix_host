// 主线程卡顿记录：某个事件处理太久记一行(说清楚是什么事件、交给谁)；
// 事件里又跑了一层事件循环(菜单、对话框)的不算；套在一起的慢事件只记最里面的
#include <QElapsedTimer>
#include <QEventLoop>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QTest>
#include <QThread>
#include <QTimer>

#include "data/perfmonitor.h"
#include "ui/stallwatchapplication.h"

namespace {

QStringList g_logs;
QtMessageHandler g_previous = nullptr;

void capture(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (message.startsWith(QStringLiteral("主线程卡住")))
        g_logs.append(message);
    else if (g_previous)
        g_previous(type, context, message);
}

// 收到排队调用后慢慢处理的对象
class Busy : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    Q_INVOKABLE void work(int ms) { QThread::msleep(ulong(ms)); }
    // 真的在算(占着 CPU)：跟 work 一样慢，但不是被系统停住
    Q_INVOKABLE void compute(int ms)
    {
        QElapsedTimer clock;
        clock.start();
        volatile double x = 0.0;
        while (clock.elapsed() < ms)
            x = x + 1.0;
    }
    // 里面跑一层事件循环，像弹出菜单、对话框那样等一阵
    Q_INVOKABLE void modal(int ms)
    {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }
};

void settle()
{
    // 卡顿记录是排队写的：多处理几轮事件让它写出来
    for (int i = 0; i < 5; ++i)
        QCoreApplication::processEvents();
}

} // namespace

class TestStallWatch : public QObject
{
    Q_OBJECT

private slots:
    // QTest 开始跑用例时换了自己的日志处理，所以在每个用例开始时装上，抓「主线程卡住」那几行
    void init()
    {
        g_logs.clear();
        g_previous = qInstallMessageHandler(capture);
    }
    void cleanup() { qInstallMessageHandler(g_previous); }

    void receiverDestroyedDuringSlowEvent()
    {
        // 模拟菜单在事件返回前被回收。DeferredDelete 本身也会销毁事件接收者。
        QPointer<QObject> receiver = new QObject;
        receiver->setObjectName(QStringLiteral("已关闭的菜单"));
        connect(receiver, &QObject::destroyed, this, [] {
            QThread::msleep(StallWatchApplication::kStallMs + 20);
        });
        receiver->deleteLater();
        QCoreApplication::sendPostedEvents(receiver, QEvent::DeferredDelete);
        QVERIFY(receiver.isNull());
        settle();
        QVERIFY(g_logs.isEmpty());
    }

    void reportsSlowEvent()
    {
        Busy busy;
        busy.setObjectName(QStringLiteral("忙的对象"));
        QMetaObject::invokeMethod(&busy, "work", Qt::QueuedConnection, Q_ARG(int, 150));
        settle();
        QCOMPARE(g_logs.size(), 1);
        QVERIFY2(g_logs.first().contains(QStringLiteral("MetaCall")), qPrintable(g_logs.first()));
        QVERIFY2(g_logs.first().contains(QStringLiteral("忙的对象")), qPrintable(g_logs.first()));
    }

    // 只是等着(主线程没在算，像系统把程序停住了)：记一行说明，不报卡顿；真的在算：报卡顿
    void pausedVersusBusy()
    {
        QTest::qWait(1100);  // 上一个用例刚写过一行，同一秒里只写一行
        g_logs.clear();
        PerfMonitor::takeStalls();
        Busy busy;
        QMetaObject::invokeMethod(&busy, "work", Qt::QueuedConnection, Q_ARG(int, 150));
        settle();
        QCOMPARE(g_logs.size(), 1);
        QVERIFY2(g_logs.first().contains(QStringLiteral("系统把程序停住了")), qPrintable(g_logs.first()));
        QVERIFY(PerfMonitor::takeStalls().isEmpty());

        g_logs.clear();
        QTest::qWait(1100);  // 同一秒里只写一行
        QMetaObject::invokeMethod(&busy, "compute", Qt::QueuedConnection, Q_ARG(int, 150));
        settle();
        QCOMPARE(g_logs.size(), 1);
        QVERIFY2(!g_logs.first().contains(QStringLiteral("系统把程序停住了")), qPrintable(g_logs.first()));
        QVERIFY2(g_logs.first().contains(QStringLiteral("其中在算")), qPrintable(g_logs.first()));
        QCOMPARE(PerfMonitor::takeStalls().size(), 1);
    }

    void fastEventsAreQuiet()
    {
        Busy busy;
        for (int i = 0; i < 20; ++i)
            QMetaObject::invokeMethod(&busy, "work", Qt::QueuedConnection, Q_ARG(int, 1));
        settle();
        QVERIFY(g_logs.isEmpty());
    }

    void nestedEventLoopIsNotAStall()
    {
        QTest::qWait(1100);  // 两条记录之间至少隔 1 秒，等上一个用例的那条过去
        Busy busy;
        QMetaObject::invokeMethod(&busy, "modal", Qt::QueuedConnection, Q_ARG(int, 300));
        settle();
        QVERIFY2(g_logs.isEmpty(), qPrintable(g_logs.join('\n')));
    }
};

int main(int argc, char **argv)
{
    StallWatchApplication app(argc, argv);
    TestStallWatch test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_stallwatch.moc"
