// 横轴按时间显示：时间写成文字(单位、小数位)、设的 Δt 跟实测对不对得上、TimeWindow 存 Δt
#include <QSignalSpy>
#include <QTest>

#include <limits>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "data/timewindow.h"

class TestFrameTime : public QObject
{
    Q_OBJECT
private slots:
    void formatPicksUnit();
    void formatFollowsResolution();
    void range();
    void mismatch();
    void parseWindow();
    void timeWindowInterval();
};

void TestFrameTime::formatPicksUnit()
{
    QCOMPARE(FrameTime::format(0.0001), QStringLiteral("100 µs"));
    QCOMPARE(FrameTime::format(0.0025), QStringLiteral("2.5 ms"));
    QCOMPARE(FrameTime::format(2.0), QStringLiteral("2 s"));
    QCOMPARE(FrameTime::format(-0.003), QStringLiteral("-3 ms"));  // 游标 B 在 A 前面时差是负的
    QCOMPARE(FrameTime::formatInterval(100), QStringLiteral("100 µs"));
    QCOMPARE(FrameTime::formatInterval(1000), QStringLiteral("1 ms"));
}

void TestFrameTime::formatFollowsResolution()
{
    // 刻度间隔 0.5 ms：单位 ms、1 位小数
    QCOMPARE(FrameTime::format(0.0125, 0.0005), QStringLiteral("12.5 ms"));
    // 刻度间隔 2 ms：不要小数
    QCOMPARE(FrameTime::format(0.014, 0.002), QStringLiteral("14 ms"));
    // 跑了很久，刻度间隔 1 s：写秒
    QCOMPARE(FrameTime::format(3725.0, 1.0), QStringLiteral("3725 s"));
    // 刻度间隔 20 µs
    QCOMPARE(FrameTime::format(0.00034, 0.00002), QStringLiteral("340 µs"));
    // 浮点误差出来的很小的负数写成 0
    QCOMPARE(FrameTime::format(-1e-12, 0.001), QStringLiteral("0 ms"));
}

void TestFrameTime::range()
{
    // 同一个单位、同样的小数位；数据往前跑时长度不跳
    QCOMPARE(FrameTime::formatRange(30.0, 33.4), QStringLiteral("30.0 ~ 33.4 s"));
    QCOMPARE(FrameTime::formatRange(30.12, 33.52), QStringLiteral("30.1 ~ 33.5 s"));
    QCOMPARE(FrameTime::formatRange(99.38, 109.1).size(), FrameTime::formatRange(99.40, 109.12).size());
    QCOMPARE(FrameTime::formatRange(0.2, 0.2999), QStringLiteral("200 ~ 300 ms"));
    QCOMPARE(FrameTime::formatRange(1.25, 1.2599), QStringLiteral("1.250 ~ 1.260 s"));  // 很短的一段：小数多几位
    QCOMPARE(FrameTime::formatRange(0.0, 0.0001), QStringLiteral("0 ~ 100 µs"));
    QCOMPARE(FrameTime::formatRange(5.0, 5.0), QStringLiteral("5 ~ 5 s"));  // 只有一帧
}

void TestFrameTime::mismatch()
{
    QVERIFY(!FrameTime::mismatched(100, 102));  // 差 2%，测量误差以内
    QVERIFY(FrameTime::mismatched(100, 120));
    QVERIFY(FrameTime::mismatched(1000, 100));  // 填成了 ms，实际是 100 µs
    QVERIFY(!FrameTime::mismatched(0, 100));    // 没设
    QVERIFY(!FrameTime::mismatched(100, 0));    // 还没测出来

    // 严重程度：对得上 0，差得越多越接近 1，差一半及以上就是 1
    QCOMPARE(FrameTime::mismatchSeverity(100, 102), 0.0);
    QVERIFY(FrameTime::mismatchSeverity(100, 110) > 0.0);
    QVERIFY(FrameTime::mismatchSeverity(100, 110) < FrameTime::mismatchSeverity(100, 130));
    QCOMPARE(FrameTime::mismatchSeverity(100, 150), 1.0);
    QCOMPARE(FrameTime::mismatchSeverity(100, 400), 1.0);
    QCOMPARE(FrameTime::mismatchSeverity(100, 70), FrameTime::mismatchSeverity(100, 130));  // 快了慢了一样算
}

void TestFrameTime::parseWindow()
{
    qint64 frames = 0;
    // 设了 Δt = 500 µs：带单位按时间换算
    QVERIFY(FrameTime::parseWindow("300 ms", 500, &frames));
    QCOMPARE(frames, 600);
    QVERIFY(FrameTime::parseWindow("2s", 500, &frames));
    QCOMPARE(frames, 4000);
    QVERIFY(FrameTime::parseWindow("1500us", 500, &frames));
    QCOMPARE(frames, 3);
    // 不带单位、写「点」、带千分位：按点数
    QVERIFY(FrameTime::parseWindow("5000", 500, &frames));
    QCOMPARE(frames, 5000);
    QVERIFY(FrameTime::parseWindow("5,000 点", 0, &frames));
    QCOMPARE(frames, 5000);
    // 没设 Δt 写时间、乱写、0：都不认
    QVERIFY(!FrameTime::parseWindow("300 ms", 0, &frames));
    QVERIFY(!FrameTime::parseWindow("abc", 500, &frames));
    QVERIFY(!FrameTime::parseWindow("0", 500, &frames));
    QVERIFY(!FrameTime::parseWindow("10 min", 500, &frames));
}

void TestFrameTime::timeWindowInterval()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    QVERIFY(!window.hasFrameInterval());
    QSignalSpy changed(&window, &TimeWindow::changed);
    window.setFrameIntervalUs(250);
    QCOMPARE(changed.size(), 1);
    QVERIFY(window.hasFrameInterval());
    QCOMPARE(window.secondsOfFrame(4000), 1.0);
    window.setFrameIntervalUs(250);  // 一样的不再发 changed
    QCOMPARE(changed.size(), 1);
    window.setFrameIntervalUs(-5);   // 负数、NaN 都当成没设
    QVERIFY(!window.hasFrameInterval());
    window.setFrameIntervalUs(std::numeric_limits<double>::quiet_NaN());
    QVERIFY(!window.hasFrameInterval());
}

QTEST_GUILESS_MAIN(TestFrameTime)
#include "tst_frametime.moc"
