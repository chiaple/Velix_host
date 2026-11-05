// 纵轴范围平滑：第一次直接到位、变大比变小快、跟刷新快慢无关、最后一定停下来
#include <QTest>

#include <cmath>

#include "analysis/axissmoother.h"

class TestAxisSmoother : public QObject
{
    Q_OBJECT

private slots:
    void firstStepJumpsToTarget();
    void growsFasterThanShrinks();
    void sameResultAtAnyFrameRate();
    void settlesAndStops();
    void startsFromCurrent();
    void noTimeNoMove();
    void disabledJumpsStraightThere();
};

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

QTEST_GUILESS_MAIN(TestAxisSmoother)
#include "tst_axissmoother.moc"
