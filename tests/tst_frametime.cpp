// 横轴按时间显示：时间写成文字(单位、小数位)、设的 Δt 跟实测对不对得上、TimeWindow 存 Δt
#include <QElapsedTimer>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <vector>
#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "data/frametime.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "comm/streamdecoder.h"
#include "data/channelprofiles.h"
#include "data/scrollclock.h"

class TestFrameTime : public QObject
{
    Q_OBJECT
private slots:
    void pausedDisplayLag();
    void liveScrollCadence();
    void remoteClockJitter();
    void remoteClockStallAndRebase();
    void remoteClockSparseAndUnknownRate();
    void remoteWindowPauseAndClear();
    void liveReconnect();
    void reconnectClock();
    void idleTimeline();
    void liveScrollPauseAndClear();
    void formatPicksUnit();
    void timestampChannel();
    void timestampFallback();
    void deviceIdProfiles();
    void automaticChannelTemplates();
    void formatFollowsResolution();
    void range();
    void mismatch();
    void parseWindow();
    void scrollClockRejectsPacketJitter();
    void scrollClockLoopStallAndReset();
    void shortPlaybackAndSparseFramesDrain();
    void shortLoopAccumulatesRateSamples();
    void stalledPlaybackDoesNotRaceToCatchUp();
    void playbackPauseAndResume_data();
    void playbackPauseAndResume();
    void timeWindowInterval();
    void followMeasuredRate();
    void cachedRateAcrossModes();
    void receiveBatchTimes();
    void timeWindowZoomBy();
    void deviceNamesPerConnection();
    void timeWindowSmoothScroll();
    void storeCapacityChange();
    void trimEmptyChannels();
    void findChannelByAddress();
};

void TestFrameTime::liveReconnect()
{
    ChannelStore store(512);
    TimeWindow window(&store);
    window.setFrameIntervalUs(10000);
    QSignalSpy cleared(&store, &ChannelStore::dataCleared);
    store.beginLiveSession({"45404", "45405"});
    store.appendFrames({{100, 20}, {110, 21}});
    window.noteLiveFrames();
    window.stopLiveSession();
    store.beginLiveSession({"45405", "45404"});
    QCOMPARE(store.totalFrames(), 2);
    QCOMPARE(store.actualChannelIndex(0), 1);
    QCOMPARE(store.actualChannelIndex(1), 0);
    QVERIFY(std::isnan(store.latestValue(0)));
    store.appendFrames({{22, 120}});
    window.noteLiveFrames();
    QCOMPARE(store.valueAt(0, 0), 100.f);
    QCOMPARE(store.valueAt(0, 2), 120.f);
    QCOMPARE(store.valueAt(1, 2), 22.f);
    QCOMPARE(window.timeOfFrame(2), 0.02);
    window.stopLiveSession();
    store.beginLiveSession({});
    store.appendFrames({{130}});
    window.noteLiveFrames();
    QCOMPARE(store.valueAt(0, 3), 130.f);
    QCOMPARE(store.valueAt(1, 1), 21.f);
    QCOMPARE(store.bufferedFrames(), 4);
    QCOMPARE(cleared.count(), 0);
    store.clear();
    QCOMPARE(store.totalFrames(), 0);
    QCOMPARE(store.sessionStart(), 0);
}

void TestFrameTime::reconnectClock()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    window.setFrameIntervalUs(10000);
    store.beginLiveSession({});
    store.appendFrames({{1}, {2}, {3}});
    window.noteLiveFrames();
    window.stopLiveSession();
    store.beginLiveSession({});
    window.setFrameIntervalUs(20000);
    store.appendFrames({{4}, {5}});
    window.noteLiveFrames();
    QCOMPARE(window.timeOfFrame(2), 0.02);
    QCOMPARE(window.timeOfFrame(3), 0.03);
    QCOMPARE(window.timeOfFrame(4), 0.05);
    QCOMPARE(window.frameOfTime(0.04, 0, 4), 3.5);
    window.stopLiveSession();
    store.clear();
    window.setTimestampChannel("CH0", 1000);
    store.beginLiveSession({});
    store.appendFrames({{1000}, {1010}, {1020}});
    window.noteLiveFrames();
    window.stopLiveSession();
    store.beginLiveSession({});
    store.appendFrames({{0}, {10}});
    window.noteLiveFrames();
    QCOMPARE(window.timeOfFrame(2), 1.02);
    QCOMPARE(window.timeOfFrame(3), 1.03);
    QCOMPARE(window.timeOfFrame(4), 1.04);
    QCOMPARE(store.valueAt(0, 3), 0.f);
}

void TestFrameTime::idleTimeline()
{
    ChannelStore store(1024);
    TimeWindow window(&store);
    window.setFrameIntervalUs(20000);
    store.beginLiveSession({});
    window.noteLiveFrames();  // 没有写入采样的通知不能启动补帧
    QTest::qWait(220);
    QCOMPARE(store.totalFrames(), 0);
    const auto first = store.totalFrames();
    store.appendFrames({{42}});
    window.noteLiveFrames();
    QTRY_VERIFY_WITH_TIMEOUT(store.totalFrames() > first + 1, 1500);
    QCOMPARE(store.valueAt(0, first), 42.f);
    QVERIFY(std::isnan(store.valueAt(0, first + 1)));
    QCOMPARE(store.displayValue(0), 42.f);
    window.stopLiveSession();
    QCOMPARE(store.sampledFrames(), 1);
    const auto stopped = store.totalFrames();
    QTest::qWait(180);
    QCOMPARE(store.totalFrames(), stopped);
    store.beginLiveSession({});
    QTest::qWait(220);
    QCOMPARE(store.totalFrames(), stopped);
    QCOMPARE(store.valueAt(0, first), 42.f);
    window.stopLiveSession();
    QCOMPARE(store.totalFrames(), stopped);
    store.beginLiveSession({});
    store.appendFrames({{43}});
    window.noteLiveFrames();
    QCOMPARE(store.valueAt(0, stopped), 43.f);
    QCOMPARE(store.totalFrames(), stopped + 1);
}

void TestFrameTime::liveScrollCadence()
{
    LiveScrollClock clock;
    clock.observe(1, 0);
    QCOMPARE(clock.position(50), 1.0);
    clock.observe(2, 100);
    QCOMPARE(clock.position(125), 1.25);
    QCOMPARE(clock.position(150), 1.5);
    clock.observe(3, 180);
    QCOMPARE(clock.position(180), 1.8);
    QCOMPARE(clock.position(220), 2.4);
    QCOMPARE(clock.position(300), 3.0);
    QCOMPARE(clock.position(5000), 3.0);
    clock.observe(4, 5000);
    QCOMPARE(clock.position(5040), 3.5);
    clock.observe(5, 5005);
    QVERIFY(!clock.tracks(5));
    QCOMPARE(clock.position(5005), 5.0);
    clock.observe(10, 5205);
    QCOMPARE(clock.position(5305), 7.5);
    QCOMPARE(clock.position(5405), 10.0);
}

void TestFrameTime::remoteClockJitter()
{
    RemoteScrollClock clock;
    clock.observe(1000, 0, 1000, 1000);
    QCOMPARE(clock.position(0), 950.0);
    // 每包 25 帧，实际间隔 25、45、5、25 ms；逐毫秒验证速度和收包瞬间的连续性。
    const int jitter[] = {0, 0, 20, 0};
    int packet = 1;
    double last = clock.position(0);
    for (int ms = 1; ms <= 10000; ++ms) {
        if (ms == packet * 25 + jitter[packet % 4]) {
            const double before = clock.position(ms);
            clock.observe(1000 + packet * 25, ms, 1000, 1000);
            QCOMPARE(clock.position(ms), before);
            ++packet;
        }
        const double pos = clock.position(ms);
        QVERIFY(pos - last >= 0.989999 && pos - last <= 1.010001);
        last = pos;
    }
    QVERIFY(std::abs(last - 10950) < 12);
    // 同一时刻集中补帧，显示位置不能随之跳变。
    clock.observe(11100, 10000, 1000, 1000);
    QCOMPARE(clock.position(10000), last);
    QVERIFY(clock.position(10020) - last <= 20.201);
}

void TestFrameTime::remoteClockStallAndRebase()
{
    RemoteScrollClock clock;
    clock.observe(100, 0, 1000, 100);
    QCOMPARE(clock.position(200), 100.0);
    clock.observe(300, 200, 1000, 300);
    QCOMPARE(clock.position(200), 100.0);
    QCOMPARE(clock.position(225), 125.0);
    QCOMPARE(clock.position(3000), 300.0);
    clock.observe(3100, 3000, 1000, 3100);
    QCOMPARE(clock.position(3000), 3050.0);
    QCOMPARE(clock.position(3010), 3060.0);
    clock.observe(3200, 3010, 2000, 3200);
    QCOMPARE(clock.position(3010), 3060.0);
    QVERIFY(std::abs(clock.position(3030) - 3070.0) <= 0.101);
    clock.observe(10, 3040, 1000, 10);
    QVERIFY(clock.position(3040) >= 1 && clock.position(3040) <= 10);
    QCOMPARE(clock.position(3200), 10.0);
}

void TestFrameTime::remoteClockSparseAndUnknownRate()
{
    RemoteScrollClock sparse;
    sparse.observe(1, 0, 1000000, 1);
    sparse.observe(2, 1000, 1000000, 2);
    QCOMPARE(sparse.position(1550), 1.5);
    sparse.observe(3, 2020, 1000000, 3);
    QVERIFY(std::abs(sparse.position(2550) - 2.5) < 0.01);
    QCOMPARE(sparse.position(4500), 3.0);

    RemoteScrollClock estimated;
    for (int ms = 0; ms <= 1000; ms += 25)
        estimated.observe(100 + ms, ms, 0, 100 + ms);
    QVERIFY(std::abs(estimated.position(1010) - estimated.position(1000) - 10) < 0.101);
}

void TestFrameTime::remoteWindowPauseAndClear()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    window.setExternalFrameClock(true);
    window.setFrameIntervalUs(1000);
    window.setSize(1000);
    store.beginLiveSession({});
    const QList<float> samples(1000, 1.f);
    store.appendFlatFrames(samples.constData(), 1000, 1);
    store.appendFlatFrames(samples.constData(), 100, 1); // 环形缓存已覆盖最初的 100 帧
    window.noteLiveFrames();
    const double pos = window.presentationEnd();
    QVERIFY(pos >= 1050 && pos < 1075);
    window.setPaused(true);
    const auto paused = window.currentRange();
    QCOMPARE(double(paused.firstFrameNumber + paused.count) - paused.fraction, pos);
    QVERIFY(std::isnan(window.presentationEnd()));
    QTest::qWait(180);
    QCOMPARE(store.totalFrames(), 1100);
    window.setPaused(false);
    store.clear();
    QVERIFY(std::isnan(window.presentationEnd()));
}

void TestFrameTime::liveScrollPauseAndClear()
{
    ChannelStore store(2000);
    TimeWindow window(&store);
    window.setSize(20);
    auto end = [&] {
        const auto r = window.currentRange();
        return double(r.firstFrameNumber + r.count) - r.fraction;
    };
    store.appendFrames({{1}, {2}});
    window.noteLiveFrames();
    QCOMPARE(end(), 2.0);
    QTest::qWait(160);
    store.appendFrames({{3}});
    window.noteLiveFrames();
    QTest::qWait(20);
    const double shown = end();
    QVERIFY(shown > 2 && shown < 3);
    QCOMPARE(store.valueAt(0, 2), 3.0f);
    QCOMPARE(window.displayLag(), 0);
    window.setPaused(true);
    QCOMPARE(end(), shown);
    store.appendFrames({{4}});
    window.noteLiveFrames();
    QTest::qWait(25);
    QCOMPARE(end(), shown);
    window.setPaused(false);
    QVERIFY(std::abs(end() - shown) < 0.05);
    store.clear();
    QCOMPARE(end(), 0.0);
    store.appendFrames({{5}});
    window.noteLiveFrames();
    QCOMPARE(end(), 1.0);
    window.setTriggerEnabled(true);
    QTest::qWait(25);
    store.appendFrames({{6}});
    window.noteLiveFrames();
    QVERIFY(std::isnan(window.presentationEnd()));
}

void TestFrameTime::scrollClockRejectsPacketJitter()
{
    for (double speed : {0.5, 1.0, 2.0}) {
        ScrollClock clock; clock.reset(0, 0);
        double before = 0, lastPaint = 0;
        std::vector<double> velocities;
        qint64 total = 0;
        for (int wall = 0; wall <= 12000; ++wall) {
            // 每 10 ms 成批到达 28/29 帧，批次交错延迟 0/6 ms；原始收包位置每个刷新周期的速度会抖动。
            const int data = int(wall * speed);
            if (wall % 10 == (wall / 10 % 2 ? 6 : 0)) {
                total = qint64(data / 10) * 29;
                const double atPacket = clock.position(wall);
                clock.observe(total, wall, data, speed);
                if (wall > 2000) QVERIFY(std::abs(clock.position(wall) - atPacket) < 1e-6);
            }
            const double current = clock.position(wall);
            QVERIFY(current >= before - 1e-8);
            QVERIFY(current <= total + 1e-8);
            before = current;
            if (wall % 8 == 0) {
                if (wall > 4000) velocities.push_back((current - lastPaint) / 8);
                lastPaint = current;
            }
        }
        std::sort(velocities.begin(), velocities.end());
        const double nominal = 2.9 * speed;
        qInfo() << "显示时钟倍速" << speed << "速度p05/p95" << velocities[velocities.size()/20]
            << velocities[velocities.size()*19/20] << "目标" << nominal;
        QVERIFY(velocities[velocities.size()/20] > nominal * .97);
        QVERIFY(velocities[velocities.size()*19/20] < nominal * 1.03);
    }
}

void TestFrameTime::scrollClockLoopStallAndReset()
{
    ScrollClock clock; clock.reset(0, 0);
    for (int t = 0; t <= 3000; t += 10) clock.observe(t * 3, t, t, 1);
    const double before = clock.position(3010);
    clock.observe(9030, 3010, 0, 1); // 循环时录制时间归零，总帧号继续增加。
    QCOMPARE(clock.position(3010), before);
    QVERIFY(clock.position(3020) > before);
    QCOMPARE(clock.position(5000), 9030.0); // 文件结束、数据停下后恰好排空，不外推未收到的样本。
    clock.observe(9060, 5010, 2000, 1);
    QVERIFY(clock.position(5010) <= 9060);
    clock.reset(0, 6000);
    QCOMPARE(clock.position(7000), 0.0);
    clock.observe(10, 7000, 300, 1);
    QVERIFY(clock.position(7000) <= 10);
}

void TestFrameTime::stalledPlaybackDoesNotRaceToCatchUp()
{
    ScrollClock clock; clock.reset(0, 0);
    for (int t = 0; t <= 3000; t += 10) clock.observe(t * 3, t, t, 1);
    // 模拟主线程延迟 200 ms，随后解码补上积压。显示位置连续，不能突然高速追赶。
    const double before = clock.position(3200);
    clock.observe(9600, 3200, 3200, 1);
    QCOMPARE(clock.position(3200), before);
    for (int t = 3210; t <= 5000; t += 10) {
        clock.observe(t * 3, t, t, 1);
        const double velocity = (clock.position(t + 5) - clock.position(t)) / 5;
        QVERIFY(velocity > 2.94 && velocity < 3.06);
    }
}

void TestFrameTime::shortLoopAccumulatesRateSamples()
{
    ScrollClock clock; clock.reset(0, 0);
    qint64 frames = 0;
    for (int cycle = 0; cycle < 200; ++cycle) {
        const double time = cycle * 10.0;
        clock.observe(++frames, time, 0, 1);
        clock.observe(++frames, time + 10, 10, 1);
    }
    // 每轮只有 10 ms，不能每次归零后永远等不够 100 ms，导致画面一直空白。
    QVERIFY(clock.position(2000) > 350);
    QVERIFY(clock.position(2000) <= frames);
    const double delta = clock.position(2005) - clock.position(2000);
    QVERIFY(delta > .95 && delta < 1.05);
}

void TestFrameTime::shortPlaybackAndSparseFramesDrain()
{
    ScrollClock clock; clock.reset(0, 0);
    clock.observe(3, 5, 5, 1); // 文件总共只有一包，无法估计采样率。
    QCOMPARE(clock.position(50), 0.0);
    QCOMPARE(clock.position(105), 3.0);
    clock.observe(4, 2000, 2000, 1); // 长停顿后只有一帧，同样必须在缓冲后排空。
    QCOMPARE(clock.position(2000), 3.0);
    QCOMPARE(clock.position(2100), 4.0);
}

void TestFrameTime::playbackPauseAndResume_data()
{
    QTest::addColumn<int>("windowSize");
    QTest::newRow("full-window") << 500;
    QTest::newRow("partially-filled-window") << 5000;
}

void TestFrameTime::playbackPauseAndResume()
{
    QFETCH(int, windowSize);
    ChannelStore store(20000);
    TimeWindow window(&store); window.setSize(windowSize); window.setPlaybackScrollEnabled(true);
    // 录制时间用真实经过的时间(跟真的回放一样，包按录制时的间隔到)。以前写死每包 10 ms，
    // 慢机器上 qWait(10) 实际等了二三十毫秒，录制时间跟到达时间对不上，显示延迟就算偏了(macOS 打包时失败)
    QElapsedTimer recording; recording.start();
    // 先等再送：送完最后一包马上检查。反过来的话，慢机器上最后那次 qWait(10) 可能等了 100 ms 以上，
    // 显示早就追上了最新数据(显示延迟就是 100 ms)，「显示比最新晚」那一项就失败(macOS 打包时失败过)
    auto feed = [&] {
        QTest::qWait(10);
        store.appendFrames(QList<QList<float>>(30, {1.0f}));
        window.notePlaybackFrames(double(recording.elapsed()), 1);
    };
    while (recording.elapsed() <= 300)
        feed();
    auto end = [&] { const auto r = window.currentRange(); return double(r.firstFrameNumber + r.count) - r.fraction; };
    const double sharedFrame = end();
    QThread::msleep(5);
    QCOMPARE(end(), sharedFrame); // 同一次界面事件中的多个图，描线耗时不同也要共用时间位置。
    QCoreApplication::processEvents();
    const double displayed = end();
    QVERIFY(displayed < store.totalFrames() - 20);
    window.setPaused(true);
    QVERIFY(std::abs(end() - displayed) < 10);
    const double paused = end();
    for (const qint64 until = recording.elapsed() + 100; recording.elapsed() <= until;)
        feed();
    QCOMPARE(end(), paused);
    window.setPaused(false);
    QVERIFY(std::abs(end() - paused) < 10); // 继续动画从看见的画面开始，不叠加两次显示延迟。
    QTest::qWait(20);
    QVERIFY(end() > paused);
    window.setPaused(true);
    const double stopped = end(); QTest::qWait(30); QCOMPARE(end(), stopped);
    store.clear(); QCOMPARE(end(), 0.0);
    window.setPlaybackScrollEnabled(false); window.setPaused(false);
    store.appendFrames({{1}, {2}, {3}});
    QCOMPARE(end(), 3.0); // 其它数据源没有显示延迟。
    store.setCapacity(ChannelStore::kMinCapacity); window.setSize(10); window.setPlaybackScrollEnabled(true);
    store.appendFrames(QList<QList<float>>(2000, {1.0f})); window.notePlaybackFrames(100, 1);
    const auto bounded = window.currentRange();
    QCOMPARE(bounded.count, qsizetype(10));
    QVERIFY(bounded.first >= 0 && bounded.first + bounded.count <= store.bufferedFrames());
}

// 数值类控件跟示波器停在同一刻：实时 lag 是 0；暂停后新数据进来 lag 跟着涨，读到的还是暂停那一刻；往回翻看时跟着变
void TestFrameTime::pausedDisplayLag()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(20);
    QList<QList<float>> frames;
    for (int i = 0; i < 100; ++i) frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    QCOMPARE(window.displayLag(), qsizetype(0));
    QVERIFY(!window.isFrozen());
    QCOMPARE(store.valueBefore(0, window.displayLag()), 99.0f);

    window.setPaused(true);
    QVERIFY(window.isFrozen());
    frames.clear();
    for (int i = 100; i < 150; ++i) frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    QCOMPARE(window.displayLag(), qsizetype(50));
    QCOMPARE(store.valueBefore(0, window.displayLag()), 99.0f);
    window.scrollBy(10);
    QCOMPARE(store.valueBefore(0, window.displayLag()), 89.0f);

    // 最新一帧是 NaN：往前找有效值取 149；lookback = 1 只看那一帧(NaN)
    store.appendFrames({{std::numeric_limits<float>::quiet_NaN()}});
    QCOMPARE(store.valueBefore(0, 0), 149.0f);
    QVERIFY(std::isnan(store.valueBefore(0, 0, 1)));
}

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

void TestFrameTime::receiveBatchTimes()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000);
    store.beginLiveSession({});
    store.appendFrames({{0}, {1}, {2}});
    window.noteReceivedBatch(1.0);
    store.appendFrames({{3}, {4}});
    window.noteReceivedBatch(1.004);
    store.appendFrames({{5}, {6}});
    window.noteReceivedBatch(1.024);
    QCOMPARE(window.timeOfFrame(6), 0.006);
    window.setTiming(TimeWindow::Timing::Received);
    QVERIFY(window.hasReceiveTimes());
    QVERIFY(std::abs(window.timeOfFrame(0)) < 1e-9);
    QCOMPARE(window.timeOfFrame(6) - window.timeOfFrame(4), 0.020);
    QCOMPARE(window.timeOfFrame(5) - window.timeOfFrame(4), 0.010);
    QCOMPARE(window.frameOfTime(window.timeOfFrame(4.5), 0, 6), 4.5);
    window.updateMeasuredRate(500);
    QCOMPARE(window.timeOfFrame(6) - window.timeOfFrame(2), 0.024);
    window.setPaused(true);
    window.setTiming(TimeWindow::Timing::Measured);
    QCOMPARE(window.timeOfFrame(6) - window.timeOfFrame(2), 0.008);
    window.setTiming(TimeWindow::Timing::Received);
    window.stopLiveSession();
    QCOMPARE(window.timeOfFrame(6) - window.timeOfFrame(2), 0.024);
    store.clear();
    QVERIFY(!window.hasReceiveTimes());
    QCOMPARE(window.frameIntervalUs(), 1000.0);
}

void TestFrameTime::cachedRateAcrossModes()
{
    using Timing = TimeWindow::Timing;
    ChannelStore store(100);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    connect(&meter, &FrameRateMeter::firstRateAvailable, &window, &TimeWindow::updateMeasuredRate);
    store.beginLiveSession({});
    store.appendFrames({{0}, {1}, {2}});
    window.setFrameIntervalUs(1000);
    QSignalSpy changed(&window, &TimeWindow::changed);
    meter.addSample(0, 1);
    meter.addSample(600, 301);
    QCOMPARE(window.lastMeasuredIntervalUs(), 2000.0);
    for (int i = 1; i <= 1000; ++i)
        window.updateMeasuredRate(i);
    QCOMPARE(changed.count(), 0);
    QVERIFY(!window.usingMeasuredRate());
    window.setFrameIntervalUs(3000);
    window.setPaused(true);
    window.updateMeasuredRate(250);
    QCOMPARE(window.timeOfFrame(2), 0.006);
    window.setTiming(Timing::Measured);
    QCOMPARE(window.timeOfFrame(2), 0.002);
    window.setPaused(false);
    window.setTimestampChannel("CH0", 1000, Timing::Manual);
    window.updateMeasuredRate(2000);
    QCOMPARE(window.timeOfFrame(2), 0.002);
    window.setPaused(true);
    window.setTimestampChannel({}, 1000);
    window.stopLiveSession();
    window.setTiming(Timing::Measured);
    QCOMPARE(window.frameIntervalUs(), 500.0);
    QCOMPARE(window.timeOfFrame(2), 0.001);
    window.setTiming(Timing::Manual);
    QCOMPARE(window.timeOfFrame(2), 0.006);
    window.setTiming(Timing::Measured);
    store.beginLiveSession({});
    QVERIFY(!window.usingMeasuredRate());
    QCOMPARE(window.frameIntervalUs(), 3000.0);
    QCOMPARE(window.timeOfFrame(2), 0.001);
    window.setPaused(false);
    window.updateMeasuredRate(500);
    store.clear();
    QCOMPARE(window.lastMeasuredIntervalUs(), 0.0);
}

void TestFrameTime::followMeasuredRate()
{
    ChannelStore store(2000);
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000);
    QVERIFY(window.timing() == TimeWindow::Timing::Manual);
    window.setTiming(TimeWindow::Timing::Measured);
    window.updateMeasuredRate(500);  // 没有实时连接，不能跟随回放速度
    QCOMPARE(window.frameIntervalUs(), 1000.0);
    store.beginLiveSession({});
    window.updateMeasuredRate(2000);
    QCOMPARE(window.manualFrameIntervalUs(), 1000.0);
    QCOMPARE(window.frameIntervalUs(), 500.0);
    QCOMPARE(window.timeOfFrame(1045) - window.timeOfFrame(100), 0.4725);
    QCOMPARE(window.frameOfTime(0.25, 0, 999), 500.0);
    window.updateMeasuredRate(0);
    window.updateMeasuredRate(std::numeric_limits<double>::quiet_NaN());
    QCOMPARE(window.frameIntervalUs(), 500.0);
    window.setPaused(true);
    window.updateMeasuredRate(500);
    QCOMPARE(window.frameIntervalUs(), 500.0);
    window.setPaused(false);
    window.updateMeasuredRate(500);
    QCOMPARE(window.frameIntervalUs(), 2000.0);
    window.setExternalFrameClock(true);
    window.updateMeasuredRate(2000);
    QCOMPARE(window.frameIntervalUs(), 2000.0);
    window.setExternalFrameClock(false);
    window.setTiming(TimeWindow::Timing::Manual);
    QCOMPARE(window.frameIntervalUs(), 1000.0);
    window.setTiming(TimeWindow::Timing::Measured);
    window.updateMeasuredRate(2000);
    window.stopLiveSession();
    window.updateMeasuredRate(500);
    QCOMPARE(window.frameIntervalUs(), 500.0);
    window.setTimestampChannel("t", 1000);
    QVERIFY(window.timing() == TimeWindow::Timing::Manual);
    QVERIFY(!window.usingMeasuredRate());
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

// 波形图和 3D 轨迹的时间轴视角共用的滚轮缩放：平滑过渡到目标点数；暂停时鼠标处那一帧不动
void TestFrameTime::timeWindowZoomBy()
{
    ChannelStore store(5000);
    QList<QList<float>> frames;
    for (int i = 0; i < 2000; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    TimeWindow window(&store);
    window.setSize(400);

    // 实时滚动：以最右边为中心，点数慢慢变到目标
    window.zoomBy(0.5, 0.5);
    QCOMPARE(window.size(), qsizetype(400));  // 不是一下跳过去
    QTRY_COMPARE_WITH_TIMEOUT(window.size(), qsizetype(200), 2000);
    QCOMPARE(window.currentRange().first + window.currentRange().count, qsizetype(2000));

    // 暂停后以中间那一帧为中心放大
    window.setSize(400);
    window.setPaused(true);
    window.scrollByFrames(-500.0);
    const TimeWindow::Range before = window.currentRange();
    const double anchor = double(before.first) - before.fraction + 0.5 * double(before.count - 1);
    window.zoomBy(0.5, 0.5);
    QTRY_COMPARE_WITH_TIMEOUT(window.size(), qsizetype(200), 2000);
    const TimeWindow::Range after = window.currentRange();
    const double anchorAfter = double(after.first) - after.fraction + 0.5 * double(after.count - 1);
    QVERIFY2(std::abs(anchorAfter - anchor) <= 1.0, qPrintable(QStringLiteral("%1 -> %2").arg(anchor).arg(anchorAfter)));

    // 点数多时最后那一截不拖着：离目标不到千分之二直接到位(每变一个点波形图都要整张重画)。
    // 一阶低通时间常数 60 ms，走到千分之二大约 0.4 秒；以前要等到差半个点，多拖好几百毫秒
    ChannelStore big(50000);
    QList<QList<float>> many;
    for (int i = 0; i < 40000; ++i)
        many.append(QList<float>{float(i)});
    big.appendFrames(many);
    TimeWindow wide(&big);
    wide.setSize(20000);
    QList<qsizetype> sizes;  // 过渡中每一步的点数
    connect(&wide, &TimeWindow::changed, &wide, [&] { sizes.append(wide.size()); });
    wide.zoomBy(0.5, 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(!wide.isZooming(), 2000);
    QCOMPARE(wide.size(), qsizetype(10000));
    for (qsizetype size : std::as_const(sizes)) {
        // 中间的每一步都离目标千分之二以上：到了那么近就直接跳到目标，不再一点一点挪
        QVERIFY2(size == 10000 || std::abs(double(size) - 10000.0) >= 10000.0 * 0.002 - 1.0, qPrintable(QString::number(size)));
    }
}

// 时间轴滑条的平滑滚动：不一下跳过去，慢慢跟到目标；连着滚时目标累加
void TestFrameTime::timeWindowSmoothScroll()
{
    ChannelStore store(5000);
    QList<QList<float>> frames;
    for (int i = 0; i < 2000; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    TimeWindow window(&store);
    window.setSize(400);

    window.scrollBySmoothly(100.0);  // 没暂停：不起作用
    QVERIFY(!window.isScrolling());

    window.setPaused(true);
    window.scrollBySmoothly(100.0);
    window.scrollBySmoothly(100.0);  // 连着滚两格：目标是 200
    QCOMPARE(window.currentRange().scrolledBack, qint64(0));  // 不是一下跳过去
    QTest::qWait(50);
    const TimeWindow::Range mid = window.currentRange();
    const double midBack = double(mid.scrolledBack) + mid.fraction;
    QVERIFY2(midBack > 0.0 && midBack < 200.0, qPrintable(QString::number(midBack)));
    QTRY_VERIFY_WITH_TIMEOUT(!window.isScrolling(), 8000);
    QCOMPARE(window.currentRange().scrolledBack, qint64(200));

    // 目标超出数据：停在最老的数据上，不会一直跑
    window.scrollBackSmoothly(1e9);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isScrolling(), 8000);
    QCOMPARE(window.currentRange().scrolledBack, window.maxScrollBack());

    // 暂停后又进来数据：能往新数据那边翻(目标为负)，画面先不动，再滑过去
    window.scrollBackSmoothly(0.0);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isScrolling(), 8000);
    QList<QList<float>> more;
    for (int i = 0; i < 100; ++i)
        more.append(QList<float>{float(2000 + i)});
    store.appendFrames(more);
    const qint64 lastShown = window.currentRange().firstFrameNumber + window.currentRange().count;
    QCOMPARE(lastShown, qint64(2000));  // 暂停中：还停在暂停那一刻
    window.scrollBackSmoothly(-60.0);
    QCOMPARE(window.currentRange().firstFrameNumber + window.currentRange().count, lastShown);  // 画面没跳
    QTRY_VERIFY_WITH_TIMEOUT(!window.isScrolling(), 8000);
    QCOMPARE(window.currentRange().firstFrameNumber + window.currentRange().count, qint64(2060));

    // 别的滚动打断它
    window.scrollBackSmoothly(0.0);
    window.scrollBy(10);
    QVERIFY(!window.isScrolling());
}

// 「设置」→「数据」改缓冲区大小：数据留着(改小留最新的)，帧号接着数，显示的点数不超过新的大小
void TestFrameTime::storeCapacityChange()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    window.setSize(800);
    QList<QList<float>> frames;
    for (int i = 0; i < 1500; ++i)  // 存满并且绕了半圈
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    QCOMPARE(store.bufferedFrames(), 1000);

    QSignalSpy changed(&window, &TimeWindow::changed);
    store.setCapacity(5000);  // 改大：1000 帧都在，顺序没乱
    QCOMPARE(store.capacity(), 5000);
    QCOMPARE(store.bufferedFrames(), 1000);
    QCOMPARE(store.totalFrames(), 1500);
    QCOMPARE(store.valueAt(0, 500), 500.0f);
    QCOMPARE(store.valueAt(0, 1499), 1499.0f);
    QVERIFY(changed.size() >= 1);

    frames.clear();
    for (int i = 1500; i < 4000; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    QCOMPARE(store.bufferedFrames(), 3500);  // 新的大小真的用上了
    QCOMPARE(store.valueAt(0, 500), 500.0f);

    store.setCapacity(2000);  // 改小：留最新的 2000 帧
    QCOMPARE(store.bufferedFrames(), 2000);
    QVERIFY(std::isnan(store.valueAt(0, 1999)));
    QCOMPARE(store.valueAt(0, 2000), 2000.0f);
    QCOMPARE(store.valueAt(0, 3999), 3999.0f);
    store.appendFrames({{4000.0f}});
    QCOMPARE(store.valueAt(0, 4000), 4000.0f);
    QCOMPARE(store.valueAt(0, 2001), 2001.0f);

    window.setSize(1800);
    store.setCapacity(1);  // 太小：按最小的 1000 帧
    QCOMPARE(store.capacity(), ChannelStore::kMinCapacity);
    QCOMPARE(window.size(), 1000);
    QCOMPARE(window.currentRange().count, 1000);
}

// 设备说只有 2 路：上次留下的空占位通道删掉，function 往前挪；收到过数据的不删
void TestFrameTime::trimEmptyChannels()
{
    ChannelStore store(1000);
    store.ensureActualChannels(6);  // 恢复布局时按上次的设备补出来的 6 个空通道
    const int function = store.addVirtualChannel(QStringLiteral("f"), QString(), Qt::red, 3);  // function 在第 3 号
    QCOMPARE(function, 3);
    QCOMPARE(store.count(), 7);
    store.appendFrames({{1.0f, 2.0f}});  // 新设备只发 2 路

    QSignalSpy removed(&store, &ChannelStore::virtualChannelRemoved);
    QCOMPARE(store.trimEmptyActualChannels(2), 4);
    QCOMPARE(store.count(), 3);
    QCOMPARE(store.actualChannelCount(), 2);
    QCOMPARE(removed.size(), 4);
    QCOMPARE(store.channel(2).name, QStringLiteral("f"));  // function 挪到设备通道后面
    QVERIFY(store.channel(2).virtualChannel);
    QCOMPARE(store.valueAt(1, 0), 2.0f);
    // 再来一帧：设备通道照样写对位置
    store.appendFrames({{3.0f, 4.0f}});
    QCOMPARE(store.valueAt(0, 1), 3.0f);
    QCOMPARE(store.valueAt(1, 1), 4.0f);

    // 收到过数据的不删：设备 #CH 写了 1 路，实际在发 2 路
    QCOMPARE(store.trimEmptyActualChannels(1), 0);
    QCOMPARE(store.actualChannelCount(), 2);

    // 用户改的名字、单位跟着通道走：删掉的那些不要了，后面的往前挪(不然会安到别的通道上)
    ChannelStore named(1000);
    named.ensureActualChannels(5);
    named.setAlias(0, QStringLiteral("A相"));
    named.setAlias(3, QStringLiteral("极对数"));  // 空的旧通道上改过名
    const int f = named.addVirtualChannel(QStringLiteral("f"), QString(), Qt::red, 5);
    named.setAlias(f, QStringLiteral("功率"));
    named.setUnit(f, QStringLiteral("W"));
    named.appendFrames({{1.0f, 2.0f}});
    QCOMPARE(named.trimEmptyActualChannels(2), 3);
    QCOMPARE(named.count(), 3);
    QCOMPARE(named.alias(0), QStringLiteral("A相"));
    QCOMPARE(named.alias(2), QStringLiteral("功率"));  // function 挪到第 2 号，名字跟着
    QCOMPARE(named.unitOverride(2), QStringLiteral("W"));
    QCOMPARE(named.aliases().size(), 2);  // 「极对数」那个通道没了，名字也不留

    // 很早以前错拆出来的零星乱值：看整个缓冲区算「有数据」，只看最近的就不算
    ChannelStore garbage(1000);
    garbage.appendFrames({{1.0f, 2.0f, 8e15f, 3e14f}});  // 刚连上时一帧乱的
    for (int i = 0; i < 300; ++i)
        garbage.appendFrames({{1.0f, 2.0f}});
    QCOMPARE(garbage.trimEmptyActualChannels(2), 0);
    QCOMPARE(garbage.trimEmptyActualChannels(2, 200), 2);
    QCOMPARE(garbage.actualChannelCount(), 2);

    // 连上以后自动检查时：乱帧是这次连接的第一帧。窗口算上它就删不掉，跳过开头 50 帧才删得掉
    ChannelStore startup(1000);
    startup.appendFrames({QList<float>(33, 5.0f)});  // 没对齐时错拆出的 33 路
    for (int i = 0; i < 249; ++i)
        startup.appendFrames({QList<float>(14, 1.0f)});
    QCOMPARE(startup.trimEmptyActualChannels(14, 250), 0);
    QCOMPARE(startup.trimEmptyActualChannels(14, 250 - 50), 19);
    QCOMPARE(startup.actualChannelCount(), 14);
}

void TestFrameTime::deviceNamesPerConnection()
{
    ChannelStore store(100);
    ChannelProfiles profiles;
    profiles.setAll({{"1", {{{0, "1111"}}, {}, "board", 1}}}, {}, &store);
    profiles.beginConnection(&store);
    store.applyMeta({{"Ia", "A"}, {"转速", "rpm"}});
    store.setStaticValues({{"模式", ""}}, {2});
    store.addVirtualChannel("计算", "W", Qt::red);
    store.appendFrames({{1, 2}});
    profiles.selectTemplate("1", &store);
    QCOMPARE(store.channel(0).name, QString("1111"));
    QVERIFY(store.channel(1).unnamed());
    profiles.selectAutomatic(&store);
    QCOMPARE(store.channel(1).name, QString("转速"));
    QCOMPARE(store.channel(1).unit, QString("rpm"));

    // 相同串口重连，ChannelStore 未 reset。手动模板保留，切回自动不能借用上次的 #CH。
    profiles.selectTemplate("1", &store);
    profiles.endConnection();
    profiles.beginConnection(&store);
    QCOMPARE(store.channel(0).name, QString("1111"));
    profiles.selectAutomatic(&store);
    QVERIFY(store.channel(0).unnamed());
    QVERIFY(store.channel(1).unnamed());
    QVERIFY(store.channel(1).unit.isEmpty());
    QCOMPARE(store.findChannel("转速"), -1);
    QCOMPARE(store.latestValue(1), 2.0f);
    QCOMPARE(store.channel(2).name, QString("模式"));
    QCOMPARE(store.channel(3).unit, QString("W"));

    profiles.receiveDeviceId("board", &store);
    QCOMPARE(store.channel(0).name, QString("1111"));
    store.applyMeta({{"U", "V"}, {"Iq", "A"}});
    QCOMPARE(store.channel(1).name, QString("Iq"));
    profiles.endConnection();
    profiles.beginConnection(&store);
    QVERIFY(profiles.current().isEmpty());
    QVERIFY(store.channel(0).unnamed());
    QVERIFY(store.channel(1).unit.isEmpty());
    store.applyMeta({{"新名称", "V"}});
    QCOMPARE(store.channel(0).name, QString("新名称"));
    QVERIFY(store.channel(1).unnamed());
    store.reset();
    store.appendFrames({{1}});
    QVERIFY(store.channel(0).unnamed());
    QVERIFY(store.channel(0).unit.isEmpty());
}

// 自动化按名字找通道：显示的名字 → 地址 → 设备给的名字；改了名按地址照样找得到
void TestFrameTime::findChannelByAddress()
{
    ChannelStore store(100);
    store.setAddresses({QStringLiteral("40001"), QStringLiteral("40002")});
    store.applyMeta({{QStringLiteral("转速"), QString()}, {QStringLiteral("40002"), QString()}});
    store.setAlias(0, QStringLiteral("A相"));
    QCOMPARE(store.findChannel(QStringLiteral("A相")), 0);   // 改的名字
    QCOMPARE(store.findChannel(QStringLiteral("40001")), 0); // 地址
    QCOMPARE(store.findChannel(QStringLiteral("转速")), 0);  // 设备给的名字
    QCOMPARE(store.findChannel(QStringLiteral("40002")), 1);
    QCOMPARE(store.findChannel(QStringLiteral("没有")), -1);
    QCOMPARE(store.findChannel(QString()), -1);
    // 名字优先：别的通道改名叫 "40002" 时，按名字找到它
    store.setAlias(0, QStringLiteral("40002"));
    QCOMPARE(store.findChannel(QStringLiteral("40002")), 0);
}

QTEST_GUILESS_MAIN(TestFrameTime)
// 时间戳通道：时刻按设备给的时间算，丢帧(时间戳跳一大截)也准；没有时间戳照旧 n × Δt
void TestFrameTime::timestampFallback()
{
    using Timing = TimeWindow::Timing;
    ChannelStore store(100);
    TimeWindow window(&store);
    store.beginLiveSession({});
    window.setFrameIntervalUs(1000);
    window.setTimestampChannel("CH0", 1000, Timing::Measured);
    store.appendFrames({{10}, {20}});
    window.noteReceivedBatch(1.0);
    window.noteLiveFrames();
    window.updateMeasuredRate(2000);
    QVERIFY(window.hasTimestamp());
    QCOMPARE(window.frameIntervalUs(), 10000.0);
    QCOMPARE(window.timeOfFrame(1), 0.020);

    const float missing = std::numeric_limits<float>::quiet_NaN();
    store.appendFrames({{missing}, {missing}});
    window.noteReceivedBatch(1.008);
    window.noteLiveFrames();
    QVERIFY(!window.hasTimestamp());
    QCOMPARE(window.frameIntervalUs(), 500.0);
    QCOMPARE(window.timeOfFrame(3) - window.timeOfFrame(1), 0.001);
    window.setTimestampChannel("CH0", 1000, Timing::Received);
    QVERIFY(window.hasReceiveTimes());
    QCOMPARE(window.timeOfFrame(3) - window.timeOfFrame(1), 0.008);
    window.setTimestampChannel("CH0", 1000, Timing::Manual);
    QCOMPARE(window.frameIntervalUs(), 1000.0);
    QCOMPARE(window.timeOfFrame(3) - window.timeOfFrame(1), 0.002);
    window.setTimestampChannel("CH0", 1000);
    QCOMPARE(window.frameIntervalUs(), 10000.0);  // 旧配置沿用上次有效间隔
    QCOMPARE(window.timeOfFrame(3) - window.timeOfFrame(1), 0.020);

    window.setTimestampChannel("CH0", 1000, Timing::Received);
    store.appendFrames({{50}, {50}});
    window.noteReceivedBatch(1.012);
    QVERIFY(!window.hasTimestamp());
    store.appendFrames({{60}, {70}});
    window.noteReceivedBatch(1.016);
    window.noteLiveFrames();
    QVERIFY(window.hasTimestamp());
    QVERIFY(!window.hasReceiveTimes());
    QCOMPARE(window.timeOfFrame(7) - window.timeOfFrame(6), 0.010);
    QCOMPARE(window.manualFrameIntervalUs(), 1000.0);
}

void TestFrameTime::timestampChannel()
{
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("t"), QStringLiteral("ms")}, {QStringLiteral("v"), QString()}});
    // 每帧 10 ms，第 3 帧之后丢了 5 帧(时间戳从 30 跳到 90)
    const QList<float> stamps{0, 10, 20, 30, 90, 100, 110};
    QList<QList<float>> frames;
    for (float t : stamps)
        frames.append({t, 1.0f});
    store.appendFrames(frames);

    TimeWindow window(&store);
    window.setFrameIntervalUs(10000.0);
    QVERIFY(!window.hasTimestamp());
    QCOMPARE(window.timeOfFrame(4), 0.04);
    QCOMPARE(window.frameOfTime(0.04, 0, 6), 4.0);

    QSignalSpy changed(&window, &TimeWindow::changed);
    window.setTimestampChannel(QStringLiteral("t"), 1000.0);
    QCOMPARE(changed.size(), 1);
    QVERIFY(window.hasTimestamp());
    QCOMPARE(window.timeOfFrame(4), 0.09);           // 设备说第 4 帧是 90 ms
    QCOMPARE(window.timeOfFrame(3.5), 0.06);         // 两帧之间插值
    QCOMPARE(window.frameOfTime(0.06, 0, 6), 3.5);   // 反过来
    QCOMPARE(window.frameOfTime(-1.0, 0, 6), 0.0);   // 超出范围：贴边
    QCOMPARE(window.frameOfTime(5.0, 0, 6), 6.0);
    // 平均间隔按时间戳实测：(110 − 0) / 6 帧
    QVERIFY(qAbs(window.frameIntervalUs() - 110000.0 / 6.0) < 1e-6);
    QCOMPARE(window.manualFrameIntervalUs(), 10000.0);  // 填的 Δt 留着
    // 缓冲区外的帧按最近一个有值的帧推
    QVERIFY(qAbs(window.timeOfFrame(7) - (0.11 + 0.11 / 6.0)) < 1e-9);

    // 通道不存在：当没设，按 Δt 算
    window.setTimestampChannel(QStringLiteral("没有这个"), 1000.0);
    QVERIFY(!window.hasTimestamp());
    QCOMPARE(window.frameIntervalUs(), 10000.0);
    QCOMPARE(window.timeOfFrame(4), 0.04);
    window.setTimestampChannel(QString(), 1000.0);
    QVERIFY(window.timestampChannel().isEmpty());
}

// 设备代号 #ID：解码器认出来；按代号记、换通道名和单位
void TestFrameTime::automaticChannelTemplates()
{
    ChannelStore store(100);
    store.applyMeta({{"Speed", "rpm"}});
    ChannelProfiles profiles;
    profiles.setAll({{"Drive", {{{0, "转速"}}, {}, "motor"}}, {"Other", {{{0, "电流"}}, {}, {}}}}, {}, &store);
    profiles.receiveDeviceId("motor", &store);
    QCOMPARE(store.channel(0).name, QString("转速"));
    store.setAlias(0, "速度");
    profiles.receiveDeviceId("motor", &store);
    QCOMPARE(store.channel(0).name, QString("速度"));
    profiles.receiveDeviceId("unknown", &store);
    QCOMPARE(profiles.ids().size(), 2);
    QCOMPARE(store.channel(0).name, QString("Speed"));
    store.setAlias(0, "临时");
    profiles.receiveDeviceId("unknown", &store);
    QCOMPARE(store.alias(0), QString("临时"));
    profiles.beginConnection(&store);
    QVERIFY(store.alias(0).isEmpty());
    profiles.selectTemplate("Other", &store);
    profiles.beginConnection(&store);
    profiles.receiveDeviceId("motor", &store);
    QCOMPARE(store.channel(0).name, QString("电流"));
    profiles.selectAutomatic(&store);
    QCOMPARE(store.channel(0).name, QString("速度"));
    profiles.beginConnection(&store);
    QVERIFY(profiles.current().isEmpty());
    QVERIFY(profiles.deviceId().isEmpty());
}

void TestFrameTime::deviceIdProfiles()
{
    StreamDecoder decoder;
    QSignalSpy ids(&decoder, &StreamDecoder::deviceIdReceived);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    decoder.feed("#ID  电机板v2 \n#ID \nhello\n");
    QCOMPARE(ids.size(), 1);
    QCOMPARE(ids.first().first().toString(), QStringLiteral("电机板v2"));
    QCOMPARE(texts.size(), 2);  // 「#ID 」后面没写代号：照普通文字显示，用户看得到写错了

    // 「仅 JustFloat」模式：波形帧中间插一行 #ID / #CH(还拆成两段到)，照样认，帧不受影响；别的文字照旧不认
    auto frame = [](float a, float b) {
        QByteArray bytes(reinterpret_cast<const char *>(&a), 4);
        bytes.append(reinterpret_cast<const char *>(&b), 4);
        bytes.append("\x00\x00\x80\x7f", 4);
        return bytes;
    };
    StreamDecoder justFloat;
    justFloat.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy jfIds(&justFloat, &StreamDecoder::deviceIdReceived);
    QSignalSpy jfChannels(&justFloat, &StreamDecoder::channelInfoReceived);
    QSignalSpy jfFrames(&justFloat, &StreamDecoder::framesDecoded);
    QSignalSpy jfTexts(&justFloat, &StreamDecoder::textReceived);
    justFloat.feed(frame(1, 2) + frame(3, 4) + frame(5, 6) + "#ID ab");
    justFloat.feed(QByteArray("c\n#CH Ia[A],Ib[A]\n") + frame(7, 8));
    QCOMPARE(jfIds.size(), 1);
    QCOMPARE(jfIds.first().first().toString(), QStringLiteral("abc"));
    QCOMPARE(jfChannels.size(), 1);
    QCOMPARE(jfTexts.size(), 0);
    QList<QList<float>> all;
    for (const QList<QVariant> &signal : jfFrames)
        all += signal.first().value<QList<QList<float>>>();
    QCOMPARE(all.size(), 4);
    QCOMPARE(all.last(), (QList<float>{7, 8}));

    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("CH0"), QString()}, {QStringLiteral("CH1"), QString()}});
    store.setAlias(0, QStringLiteral("Ia"));  // 用代号以前改的名字
    ChannelProfiles profiles;
    // 第一次收到代号：现在的名字记在它下面，不丢
    ChannelProfiles::Result r = profiles.switchTo(QStringLiteral("电机板v2"), &store);
    QVERIFY(r.changed);
    QVERIFY(!r.known);
    QCOMPARE(r.names, 1);
    QCOMPARE(store.alias(0), QStringLiteral("Ia"));
    store.setAlias(1, QStringLiteral("Ib"));
    store.setUnit(1, QStringLiteral("A"));
    // 同一个代号重发：什么都不做
    QVERIFY(!profiles.switchTo(QStringLiteral("电机板v2"), &store).changed);
    // 换了一块板子：新代号从设备给的名字开始
    r = profiles.switchTo(QStringLiteral("编码器板"), &store);
    QVERIFY(r.changed && !r.known);
    QVERIFY(store.alias(0).isEmpty());
    QCOMPARE(store.channel(0).name, QStringLiteral("CH0"));
    store.setAlias(0, QStringLiteral("角度"));
    // 换回来：套用存的名字和单位
    r = profiles.switchTo(QStringLiteral("电机板v2"), &store);
    QVERIFY(r.known);
    QCOMPARE(r.names, 2);
    QCOMPARE(store.channel(0).name, QStringLiteral("Ia"));
    QCOMPARE(store.channel(1).name, QStringLiteral("Ib"));
    QCOMPARE(store.channel(1).unit, QStringLiteral("A"));

    // 为模板配置独立的 deviceId 后，可通过 deviceId 切换；followDevice 清空覆盖但保留模板
    auto allProfiles = profiles.all();
    allProfiles[QStringLiteral("电机板v2")].deviceId = QStringLiteral("motor-v2");
    profiles.setAll(allProfiles, QStringLiteral("编码器板"), &store);
    r = profiles.switchTo(QStringLiteral("motor-v2"), &store);
    QVERIFY(r.changed && r.known);
    QCOMPARE(profiles.current(), QStringLiteral("电机板v2"));
    QCOMPARE(store.channel(0).name, QStringLiteral("Ia"));
    QVERIFY(profiles.followDevice(&store));
    QVERIFY(profiles.current().isEmpty());
    QVERIFY(store.alias(0).isEmpty());
    QCOMPARE(store.channel(0).name, QStringLiteral("CH0"));
    QVERIFY(!profiles.followDevice(&store));
    r = profiles.switchTo(QStringLiteral("motor-v2"), &store);
    QVERIFY(r.changed && r.known);
    QCOMPARE(store.channel(0).name, QStringLiteral("Ia"));

    // 存进布局再读回来：当前代号和两份名字都在
    profiles.capture(store);
    ChannelProfiles loaded;
    loaded.fromJson(profiles.toJson());
    QCOMPARE(loaded.current(), QStringLiteral("电机板v2"));
    QCOMPARE(loaded.ids().size(), 2);
    QCOMPARE(loaded.profile(QStringLiteral("编码器板"))->names.value(0), QStringLiteral("角度"));
    QVERIFY(loaded.remove(QStringLiteral("电机板v2")));
    QVERIFY(loaded.current().isEmpty());
    // 老布局没有：不用代号
    ChannelProfiles empty;
    empty.fromJson(QJsonObject());
    QVERIFY(empty.current().isEmpty());
    QVERIFY(empty.ids().isEmpty());
}

#include "tst_frametime.moc"
