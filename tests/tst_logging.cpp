#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QSignalSpy>
#include <QThread>

#include "automation/flowreport.h"
#include "data/applog.h"
#include "data/logfile.h"

// 日志：收发记录、运行日志用的 LogFile(按天、按大小分文件，删旧的)，流程运行报告 FlowReport
class TestLogging : public QObject
{
    Q_OBJECT

private slots:
    void writesLinesWithTimestamp();
    void splitsByDayAndSize();
    void removesOldFiles();
    void reportsFlowRun();
    void appLogCapturesMessages();
};

namespace {
QString readAll(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll());
}
}

void TestLogging::writesLinesWithTimestamp()
{
    QTemporaryDir dir;
    LogFile log(QStringLiteral("收发记录"));
    QVERIFY(!log.append(QStringLiteral("x")));  // 没设目录：写不了，说清楚原因
    QVERIFY(!log.lastError().isEmpty());

    log.setDirectory(dir.filePath(QStringLiteral("sub/logs")));  // 目录不存在会建
    const QDateTime when(QDate(2026, 11, 10), QTime(12, 0, 1, 23));
    QVERIFY(log.append(QStringLiteral("← INV Flash CRC :0xee57"), when));
    QVERIFY(log.append(QStringLiteral("两行\r\n第二行"), when));  // 自带的换行拆成两行，都带时间
    log.flush();
    const QString path = dir.filePath(QStringLiteral("sub/logs/收发记录_2026-11-10.log"));
    QCOMPARE(log.currentPath(), path);
    QCOMPARE(readAll(path), QStringLiteral("2026-11-10 12:00:01.023 ← INV Flash CRC :0xee57\n"
                                           "2026-11-10 12:00:01.023 两行\n"
                                           "2026-11-10 12:00:01.023 第二行\n"));

    // 重新打开(程序重启)：接着写在同一个文件后面
    LogFile again(QStringLiteral("收发记录"));
    again.setDirectory(dir.filePath(QStringLiteral("sub/logs")));
    QVERIFY(again.append(QStringLiteral("又一行"), when));
    again.close();
    QVERIFY(readAll(path).endsWith(QStringLiteral("又一行\n")));
}

void TestLogging::splitsByDayAndSize()
{
    QTemporaryDir dir;
    LogFile log(QStringLiteral("a"), 1024);  // 1 KB 一个文件
    log.setDirectory(dir.path());
    const QDateTime day1(QDate(2026, 11, 10), QTime(23, 59, 59));
    const QString longLine(300, QLatin1Char('x'));
    for (int i = 0; i < 6; ++i)
        QVERIFY(log.append(longLine, day1));
    log.flush();
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("a_2026-11-10.log"))));
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("a_2026-11-10_2.log"))));  // 超过 1 KB 另起一个

    // 过了零点：换新的一天，从第 1 个文件开始
    QVERIFY(log.append(QStringLiteral("新的一天"), day1.addSecs(2)));
    log.flush();
    QVERIFY(readAll(dir.filePath(QStringLiteral("a_2026-11-11.log"))).contains(QStringLiteral("新的一天")));
}

void TestLogging::removesOldFiles()
{
    QTemporaryDir dir;
    const QStringList files = {"运行日志_2026-11-01.log", "运行日志_2026-11-03_2.log", "运行日志_2026-11-04.log",
                               "运行日志_2026-11-10.log", "别的_2026-11-01.log", "运行日志_说明.txt"};
    for (const QString &name : files) {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    // 保留 7 天：11-04 ~ 11-10 留着，更早的删掉；别的前缀、不是日志的文件不动
    QCOMPARE(LogFile::removeOlderThan(dir.path(), QStringLiteral("运行日志"), 7, QDate(2026, 11, 10)), 2);
    QVERIFY(!QFile::exists(dir.filePath("运行日志_2026-11-01.log")));
    QVERIFY(!QFile::exists(dir.filePath("运行日志_2026-11-03_2.log")));
    QVERIFY(QFile::exists(dir.filePath("运行日志_2026-11-04.log")));
    QVERIFY(QFile::exists(dir.filePath("运行日志_2026-11-10.log")));
    QVERIFY(QFile::exists(dir.filePath("别的_2026-11-01.log")));
    QVERIFY(QFile::exists(dir.filePath("运行日志_说明.txt")));
}

void TestLogging::reportsFlowRun()
{
    Automation::FlowReport report;
    QVERIFY(!report.isStarted());
    const QDateTime start(QDate(2026, 11, 10), QTime(9, 30, 0));
    report.start(QStringLiteral("固件/更新:A"), QStringLiteral("产线"), start);
    report.addLine(QStringLiteral("开始流程「固件更新」"), start);
    report.addLine(QStringLiteral("Flash CRC 正确(ee57)"), start.addMSecs(1500));
    report.finish(true, QStringLiteral("成功"), QStringLiteral("检查完成"), start.addMSecs(2250));
    report.addLine(QStringLiteral("结束以后的不记"), start.addSecs(5));

    const QString text = report.text();
    QVERIFY(text.contains(QStringLiteral("流程：固件/更新:A")));
    QVERIFY(text.contains(QStringLiteral("方案：产线")));
    QVERIFY(text.contains(QStringLiteral("用时：2.250 秒")));
    QVERIFY(text.contains(QStringLiteral("结果：成功(检查完成)")));
    QVERIFY(text.contains(QStringLiteral("2026-11-10 09:30:01.500  Flash CRC 正确(ee57)")));
    QVERIFY(!text.contains(QStringLiteral("结束以后的不记")));
    // 文件名：时间_流程名_结果，不能用的字符换成 _
    QCOMPARE(report.fileName(), QStringLiteral("2026-11-10_093000_固件_更新_A_成功.txt"));

    report.start(QStringLiteral("B"), QString(), start);
    QVERIFY(report.text().contains(QStringLiteral("结果：未完成")));
    QVERIFY(!report.text().contains(QStringLiteral("产线")));  // 重新开始：上一次的清掉
    report.finish(false, QStringLiteral("失败"), QString(), start.addSecs(1));
    QVERIFY(report.fileName().endsWith(QStringLiteral("_B_失败.txt")));
}

// 运行日志：qInfo / qWarning 都写进「运行日志_日期.log」，每行马上写盘；装的时候删掉 7 天前的
void TestLogging::appLogCapturesMessages()
{
    QTemporaryDir dir;
    {
        QFile old(dir.filePath(QStringLiteral("运行日志_2000-01-01.log")));
        QVERIFY(old.open(QIODevice::WriteOnly));
    }
    QCOMPARE(AppLog::install(dir.path(), 7), 1);
    QSignalSpy forwarded(AppLog::notifier(), &AppLog::Notifier::appended);
    qInfo().noquote() << QStringLiteral("已连接 COM4");
    qWarning("出了点问题");
    const QString path = AppLog::currentPath();
    QVERIFY(path.startsWith(dir.path()));
    const QString text = readAll(path);  // 没 flush 也读得到：每行都写盘
    QVERIFY2(text.contains(QStringLiteral("[信息] 已连接 COM4")), qPrintable(text));
    QVERIFY(text.contains(QStringLiteral("[警告] 出了点问题")));
    QVERIFY(forwarded.count() >= 2);
    // macOS 串口每次开关都报的无害警告不进运行日志
    qWarning("QSocketNotifier::Exception is not supported on iOS");
    QVERIFY(!readAll(path).contains(QStringLiteral("QSocketNotifier")));
    auto *worker = QThread::create([] { qWarning("worker runtime message"); });
    worker->start();
    QVERIFY(worker->wait(3000));
    delete worker;
    bool found = false;
    for (const auto &entry : AppLog::recentEntries())
        if (entry.text.contains("worker runtime message")) found = true;
    QVERIFY(found);
    AppLog::setDirectory(QString());  // 测完别再往临时目录里写
}

QTEST_GUILESS_MAIN(TestLogging)
#include "tst_logging.moc"
