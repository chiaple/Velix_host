// 波形触发(EdgeTrigger、TimeWindow 的触发模式)、自动测量(Measure)和谐波表(Spectrum::harmonics)
#include <QSignalSpy>
#include <QElapsedTimer>
#include <QTest>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "analysis/measure.h"
#include "analysis/spectrum.h"
#include "data/channelstore.h"
#include "data/edgetrigger.h"
#include "data/timewindow.h"

namespace {

constexpr double kPi = 3.14159265358979323846;

void append(ChannelStore &store, const std::vector<float> &values)
{
    QList<QList<float>> frames;
    for (float v : values)
        frames.append(QList<float>{v});
    store.appendFrames(frames);
}

// 周期 period 帧的正弦，从第 start 帧起 count 帧(相位按绝对帧号算，分几次追加也连得上)
// 第 frame 帧是不是一次上升沿触发：前一帧在电平下面，这一帧到了电平
bool risesAt(const ChannelStore &store, qint64 frame, double level)
{
    return double(store.valueAt(0, frame - 1)) < level && double(store.valueAt(0, frame)) >= level;
}

std::vector<float> sine(qint64 start, int count, double period, double amplitude = 1.0, double offset = 0.0)
{
    std::vector<float> values;
    for (int i = 0; i < count; ++i)
        values.push_back(float(offset + amplitude * std::sin(2.0 * kPi * double(start + i) / period)));
    return values;
}

} // namespace

class TestTrigger : public QObject
{
    Q_OBJECT
private slots:
    void risingEdge();
    void fallingAndEither();
    void hysteresisIgnoresNoise();
    void interpolatesBetweenFrames();
    void incrementalMatchesRescan();
    void skipsNaNAndDroppedFrames();
    void windowLocksOnTrigger();
    void playbackClockKeepsTriggerSemantics();
    void autoRollsWithoutTrigger();
    void normalHoldsLastTrigger();
    void singleStopsOnce();
    void singleCaptureMovesContinuously();
    void singleCaptureCanBeInterrupted();
    void pausedResetStaysPaused();
    void singleResetRearmsFromNewFrames();
    void pauseKeepsTriggeredPicture();
    void clearRestartsScan();
    void jsonRoundTrip();
    void channelRemoved();
    void measureIntegralAndSpread();
    void measureRiseAndFall();
    void pulseWidthTrigger();
    void slopeTrigger();
    void singleCaptureSignalsRange();
    void measureBasics();
    void measureSine();
    void measureSquareDuty();
    void measureNoisyEdge();
    void measureFlatAndEmpty();
    void harmonicsOfTestSignal();
    void harmonicsManualFundamental();
    void harmonicsEdgeCases();
};

void TestTrigger::risingEdge()
{
    ChannelStore store(1000);
    append(store, {0, 0, 1, 1, 0, 0, 1, 1, 0});
    EdgeTrigger trigger;
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100).frame, 6);
    // 只找第 5 帧之前的：是前一个上升沿
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 5).frame, 2);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 1).frame, -1);
    // 没有这个通道
    QVERIFY(!trigger.latest(store, 3, EdgeTrigger::Rising, 0.5, 0.0, 100).isValid());
    // 一开始就在电平上面不算上升沿：要先到过下面
    ChannelStore high(1000);
    append(high, {1, 1, 1});
    EdgeTrigger other;
    QVERIFY(!other.latest(high, 0, EdgeTrigger::Rising, 0.5, 0.0, 100).isValid());
}

void TestTrigger::fallingAndEither()
{
    ChannelStore store(1000);
    append(store, {0, 0, 1, 1, 0, 0, 1, 1, 1});
    EdgeTrigger trigger;
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Falling, 0.5, 0.0, 100).frame, 4);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Either, 0.5, 0.0, 100).frame, 6);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Either, 0.5, 0.0, 5).frame, 4);
}

void TestTrigger::hysteresisIgnoresNoise()
{
    // 在 0.5 附近来回抖：没有回差每次都算，有回差只认真正从低处上来的那一次
    ChannelStore store(1000);
    append(store, {0, 0.6f, 0.45f, 0.55f, 0.48f, 0.7f, 1, 1});
    EdgeTrigger trigger;
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100).frame, 5);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.2, 100).frame, 1);
}

void TestTrigger::interpolatesBetweenFrames()
{
    ChannelStore store(1000);
    append(store, {0, 0, 1, 1});  // 0 → 1 之间，0.25 在前一帧之后 1/4 处，离后一帧 0.75
    EdgeTrigger trigger;
    const EdgeTrigger::Hit hit = trigger.latest(store, 0, EdgeTrigger::Rising, 0.25, 0.0, 100);
    QCOMPARE(hit.frame, 2);
    QCOMPARE(hit.fraction, 0.75);
    // 正好落在采样点上：零头是 0
    ChannelStore exact(1000);
    append(exact, {0, 0.5f, 1});
    QCOMPARE(trigger.latest(exact, 0, EdgeTrigger::Rising, 0.5, 0.0, 100).fraction, 0.0);
}

void TestTrigger::incrementalMatchesRescan()
{
    // 一点点追加、每次接着扫，跟一次扫完结果一样
    ChannelStore store(5000);
    EdgeTrigger incremental;
    qint64 produced = 0;
    for (int step = 0; step < 40; ++step) {
        const int chunk = 7 + step % 13;
        append(store, sine(produced, chunk, 37.0));
        produced += chunk;
        EdgeTrigger fresh;
        const EdgeTrigger::Hit a = incremental.latest(store, 0, EdgeTrigger::Rising, 0.2, 0.1, produced - 5);
        const EdgeTrigger::Hit b = fresh.latest(store, 0, EdgeTrigger::Rising, 0.2, 0.1, produced - 5);
        QCOMPARE(a.frame, b.frame);
        QCOMPARE(a.fraction, b.fraction);
    }
    // 要找的范围往回退了(横轴拉长)：重扫，结果还是对的
    EdgeTrigger fresh;
    QCOMPARE(incremental.latest(store, 0, EdgeTrigger::Rising, 0.2, 0.1, 100).frame,
             fresh.latest(store, 0, EdgeTrigger::Rising, 0.2, 0.1, 100).frame);
}

void TestTrigger::skipsNaNAndDroppedFrames()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    ChannelStore store(8);  // 只存 8 帧
    append(store, {0, 1, 0, nan, 1, 1, 1, 1});
    EdgeTrigger trigger;
    const EdgeTrigger::Hit hit = trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100);
    QCOMPARE(hit.frame, 4);
    QCOMPARE(hit.fraction, 0.0);  // 前一帧是空的，不插值
    // 再来 8 帧全是高：那次触发被挤出缓冲区，找不到了
    append(store, {1, 1, 1, 1, 1, 1, 1, 1});
    QVERIFY(!trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100).isValid());
}

void TestTrigger::playbackClockKeepsTriggerSemantics()
{
    ChannelStore store(10000);
    TimeWindow smooth(&store), direct(&store);
    smooth.setSize(100); direct.setSize(100); smooth.setPlaybackScrollEnabled(true);
    append(store, sine(0, 2000, 20));
    smooth.notePlaybackFrames(0, 1); // 显示时钟还在缓冲；触发必须仍然看最新的实际帧。
    TimeWindow::Trigger t; t.enabled = true; t.channel = 0; t.mode = TimeWindow::Trigger::Normal;
    smooth.setTrigger(t); direct.setTrigger(t);
    const auto expected = direct.currentRange();
    const auto shown = smooth.currentRange();
    QCOMPARE(shown.firstFrameNumber, expected.firstFrameNumber);
    QCOMPARE(shown.fraction, expected.fraction);
    smooth.setPaused(true);
    const auto captured = smooth.currentRange();
    append(store, sine(2000, 1000, 20)); smooth.notePlaybackFrames(1000, 1);
    const auto frozen = smooth.currentRange();
    QCOMPARE(frozen.firstFrameNumber, captured.firstFrameNumber);
    QCOMPARE(frozen.fraction, captured.fraction);
}

void TestTrigger::windowLocksOnTrigger()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(201);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.0;
    window.setTrigger(t);

    // 周期 100 帧的正弦，分几次追加、每次长短不一：触发点一直画在正中间(第 100 个点)
    append(store, sine(0, 300, 100.0));
    qint64 produced = 300;
    for (int step = 0; step < 12; ++step) {
        const int chunk = 150 + step * 17;
        append(store, sine(produced, chunk, 100.0));
        produced += chunk;
        const TimeWindow::Range range = window.currentRange();
        QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
        QCOMPARE(range.count, 201);
        const qint64 center = range.firstFrameNumber + 100;
        QVERIFY(risesAt(store, center, 0.0));
        QVERIFY(window.triggerMarkerFrame() <= double(center));
        QVERIFY(window.triggerMarkerFrame() >= double(center) - 1.0);
        // 是能画出来的最新一次：再往后一个周期的触发，右边的数据还没收全
        QVERIFY(center + 100 + 100 >= produced - 1);
        // 定住的画面右边都是已经收到的数据
        QVERIFY(range.firstFrameNumber + range.count <= produced);
    }

    // 触发点放在左边 10% 处
    t.position = 0.1;
    window.setTrigger(t);
    const TimeWindow::Range range = window.currentRange();
    QVERIFY(risesAt(store, range.firstFrameNumber + 20, 0.0));

    // 关掉触发：回到显示最新
    window.setTriggerEnabled(false);
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Off);
    const TimeWindow::Range latest = window.currentRange();
    QCOMPARE(latest.firstFrameNumber + latest.count, produced);
}

void TestTrigger::autoRollsWithoutTrigger()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(200);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 5.0;  // 信号到不了
    window.setTrigger(t);
    append(store, sine(0, 1000, 100.0));
    TimeWindow::Range range = window.currentRange();
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Rolling);
    QCOMPARE(range.firstFrameNumber + range.count, 1000);
    QVERIFY(std::isnan(window.triggerMarkerFrame()));

    // 触发过一次，之后信号停在高处：超过一屏没有新触发，自动模式回到滚动
    window.setTriggerLevel(0.0);
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
    append(store, std::vector<float>(600, 1.0f));
    range = window.currentRange();
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Rolling);
    QCOMPARE(range.firstFrameNumber + range.count, 1600);

    // 数据还不够一屏：照常显示
    ChannelStore little(20000);
    TimeWindow small(&little);
    small.setSize(200);
    small.setTrigger(t);
    append(little, sine(0, 50, 20.0));
    QCOMPARE(small.currentRange().count, 50);
}

void TestTrigger::normalHoldsLastTrigger()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(200);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.0;
    t.mode = TimeWindow::Trigger::Normal;
    window.setTrigger(t);
    append(store, std::vector<float>(500, -1.0f));
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Waiting);

    append(store, sine(500, 500, 100.0));
    append(store, std::vector<float>(200, -1.0f));  // 最后一个上升沿右边的数据也收全了
    const TimeWindow::Range locked = window.currentRange();
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);

    // 之后没有新触发：画面停在上一次触发上，不跟着新数据走
    append(store, std::vector<float>(3000, -1.0f));
    const TimeWindow::Range held = window.currentRange();
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
    QCOMPARE(held.firstFrameNumber, locked.firstFrameNumber);
}

void TestTrigger::singleStopsOnce()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(200);
    append(store, sine(0, 1000, 100.0));  // 开触发之前的数据里有很多上升沿，都不算
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.0;
    t.mode = TimeWindow::Trigger::Single;
    window.setTrigger(t);
    window.pollSingleTrigger();
    QVERIFY(!window.isPaused());
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Waiting);

    append(store, sine(1000, 400, 100.0));
    window.pollSingleTrigger();
    QVERIFY(window.isPaused());
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
    const TimeWindow::Range stopped = window.currentRange();
    QVERIFY(risesAt(store, stopped.firstFrameNumber + 100, 0.0));
    QVERIFY(stopped.firstFrameNumber + 100 >= 1000);

    // 停住以后新数据进来，画面不动
    append(store, sine(1400, 700, 100.0));
    window.pollSingleTrigger();
    QCOMPARE(window.currentRange().firstFrameNumber, stopped.firstFrameNumber);

    // 「继续」：重新等，只认之后的触发
    window.setPaused(false);
    window.pollSingleTrigger();
    QVERIFY(!window.isPaused());
    append(store, sine(2100, 400, 100.0));
    window.pollSingleTrigger();
    QVERIFY(window.isPaused());
    QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
    QVERIFY(window.currentRange().firstFrameNumber + 100 >= 2100);
}

void TestTrigger::singleCaptureMovesContinuously()
{
    for (int receivedWhilePaused : {100, 2000}) {
        ChannelStore store(20000);
        TimeWindow window(&store);
        window.setSize(201);
        TimeWindow::Trigger t;
        t.enabled = true; t.channel = 0; t.mode = TimeWindow::Trigger::Single;
        window.setTrigger(t);
        append(store, sine(0, 1000, 100.0));
        window.pollSingleTrigger();
        QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
        append(store, sine(1000, receivedWhilePaused, 100.0));
        window.setPaused(false);
        const auto armedAt = store.totalFrames();
        append(store, sine(armedAt, 400, 100.0));
        const auto before = window.currentRange();
        QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Waiting);
        const double from = double(before.firstFrameNumber + before.count) - before.fraction;
        const double opacity = window.transitionOpacity();
        QElapsedTimer captureClock;
        captureClock.start();
        window.pollSingleTrigger();
        QVERIFY(window.isPaused()); // 捕获立即锁定，只对显示做过渡。
        QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Stopped);
        QVERIFY(window.triggerMarkerFrame() >= armedAt);
        const double target = window.triggerMarkerFrame() + 101; // 201 点、居中：触发后 100 帧。
        const auto initial = window.currentRange();
        const double initialEnd = double(initial.firstFrameNumber + initial.count) - initial.fraction;
        QVERIFY(std::abs(initialEnd - from) < std::max(2.0, std::abs(target - from) * 0.1)); // 捕获时不能突然切到目标画面。
        QVERIFY(window.transitionOpacity() >= opacity - 0.01); // 远距离恢复时不突然取消淡入。
        QTest::qWait(70);
        const auto midway = window.currentRange();
        const double midEnd = double(midway.firstFrameNumber + midway.count) - midway.fraction;
        QVERIFY(midEnd >= std::min(from, target) - 0.01);
        QVERIFY(midEnd <= std::max(from, target) + 0.01);
        QVERIFY(std::abs(midEnd - target) < std::abs(from - target));
        const double expectedRemaining = std::exp(-double(captureClock.elapsed()) / AxisSmoother::kShrinkMs);
        QVERIFY(std::abs((midEnd - target) / (from - target) - expectedRemaining) < 0.03);
        append(store, sine(store.totalFrames(), 700, 100.0));
        QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
        const auto arrived = window.currentRange();
        QVERIFY(std::abs(double(arrived.firstFrameNumber + arrived.count) - arrived.fraction - target) < 1e-6);
        append(store, sine(store.totalFrames(), 500, 100.0));
        QCOMPARE(window.currentRange().firstFrameNumber, arrived.firstFrameNumber);
        QCOMPARE(window.currentRange().fraction, arrived.fraction);
    }
}

void TestTrigger::singleCaptureCanBeInterrupted()
{
    for (int action : {0, 1, 2}) {
        ChannelStore store(20000);
        TimeWindow window(&store);
        window.setSize(201);
        TimeWindow::Trigger t;
        t.enabled = true; t.channel = 0; t.mode = TimeWindow::Trigger::Single;
        window.setTrigger(t);
        append(store, sine(0, 1000, 100.0));
        window.pollSingleTrigger();
        QVERIFY(window.isTransitioning());
        if (action == 0) {
            window.scrollByFrames(10); // 用户回看接管画面。
        } else if (action == 1) {
            window.setPaused(false); // 动画途中再继续，只等待此后的新触发。
            append(store, sine(1000, 400, 100.0));
            window.pollSingleTrigger();
            QVERIFY(window.isPaused());
            QVERIFY(window.triggerMarkerFrame() >= 1000);
            QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
        } else {
            store.reset(); // 重连不能留下旧捕获动画。
            append(store, sine(0, 500, 100.0));
            QCOMPARE(window.currentRange().count, 0);
        }
        const auto held = window.currentRange();
        QTest::qWait(350);
        QVERIFY(!window.isTransitioning());
        QCOMPARE(window.currentRange().firstFrameNumber, held.firstFrameNumber);
        QCOMPARE(window.currentRange().fraction, held.fraction);
        QCOMPARE(window.currentRange().count, held.count);
    }
}

void TestTrigger::pausedResetStaysPaused()
{
    for (bool resetChannels : {false, true}) {
        ChannelStore store(2000000);
        TimeWindow window(&store);
        window.setSize(201);
        TimeWindow::Trigger t;
        t.enabled = true; t.channel = 0; t.mode = TimeWindow::Trigger::Single;
        window.setTrigger(t);
        append(store, sine(0, 1000, 100.0));
        window.pollSingleTrigger();
        QVERIFY(window.isPaused());
        QTRY_VERIFY_WITH_TIMEOUT(!window.isTransitioning(), 4000);
        const auto held = window.currentRange();
        store.setAlias(0, QStringLiteral("改名不应重置暂停"));
        QCOMPARE(window.currentRange().firstFrameNumber, held.firstFrameNumber);
        QCOMPARE(window.currentRange().count, held.count);
        if (resetChannels) store.reset(); else store.clear();
        QCOMPARE(window.currentRange().count, 0);
        for (int i = 0; i < 5; ++i) {
            append(store, sine(i * 100, 100, 100.0));
            window.pollSingleTrigger();
            QVERIFY(window.isPaused());
            QCOMPARE(window.currentRange().count, 0); // 保持暂停，不能跟着新连接的数据滚动。
        }
        window.setPaused(false);
        append(store, sine(500, 400, 100.0));
        window.pollSingleTrigger();
        QVERIFY(window.isPaused());
        QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Stopped);
        QVERIFY(window.currentRange().count > 0);
        QVERIFY(window.triggerMarkerFrame() >= 500);
    }
}

void TestTrigger::singleResetRearmsFromNewFrames()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(201);
    append(store, sine(0, 10000, 100.0));
    TimeWindow::Trigger t;
    t.enabled = true; t.channel = 0; t.mode = TimeWindow::Trigger::Single;
    window.setTrigger(t); // 此时只等待 10000 帧以后的触发。
    store.reset();
    append(store, sine(0, 500, 100.0));
    window.pollSingleTrigger();
    QVERIFY(window.isPaused()); // 新连接不应该等到旧连接的 10000 帧之后。
    QVERIFY(window.triggerMarkerFrame() < 500);
}

void TestTrigger::pauseKeepsTriggeredPicture()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(201);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.3;
    window.setTrigger(t);
    append(store, sine(0, 1234, 100.0));
    const TimeWindow::Range before = window.currentRange();
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
    window.setPaused(true);
    const TimeWindow::Range after = window.currentRange();
    QCOMPARE(after.firstFrameNumber, before.firstFrameNumber);
    QCOMPARE(after.count, before.count);
    QVERIFY(std::abs(after.fraction - before.fraction) < 1e-9);
}

void TestTrigger::clearRestartsScan()
{
    // 清空数据后帧号从 0 重新数：清空前找到的触发不能还留着
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(200);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.0;
    t.mode = TimeWindow::Trigger::Normal;
    window.setTrigger(t);
    append(store, sine(0, 1000, 100.0));
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
    store.clear();
    append(store, std::vector<float>(1500, 1.0f));
    QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Waiting);
}

void TestTrigger::jsonRoundTrip()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 3;
    t.edge = EdgeTrigger::Falling;
    t.level = -1.25;
    t.hysteresis = 0.05;
    t.mode = TimeWindow::Trigger::Normal;
    t.position = 0.2;
    window.setTrigger(t);

    TimeWindow other(&store);
    other.setTriggerFromJson(window.triggerToJson());
    QCOMPARE(other.trigger().enabled, true);
    QCOMPARE(other.trigger().channel, 3);
    QCOMPARE(other.trigger().edge, EdgeTrigger::Falling);
    QCOMPARE(other.trigger().level, -1.25);
    QCOMPARE(other.trigger().hysteresis, 0.05);
    QCOMPARE(other.trigger().mode, TimeWindow::Trigger::Normal);
    QCOMPARE(other.trigger().position, 0.2);

    // 老布局没有这一项：没开触发，别的是默认值
    other.setTriggerFromJson(QJsonObject());
    QCOMPARE(other.trigger().enabled, false);
    QCOMPARE(other.trigger().position, 0.5);
    // 乱写的值不让它出格
    other.setTriggerFromJson(QJsonObject{{"position", 7.0}, {"hysteresis", -1.0}, {"edge", "sideways"}});
    QCOMPARE(other.trigger().position, 1.0);
    QCOMPARE(other.trigger().hysteresis, 0.0);
    QCOMPARE(other.trigger().edge, EdgeTrigger::Rising);
}

void TestTrigger::channelRemoved()
{
    ChannelStore store(1000);
    store.ensureActualChannels(1);
    const int a = store.addVirtualChannel("a", "", Qt::red);
    const int b = store.addVirtualChannel("b", "", Qt::green);
    TimeWindow window(&store);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = b;
    window.setTrigger(t);
    store.removeVirtualChannel(a);  // 前面的通道删了：编号跟着往前挪
    QCOMPARE(window.trigger().channel, b - 1);
    QVERIFY(window.trigger().enabled);
    store.removeVirtualChannel(b - 1);  // 触发看的通道删了：关掉触发
    QVERIFY(!window.trigger().enabled);
    QCOMPARE(window.trigger().channel, -1);
}

// 梯形波：0 → 10 用 10 帧(每帧 +1)，10 → 0 用 5 帧(每帧 −2)，来两遍。
// 10% ~ 90% 是 1 → 9：上升 8 帧、下降 4 帧；一直平的、只有半条边的不算
// 按脉宽触发：0 底上依次有宽 3、10、3 帧的正脉冲(1)。电平 0.5：
// 「大于 5 帧」只认 10 帧那个(在它的下降沿)；「小于 5 帧」最新的是最后那个；负脉冲(脉冲之间的低电平)另算；
// 存进布局再读回来不丢，老布局没有这一项是普通边沿触发
void TestTrigger::pulseWidthTrigger()
{
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("p"), QString()}});
    QList<QList<float>> rows;
    auto add = [&](float value, int count) { for (int i = 0; i < count; ++i) rows.append(QList<float>{value}); };
    add(0, 5); add(1, 3);   // 第 5 ~ 7 帧：3 帧宽，第 8 帧回到 0
    add(0, 5); add(1, 10);  // 第 13 ~ 22 帧：10 帧宽，第 23 帧回到 0
    add(0, 20); add(1, 3);  // 第 43 ~ 45 帧，第 46 帧回到 0
    add(0, 5);
    store.appendFrames(rows);
    EdgeTrigger trigger;
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100, EdgeTrigger::Longer, 5).frame, 23);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100, EdgeTrigger::Shorter, 5).frame, 46);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 40, EdgeTrigger::Shorter, 5).frame, 8);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100, EdgeTrigger::Longer, 50).frame, -1);
    // 负脉冲：低电平 5 帧(第 8 ~ 12)、20 帧(第 23 ~ 42)，在结束的上升沿触发
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Falling, 0.5, 0.0, 100, EdgeTrigger::Longer, 10).frame, 43);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Falling, 0.5, 0.0, 30, EdgeTrigger::Longer, 10).frame, -1);
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Either, 0.5, 0.0, 100, EdgeTrigger::Shorter, 6).frame, 46);
    // 脉宽 0 = 不看脉宽
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.5, 0.0, 100, EdgeTrigger::Longer, 0).frame, 43);

    TimeWindow window(&store);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.widthCondition = EdgeTrigger::Shorter;
    t.widthFrames = 4.5;
    window.setTrigger(t);
    TimeWindow other(&store);
    other.setTriggerFromJson(window.triggerToJson());
    QCOMPARE(int(other.trigger().widthCondition), int(EdgeTrigger::Shorter));
    QCOMPARE(other.trigger().widthFrames, 4.5);
    other.setTriggerFromJson(QJsonObject{{"enabled", true}, {"channel", 0}});
    QCOMPARE(int(other.trigger().widthCondition), int(EdgeTrigger::AnyWidth));
}

void TestTrigger::measureRiseAndFall()
{
    std::vector<float> wave;
    for (int cycle = 0; cycle < 2; ++cycle) {
        for (int i = 0; i < 5; ++i) wave.push_back(0);
        for (int i = 1; i <= 10; ++i) wave.push_back(float(i));
        for (int i = 0; i < 5; ++i) wave.push_back(10);
        for (int i = 1; i <= 5; ++i) wave.push_back(float(10 - 2 * i));
    }
    auto r = Measure::compute(wave);
    QCOMPARE(r.riseCount, 2);
    QCOMPARE(r.fallCount, 2);
    QVERIFY(std::abs(r.riseFrames - 8.0) < 1e-9);
    QVERIFY(std::abs(r.fallFrames - 4.0) < 1e-9);
    r = Measure::compute({3, 3, 3});
    QVERIFY(std::isnan(r.riseFrames));
    r = Measure::compute({0, 5, 10});  // 从 0 到 10：一条完整的上升沿，没有下降沿
    QCOMPARE(r.riseCount, 1);
    QVERIFY(std::isnan(r.fallFrames));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    r = Measure::compute({0, 0, 5, nan, 9, 10});  // 中间断开：这条边不算
    QCOMPARE(r.riseCount, 0);
}

void TestTrigger::measureIntegralAndSpread()
{
    auto r = Measure::compute({2, 2, 2, 2});
    QCOMPARE(r.integralFrames, 6.0);
    QCOMPARE(r.absoluteIntegralFrames, 6.0);
    QCOMPARE(r.integratedIntervals, 3);
    QCOMPARE(r.standardDeviation, 0.0);
    QCOMPARE(r.absolutePeak(), 2.0);
    r = Measure::compute({-1, 1});
    QCOMPARE(r.integralFrames, 0.0);
    QCOMPARE(r.absoluteIntegralFrames, 0.5); // 过零处须拆分，不能用绝对值梯形直接算成 1。
    r = Measure::compute({-2, 0, 2});
    QVERIFY(std::abs(r.standardDeviation - std::sqrt(8.0 / 3.0)) < 1e-12);
    QCOMPARE(r.absoluteIntegralFrames, 2.0);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    r = Measure::compute({1, nan, 3, 4, inf, -2, -2});
    QCOMPARE(r.integratedIntervals, 2);
    QCOMPARE(r.integralFrames, 1.5); // 不跨 NaN/Inf 缺口连接可见片段。
    QCOMPARE(r.absoluteIntegralFrames, 5.5);
    r = Measure::compute({nan, 4, nan});
    QCOMPARE(r.integratedIntervals, 0);
    r = Measure::compute({1000000.0f, 1000000.125f, 999999.875f});
    QVERIFY(std::abs(r.standardDeviation - std::sqrt(0.03125 / 3.0)) < 1e-10);
}

void TestTrigger::measureBasics()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const Measure::Result r = Measure::compute({1, 2, nan, 3, 6});
    QCOMPARE(r.count, 4);
    QCOMPARE(r.min, 1.0);
    QCOMPARE(r.max, 6.0);
    QCOMPARE(r.peakToPeak(), 5.0);
    QCOMPARE(r.mean, 3.0);
    QCOMPARE(r.rms, std::sqrt((1.0 + 4.0 + 9.0 + 36.0) / 4.0));
}

void TestTrigger::measureSine()
{
    // 幅值 2、直流 1、周期 40.5 帧的正弦，量 10 个周期多一点
    const Measure::Result r = Measure::compute(sine(0, 450, 40.5, 2.0, 1.0));
    QVERIFY(std::abs(r.max - 3.0) < 0.02);
    QVERIFY(std::abs(r.min + 1.0) < 0.02);
    QVERIFY(r.hasPeriod());
    QVERIFY2(std::abs(r.periodFrames - 40.5) < 0.05, qPrintable(QString::number(r.periodFrames)));
    QVERIFY(std::abs(r.duty - 0.5) < 0.01);
    QVERIFY(std::abs(r.mean - 1.0) < 0.1);
    // 有效值 = sqrt(直流² + 幅值² / 2)
    QVERIFY(std::abs(r.rms - std::sqrt(1.0 + 2.0)) < 0.05);
}

void TestTrigger::measureSquareDuty()
{
    // 周期 20 帧、高 5 帧的方波：占空比 25%
    std::vector<float> values;
    for (int i = 0; i < 400; ++i)
        values.push_back(i % 20 < 5 ? 3.3f : 0.0f);
    const Measure::Result r = Measure::compute(values);
    QCOMPARE(r.periodFrames, 20.0);
    QVERIFY2(std::abs(r.duty - 0.25) < 1e-6, qPrintable(QString::number(r.duty)));
    QCOMPARE(r.peakToPeak(), double(3.3f));
}

void TestTrigger::measureNoisyEdge()
{
    // 周期 100 帧的正弦上叠一点高频抖动：过零附近来回穿好几次，周期还是 100
    std::vector<float> values;
    for (int i = 0; i < 1000; ++i)
        values.push_back(float(std::sin(2.0 * kPi * i / 100.0) + 0.05 * std::sin(2.0 * kPi * i / 3.0)));
    const Measure::Result r = Measure::compute(values);
    QVERIFY2(std::abs(r.periodFrames - 100.0) < 1.0, qPrintable(QString::number(r.periodFrames)));
}

void TestTrigger::measureFlatAndEmpty()
{
    QCOMPARE(Measure::compute({}).count, 0);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    QCOMPARE(Measure::compute({nan, nan}).count, 0);
    const Measure::Result flat = Measure::compute({2, 2, 2, 2});
    QCOMPARE(flat.count, 4);
    QVERIFY(!flat.hasPeriod());
    QVERIFY(std::isnan(flat.duty));
    // 只有一个上升沿：量不出周期
    QVERIFY(!Measure::compute({0, 0, 1, 1, 1}).hasPeriod());
}

void TestTrigger::harmonicsOfTestSignal()
{
    // 跟「测试数据」的谐波通道一样：50 Hz + 15% 的 5 次 + 8% 的 7 次，1000 Hz 采样。基波故意不落在频点上(50.3 Hz)
    constexpr double kRate = 1000.0;
    constexpr double kBase = 50.3;
    std::vector<float> samples;
    for (int i = 0; i < 4000; ++i) {
        const double t = i / kRate;
        samples.push_back(float(std::sin(2 * kPi * kBase * t) + 0.15 * std::sin(2 * kPi * 5 * kBase * t)
                                + 0.08 * std::sin(2 * kPi * 7 * kBase * t)));
    }
    const Spectrum::Harmonics h = Spectrum::harmonics(Spectrum::compute(samples, kRate));
    QVERIFY(h.isValid());
    QVERIFY(std::abs(h.orders[0].frequency - kBase) < 0.05);
    QVERIFY(std::abs(h.orders[0].amplitude - 1.0) < 0.02);
    // 1000 Hz 采样最高到 500 Hz：50.3 Hz 的谐波能列到 9 次
    QCOMPARE(int(h.orders.size()), 9);
    QVERIFY2(std::abs(h.orders[4].amplitude - 0.15) < 0.01, qPrintable(QString::number(h.orders[4].amplitude)));
    QVERIFY2(std::abs(h.orders[6].amplitude - 0.08) < 0.01, qPrintable(QString::number(h.orders[6].amplitude)));
    // 没有的那几次(2、3、4、6、8、9)接近 0
    for (int order : {2, 3, 4, 6, 8, 9})
        QVERIFY2(h.orders[size_t(order - 1)].amplitude < 0.005, qPrintable(QString::number(order)));
    // THD = sqrt(0.15² + 0.08²) = 17%
    QVERIFY2(std::abs(h.thd - 0.17) < 0.01, qPrintable(QString::number(h.thd)));
    // 只列到 5 次：7 次不算进 THD
    const Spectrum::Harmonics five = Spectrum::harmonics(Spectrum::compute(samples, kRate), 0.0, 5);
    QCOMPARE(int(five.orders.size()), 5);
    QVERIFY(std::abs(five.thd - 0.15) < 0.01);
}

void TestTrigger::harmonicsManualFundamental()
{
    // 3 次谐波比基波还大：自动会认错基波，手动填 50 Hz 就对了
    constexpr double kRate = 2000.0;
    std::vector<float> samples;
    for (int i = 0; i < 4000; ++i) {
        const double t = i / kRate;
        samples.push_back(float(0.5 * std::sin(2 * kPi * 50 * t) + 1.0 * std::sin(2 * kPi * 150 * t)));
    }
    const Spectrum::Result spectrum = Spectrum::compute(samples, kRate);
    QVERIFY(std::abs(Spectrum::harmonics(spectrum).orders[0].frequency - 150.0) < 0.5);
    const Spectrum::Harmonics h = Spectrum::harmonics(spectrum, 50.0);
    QVERIFY(std::abs(h.orders[0].frequency - 50.0) < 0.1);
    QVERIFY(std::abs(h.orders[2].amplitude - 1.0) < 0.02);
    QVERIFY(std::abs(h.thd - 2.0) < 0.05);
}

void TestTrigger::harmonicsEdgeCases()
{
    QVERIFY(!Spectrum::harmonics(Spectrum::Result{}).isValid());
    // 一条直线：没有峰
    QVERIFY(!Spectrum::harmonics(Spectrum::compute(std::vector<float>(256, 2.0f), 1000.0)).isValid());
    // 手动填的基波那里什么都没有
    std::vector<float> samples;
    for (int i = 0; i < 1024; ++i)
        samples.push_back(float(std::sin(2 * kPi * 100.0 * i / 1000.0)));
    const Spectrum::Harmonics h = Spectrum::harmonics(Spectrum::compute(samples, 1000.0), 100.0);
    QVERIFY(h.isValid());
    QVERIFY(h.thd < 0.01);  // 纯正弦
}

QTEST_MAIN(TestTrigger)

void TestTrigger::slopeTrigger()
{
    // 两个电平 0.2 和 0.8：慢的上升沿走 6 帧(0 → 1 分 10 步)，快的走 1 帧多一点(0 → 1 两步)
    std::vector<float> values{0, 0, 0};
    for (int i = 1; i <= 10; ++i) values.push_back(i / 10.0f);  // 第 3 ~ 12 帧慢慢升
    values.insert(values.end(), {1, 1, 0, 0});                  // 第 15 帧快速掉下去
    values.insert(values.end(), {0.5f, 1, 1, 0, 0});            // 第 17 ~ 18 帧快速升，第 20 帧又快速掉
    ChannelStore store(1000);
    append(store, values);
    EdgeTrigger trigger;
    const EdgeTrigger::Slope slower{EdgeTrigger::Slower, 0.2, 3.0};
    const EdgeTrigger::Slope faster{EdgeTrigger::Faster, 0.2, 3.0};
    // 慢于 3 帧：只有那条慢的上升沿，在穿过 0.8 的那一帧(值 0.8 是第 10 帧)触发
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, slower).frame, 10);
    // 快于 3 帧：最新那条快的上升沿(0 → 0.5 → 1，穿过 0.8 在第 18 帧)
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, faster).frame, 18);
    // 只找第 17 帧之前：快的上升沿还没有
    QVERIFY(!trigger.latest(store, 0, EdgeTrigger::Rising, 0.8, 0.0, 17, EdgeTrigger::AnyWidth, 0.0, faster).isValid());
    // 下降沿：第 15、20 帧都是从 1 直接掉到 0，很快；最新的是第 20 帧
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Falling, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, faster).frame, 20);
    QVERIFY(!trigger.latest(store, 0, EdgeTrigger::Falling, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, slower).isValid());
    // 另一个电平写在上面也一样(谁高谁低都行)
    const EdgeTrigger::Slope swapped{EdgeTrigger::Slower, 0.8, 3.0};
    QCOMPARE(trigger.latest(store, 0, EdgeTrigger::Rising, 0.2, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, swapped).frame, 10);
    // 中途退回低电平以下重新算：0 → 0.5 → 0 → 1 那一次从 0.5 起算不了，只算最后一段
    ChannelStore back(1000);
    append(back, {0, 0.5f, 0.6f, 0.7f, 0, 1});
    QCOMPARE(trigger.latest(back, 0, EdgeTrigger::Rising, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, faster).frame, 5);
    QVERIFY(!trigger.latest(back, 0, EdgeTrigger::Rising, 0.8, 0.0, 100, EdgeTrigger::AnyWidth, 0.0, slower).isValid());

    // 存进布局再读回来；斜率和脉宽只留一种
    TimeWindow window(&store);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.level = 0.8;
    t.widthCondition = EdgeTrigger::Longer;
    t.widthFrames = 5;
    t.slopeCondition = EdgeTrigger::Slower;
    t.slopeLevel = 0.2;
    t.slopeFrames = 3;
    t.autoExport = true;
    window.setTrigger(t);
    QCOMPARE(window.trigger().widthCondition, EdgeTrigger::AnyWidth);
    TimeWindow other(&store);
    other.setTriggerFromJson(window.triggerToJson());
    QCOMPARE(other.trigger().slopeCondition, EdgeTrigger::Slower);
    QCOMPARE(other.trigger().slopeLevel, 0.2);
    QCOMPARE(other.trigger().slopeFrames, 3.0);
    QVERIFY(other.trigger().autoExport);
    // 老布局没有 slope：普通边沿触发
    QJsonObject old = window.triggerToJson();
    old.remove("slope");
    old.remove("autoExport");
    other.setTriggerFromJson(old);
    QCOMPARE(other.trigger().slopeCondition, EdgeTrigger::AnySlope);
    QVERIFY(!other.trigger().autoExport);
}

// 单次触发定住画面时告诉主窗口这一屏是哪几帧(自动存 CSV 用)
void TestTrigger::singleCaptureSignalsRange()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setSize(200);
    TimeWindow::Trigger t;
    t.enabled = true;
    t.channel = 0;
    t.mode = TimeWindow::Trigger::Single;
    window.setTrigger(t);
    QSignalSpy captured(&window, &TimeWindow::singleTriggerCaptured);
    append(store, sine(0, 1000, 100.0));
    window.pollSingleTrigger();
    QCOMPARE(captured.size(), 1);
    const qint64 first = captured.first().at(0).toLongLong();
    const qint64 last = captured.first().at(1).toLongLong();
    QCOMPARE(last - first + 1, qint64(200));
    QVERIFY(risesAt(store, first + 100, 0.0));  // 触发点在正中间
    window.pollSingleTrigger();
    QCOMPARE(captured.size(), 1);  // 停住以后不再发
}

#include "tst_trigger.moc"
