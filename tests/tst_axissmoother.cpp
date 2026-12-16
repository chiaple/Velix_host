// 纵轴范围平滑：第一次直接到位、变大比变小快、跟刷新快慢无关、最后一定停下来
#include <QTest>

#include <cmath>

#include "analysis/axissmoother.h"
#include "ui/gaugearc.h"

class TestAxisSmoother : public QObject
{
    Q_OBJECT

private slots:
    void gaugeArc();
    void firstStepJumpsToTarget();
    void growsFasterThanShrinks();
    void sameResultAtAnyFrameRate();
    void settlesAndStops();
    void startsFromCurrent();
    void noTimeNoMove();
    void disabledJumpsStraightThere();
    void zoomSmootherAccumulatesAndSettles();
    void autoRangeTargetHysteresis();
};

void TestAxisSmoother::gaugeArc()
{
    GaugeArc arc;
    arc.advance(0.2, 16, false);
    QCOMPARE(arc.position(), 0.2);
    QVERIFY(arc.advance(1, 16, false));
    QVERIFY(arc.position() > 0.2 && arc.position() < 0.4);
    const auto middle = arc.position();
    arc.advance(0, 16, false);
    QVERIFY(arc.position() > 0 && arc.position() < middle);
    arc.advance(0, 224, false);
    QCOMPARE(arc.position(), 0.0);
    QVERIFY(!arc.advance(0, 16, false));
    arc.advance(0.8, 16, true);
    QCOMPARE(arc.position(), 0.8);
    arc.reset();
    arc.advance(2, 16, false);
    QCOMPARE(arc.position(), 1.0);
}

void TestAxisSmoother::firstStepJumpsToTarget()
{
    AxisSmoother smoother;
    QVERIFY(!smoother.isValid());
    QVERIFY(!smoother.step(-1.0, 1.0, 16.0));  // 第一次：直接到位，不用接着画
    QCOMPARE(smoother.low(), -1.0);
    QCOMPARE(smoother.high(), 1.0);

    smoother.reset();
    QVERIFY(!smoother.step(5.0, 6.0, 16.0));  // reset 之后也一样
    QCOMPARE(smoother.low(), 5.0);
}

void TestAxisSmoother::growsFasterThanShrinks()
{
    // 同样过 80 ms：上边从 1 往 10 扩，走了 1 - e^-1 ≈ 63%；从 10 往 1 收只走了 1 - e^(-80/300) ≈ 23%
    AxisSmoother grow;
    grow.setCurrent(0.0, 1.0);
    QVERIFY(grow.step(0.0, 10.0, 80.0));
    QVERIFY(std::abs(grow.high() - (1.0 + 9.0 * (1.0 - std::exp(-1.0)))) < 1e-9);

    AxisSmoother shrink;
    shrink.setCurrent(0.0, 10.0);
    QVERIFY(shrink.step(0.0, 1.0, 80.0));
    QVERIFY(std::abs(shrink.high() - (10.0 - 9.0 * (1.0 - std::exp(-80.0 / 300.0)))) < 1e-9);

    QVERIFY(grow.high() - 1.0 > 10.0 - shrink.high());  // 扩得比收得多

    // 下边是反过来的：往下是扩
    AxisSmoother lower;
    lower.setCurrent(0.0, 1.0);
    lower.step(-9.0, 1.0, 80.0);
    QVERIFY(std::abs(lower.low() - (-9.0 * (1.0 - std::exp(-1.0)))) < 1e-9);
}

void TestAxisSmoother::sameResultAtAnyFrameRate()
{
    // 60 Hz 屏和 120 Hz 屏：过了同样的时间，走到同一个地方
    AxisSmoother slow;
    slow.setCurrent(0.0, 1.0);
    for (int i = 0; i < 6; ++i)
        slow.step(0.0, 100.0, 16.0);
    AxisSmoother fast;
    fast.setCurrent(0.0, 1.0);
    for (int i = 0; i < 12; ++i)
        fast.step(0.0, 100.0, 8.0);
    QVERIFY(std::abs(slow.high() - fast.high()) < 1e-9);
}

void TestAxisSmoother::settlesAndStops()
{
    AxisSmoother smoother;
    smoother.setCurrent(-1.0, 1.0);
    int frames = 0;
    while (smoother.step(-2000.0, 2006.0, 16.0)) {
        ++frames;
        QVERIFY(frames < 1000);  // 一定会停下来，不会一直要求重画
    }
    // 停下来时正好在目标上(不是差一点点)
    QCOMPARE(smoother.low(), -2000.0);
    QCOMPARE(smoother.high(), 2006.0);
    QVERIFY(frames * 16 < 1000);  // 往外扩：1 秒以内到位
}

void TestAxisSmoother::startsFromCurrent()
{
    // 手动纵轴双击恢复自动：从手动时看到的范围滑过去，不是从上次自动的范围
    AxisSmoother smoother;
    smoother.step(0.0, 1.0, 16.0);
    smoother.setCurrent(-50.0, 50.0);
    QVERIFY(smoother.step(0.0, 1.0, 16.0));
    QVERIFY(smoother.low() < 0.0 && smoother.low() > -50.0);
    QVERIFY(smoother.high() > 1.0 && smoother.high() < 50.0);
}

void TestAxisSmoother::noTimeNoMove()
{
    AxisSmoother smoother;
    smoother.setCurrent(0.0, 1.0);
    QVERIFY(smoother.step(0.0, 10.0, 0.0));  // 没过时间：不动，但还没到
    QCOMPARE(smoother.high(), 1.0);
    smoother.step(0.0, 10.0, -5.0);  // 时间倒着走(不该发生)：当成 0
    QCOMPARE(smoother.high(), 1.0);
}

void TestAxisSmoother::disabledJumpsStraightThere()
{
    // 「设置」里关掉「纵轴平滑」：一步到位，不要求接着画
    AxisSmoother smoother;
    smoother.setCurrent(0.0, 1.0);
    smoother.setEnabled(false);
    QVERIFY(!smoother.step(0.0, 10.0, 16.0));
    QCOMPARE(smoother.high(), 10.0);

    // 再打开：接着从现在的范围滑
    smoother.setEnabled(true);
    QVERIFY(smoother.step(0.0, 1.0, 16.0));
    QVERIFY(smoother.high() < 10.0 && smoother.high() > 1.0);
}

// 滚轮缩放的平滑：滚一格只定目标；连着滚在目标上累加；一步步靠过去，最后到位停下；放大过头不改
void TestAxisSmoother::zoomSmootherAccumulatesAndSettles()
{
    ZoomSmoother zoom;
    QVERIFY(!zoom.isActive());
    double low = -10.0;
    double high = 10.0;
    QVERIFY(zoom.zoom(low, high, 0.0, 0.5));
    QVERIFY(zoom.zoom(low, high, 0.0, 0.5));  // 还在过渡中：在目标(-5 ~ 5)上接着缩
    QCOMPARE(zoom.targetLow(), -2.5);
    QCOMPARE(zoom.targetHigh(), 2.5);
    QCOMPARE(low, -10.0);  // zoom 不动现在看到的范围

    QVERIFY(zoom.step(low, high, 16.0));  // 走一步：靠近了，还没到
    QVERIFY(low > -10.0 && low < -2.5);
    QVERIFY(high < 10.0 && high > 2.5);
    int steps = 0;
    while (zoom.step(low, high, 16.0) && steps < 1000)
        ++steps;
    QVERIFY(steps < 100);  // 大约 0.2 秒内到位
    QCOMPARE(low, -2.5);
    QCOMPARE(high, 2.5);
    QVERIFY(!zoom.isActive());
    QVERIFY(!zoom.step(low, high, 16.0));  // 不在过渡中：不动

    // 以别的点为中心：中心那个值不动
    QVERIFY(zoom.zoom(low, high, 2.0, 2.0));
    QCOMPARE(zoom.targetLow(), 2.0 - 4.5 * 2.0);
    QCOMPARE(zoom.targetHigh(), 2.0 + 0.5 * 2.0);
    zoom.stop();
    QVERIFY(!zoom.isActive());

    QVERIFY(!zoom.zoom(1.0, 1.0 + 1e-12, 1.0, 0.5));  // 放大过头：不改
    QVERIFY(!zoom.isActive());
}

// 自动纵轴的目标带迟滞：数据在目标里、又占了大半时不动(纵轴不动，波形图只画新进来的几列)；
// 超出就放大并多留一点，收到六成以下才收紧
void TestAxisSmoother::autoRangeTargetHysteresis()
{
    AutoRangeTarget target;
    target.update(-1.0, 1.0);  // 第一次：数据上下各留 5%
    QCOMPARE(target.low(), -1.1);
    QCOMPARE(target.high(), 1.1);
    // 尖峰滚出去、数据小了一点：还在目标里、占了大半，不动
    target.update(-0.8, 0.9);
    QCOMPARE(target.low(), -1.1);
    QCOMPARE(target.high(), 1.1);
    // 新高超出：放大，上下各留 10%
    target.update(-1.0, 2.0);
    QCOMPARE(target.low(), -1.3);
    QCOMPARE(target.high(), 2.3);
    // 稍微再高一点(还在留出来的地方)：不动
    target.update(-1.0, 2.2);
    QCOMPARE(target.high(), 2.3);
    // 收到不到六成：收紧到上下各留 5%
    target.update(0.0, 1.0);
    QCOMPARE(target.low(), -0.05);
    QCOMPARE(target.high(), 1.05);
    // 关掉迟滞：每次都跟着数据
    target.setHysteresis(false);
    target.update(0.0, 0.9);
    QCOMPARE(target.high(), 0.945);
    // reset 以后从头来
    target.setHysteresis(true);
    target.reset();
    target.update(10.0, 20.0);
    QCOMPARE(target.low(), 9.5);
}

QTEST_GUILESS_MAIN(TestAxisSmoother)
#include "tst_axissmoother.moc"
