// 三相分析：有效值、不平衡度、空间矢量、频率和相序
#include <QTest>

#include <cmath>
#include <limits>
#include <vector>

#include "analysis/threephase.h"

namespace {
constexpr double kPi = 3.14159265358979323846;

struct Phases
{
    std::vector<float> a, b, c;
};

// 峰值 amp、频率 hz、采样率 rate，reverse = 反序(A→C→B)，cScale = C 相幅值的倍数
Phases make(double amp, double hz, double rate, int n, bool reverse = false, double cScale = 1.0)
{
    Phases p;
    const double shift = reverse ? -2.0 * kPi / 3.0 : 2.0 * kPi / 3.0;
    for (int i = 0; i < n; ++i) {
        const double w = 2.0 * kPi * hz * i / rate;
        p.a.push_back(float(amp * std::cos(w)));
        p.b.push_back(float(amp * std::cos(w - shift)));
        p.c.push_back(float(cScale * amp * std::cos(w + shift)));
    }
    return p;
}
} // namespace

class TestThreePhase : public QObject
{
    Q_OBJECT
private slots:
    void balanced();
    void reverseSequence();
    void imbalance();
    void clarke();
    void inverseAndStrobe();
    void emptyAndStopped();
};

void TestThreePhase::balanced()
{
    const Phases p = make(10.0, 50.0, 1000.0, 400);
    const ThreePhase::Result r = ThreePhase::analyze(p.a, p.b, p.c, 1000.0);
    QCOMPARE(r.count, 400);
    for (double rms : r.rms)
        QVERIFY(std::abs(rms - 10.0 / std::sqrt(2.0)) < 0.05);
    QVERIFY(r.imbalance < 0.005);
    QVERIFY(std::abs(r.magnitude - 10.0) < 0.01);  // 平衡时矢量长度 = 相电流峰值
    QVERIFY2(std::abs(r.frequency - 50.0) < 0.2, qPrintable(QString::number(r.frequency)));
    QCOMPARE(int(r.trail.size()), 400);
    // 余辉是个正圆：每一点离圆心都是 10
    for (const ThreePhase::Vector &v : r.trail)
        QVERIFY(std::abs(std::hypot(v.alpha, v.beta) - 10.0) < 0.01);
}

void TestThreePhase::reverseSequence()
{
    const Phases p = make(5.0, 60.0, 2000.0, 400, true);
    const ThreePhase::Result r = ThreePhase::analyze(p.a, p.b, p.c, 2000.0);
    QVERIFY2(std::abs(r.frequency + 60.0) < 0.5, qPrintable(QString::number(r.frequency)));  // 反序：负的
}

void TestThreePhase::imbalance()
{
    // C 相小 5%：不平衡度约 5%，余辉成了椭圆(最长和最短不一样)
    const Phases p = make(10.0, 50.0, 1000.0, 400, false, 0.95);
    const ThreePhase::Result r = ThreePhase::analyze(p.a, p.b, p.c, 1000.0);
    QVERIFY2(std::abs(r.imbalance - 0.05) < 0.005, qPrintable(QString::number(r.imbalance)));
    double longest = 0.0, shortest = 1e9;
    for (const ThreePhase::Vector &v : r.trail) {
        longest = std::max(longest, std::hypot(v.alpha, v.beta));
        shortest = std::min(shortest, std::hypot(v.alpha, v.beta));
    }
    QVERIFY(longest - shortest > 0.2);
}

void TestThreePhase::clarke()
{
    // A 相在 α 轴上：ia = 1、ib = ic = -0.5 → (1, 0)
    ThreePhase::Vector v = ThreePhase::clarke(1.0, -0.5, -0.5);
    QVERIFY(std::abs(v.alpha - 1.0) < 1e-12 && std::abs(v.beta) < 1e-12);
    // 零序分量(三相一样)不进矢量
    v = ThreePhase::clarke(3.0, 3.0, 3.0);
    QVERIFY(std::abs(v.alpha) < 1e-12 && std::abs(v.beta) < 1e-12);
}

void TestThreePhase::emptyAndStopped()
{
    QCOMPARE(ThreePhase::analyze({}, {}, {}, 1000.0).count, 0);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const ThreePhase::Result partial = ThreePhase::analyze({1, nan, 1}, {1, 1, 1}, {1, 1, 1}, 1000.0);
    QCOMPARE(partial.count, 2);  // 有一相是空的帧跳过
    // 停机(全是 0)、不知道采样率：频率是 0，不报乱跳的数
    const ThreePhase::Result stopped = ThreePhase::analyze(std::vector<float>(100, 0.0f), std::vector<float>(100, 0.0f),
                                                           std::vector<float>(100, 0.0f), 1000.0);
    QCOMPARE(stopped.frequency, 0.0);
    const Phases p = make(10.0, 50.0, 1000.0, 400);
    QCOMPARE(ThreePhase::analyze(p.a, p.b, p.c, 0.0).frequency, 0.0);
}

void TestThreePhase::inverseAndStrobe()
{
    // 逆变换：平衡的三相变过去再变回来是原来的值
    const ThreePhase::Vector v = ThreePhase::clarke(3.0, -1.0, -2.0);
    const auto back = ThreePhase::inverseClarke(v);
    QVERIFY(std::abs(back[0] - 3.0) < 1e-9);
    QVERIFY(std::abs(back[1] + 1.0) < 1e-9);
    QVERIFY(std::abs(back[2] + 2.0) < 1e-9);

    // 频闪：50 Hz、1 kHz 采样，一圈 20 个点。找朝 β 方向(90°)的点，A 相正好过零
    const Phases p = make(10.0, 50.0, 1000.0, 200);
    const ThreePhase::Result r = ThreePhase::analyze(p.a, p.b, p.c, 1000.0);
    const int index = ThreePhase::closestAngle(r.trail, kPi / 2.0, 20);
    QVERIFY(index >= 180);  // 只在最近一圈里找
    const ThreePhase::Vector picked = r.trail[size_t(index)];
    QVERIFY(std::abs(std::atan2(picked.beta, picked.alpha) - kPi / 2.0) < 2.0 * kPi / 20.0);
    QVERIFY(std::abs(ThreePhase::inverseClarke(picked)[0]) < 3.2);  // 10·sin(18°)
    QCOMPARE(ThreePhase::closestAngle({}, 0.0, 20), -1);

    // 插值：任意角度都对得上(不是一格 18° 地跳)，长度还是峰值
    for (double degrees : {5.0, 47.0, 133.0, -101.0}) {
        const double target = degrees * kPi / 180.0;
        const ThreePhase::Vector at = ThreePhase::atAngle(r.trail, target, 20);
        QVERIFY(std::abs(std::remainder(std::atan2(at.beta, at.alpha) - target, 2.0 * kPi)) < 0.01);
        QVERIFY(std::abs(std::hypot(at.alpha, at.beta) - 10.0) < 0.6);  // 弦比弧短一点
    }
    const ThreePhase::Vector none = ThreePhase::atAngle({}, 0.0, 20);
    QCOMPARE(none.alpha, 0.0);
}

QTEST_GUILESS_MAIN(TestThreePhase)
#include "tst_threephase.moc"
