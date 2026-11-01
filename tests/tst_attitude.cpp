// 姿态仪的角度计算：折角、走最短一边、俯仰限制
#include <QTest>

#include <cmath>

#include "analysis/attitudemath.h"

class TestAttitude : public QObject
{
    Q_OBJECT

private slots:
    void wrapAngles();
    void shortestWay();
    void smoothAngles();
    void pitchLimit();
};

void TestAttitude::wrapAngles()
{
    QVERIFY(qAbs(AttitudeMath::wrap360(-10.0) - 350.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::wrap360(370.0) - 10.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::wrap360(0.0)) < 1e-9);

    QVERIFY(qAbs(AttitudeMath::wrap180(190.0) + 170.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::wrap180(-190.0) - 170.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::wrap180(180.0) + 180.0) < 1e-9);  // 正好 180 取负的那边
}

void TestAttitude::shortestWay()
{
    QVERIFY(qAbs(AttitudeMath::shortestDelta(350.0, 10.0) - 20.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::shortestDelta(10.0, 350.0) + 20.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::shortestDelta(0.0, 180.0) + 180.0) < 1e-9);
}

void TestAttitude::smoothAngles()
{
    // 350° 往 10° 转一半：走 +20° 的短边，转到 0°
    QVERIFY(qAbs(AttitudeMath::smoothAngle(350.0, 10.0, 0.5)) < 1e-9);
    // 反过来：10° 往 350° 转一半，也是转到 0°
    QVERIFY(qAbs(AttitudeMath::smoothAngle(10.0, 350.0, 0.5)) < 1e-9);

    QVERIFY(qAbs(AttitudeMath::approach(0.0, 10.0, 0.25) - 2.5) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::approach(10.0, 0.0, 0.25) - 7.5) < 1e-9);
}

void TestAttitude::pitchLimit()
{
    QVERIFY(qAbs(AttitudeMath::clampPitch(120.0) - 90.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::clampPitch(-120.0) + 90.0) < 1e-9);
    QVERIFY(qAbs(AttitudeMath::clampPitch(12.5) - 12.5) < 1e-9);
}

QTEST_GUILESS_MAIN(TestAttitude)
#include "tst_attitude.moc"
