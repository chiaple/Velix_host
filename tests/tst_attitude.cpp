// 姿态仪的角度计算：折角、走最短一边、俯仰限制
#include <QTest>

#include <cmath>

#include "analysis/attitudemath.h"
#include "analysis/model3dmath.h"

class TestAttitude : public QObject
{
    Q_OBJECT

private slots:
    void wrapAngles();
    void shortestWay();
    void smoothAngles();
    void pitchLimit();
    void model3dMath();
    void cameraProjection();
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

void TestAttitude::model3dMath()
{
    using namespace Model3D;

    // 正横滚 90°：右翼从 +X 转到 -Y（右翼下沉）
    const Vec3 rightWing = rotateAttitude({1, 0, 0}, 90.0, 0.0, 0.0);
    QVERIFY(qAbs(rightWing.x) < 1e-9);
    QVERIFY(qAbs(rightWing.y + 1.0) < 1e-9);
    QVERIFY(qAbs(rightWing.z) < 1e-9);

    // 正俯仰 90°：机头从 +Z 转到 +Y（抬头）
    const Vec3 noseUp = rotateAttitude({0, 0, 1}, 0.0, 90.0, 0.0);
    QVERIFY(qAbs(noseUp.x) < 1e-9);
    QVERIFY(qAbs(noseUp.y - 1.0) < 1e-9);
    QVERIFY(qAbs(noseUp.z) < 1e-9);

    // 正航向 90°：机头转向 +X（向右）
    const Vec3 noseRight = rotateAttitude({0, 0, 1}, 0.0, 0.0, 90.0);
    QVERIFY(qAbs(noseRight.x - 1.0) < 1e-9);
    QVERIFY(qAbs(noseRight.z) < 1e-9);

    QVERIFY(qAbs(dot({1, 0, 0}, {0, 1, 0})) < 1e-9);
    QVERIFY(qAbs(length(normalized({3, 4, 0})) - 1.0) < 1e-9);
}

void TestAttitude::cameraProjection()
{
    using namespace Model3D;

    const Camera camera = cameraFor(0.0, 0.0, 5.0);
    QVERIFY(qAbs(camera.position.x) < 1e-9);
    QVERIFY(qAbs(camera.position.y) < 1e-9);
    QVERIFY(qAbs(camera.position.z - 5.0) < 1e-9);

    double x = 0;
    double y = 0;
    double z = 0;
    QVERIFY(project(camera, Vec3{}, 500.0, 200.0, 150.0, &x, &y, &z));
    QVERIFY(qAbs(x - 200.0) < 1e-9);
    QVERIFY(qAbs(y - 150.0) < 1e-9);
    QVERIFY(qAbs(z - 5.0) < 1e-9);

    // 相机右边 +X 的点投到屏幕右边
    QVERIFY(project(camera, {1, 0, 0}, 500.0, 200.0, 150.0, &x, &y, &z));
    QVERIFY(qAbs(x - 300.0) < 1e-9);
    QVERIFY(qAbs(y - 150.0) < 1e-9);

    // 相机后面的点不画
    QVERIFY(!project(camera, {0, 0, 10}, 500.0, 200.0, 150.0, &x, &y, &z));
}

QTEST_GUILESS_MAIN(TestAttitude)
#include "tst_attitude.moc"
