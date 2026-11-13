#include <QTest>
#include <QElapsedTimer>
#include <cmath>
#include <limits>
#include "analysis/harmonicdecomposition.h"
using namespace HarmonicDecomposition;
class TestHarmonicDecomposition : public QObject
{
    Q_OBJECT
private slots:
    void amplitudePhaseAndDc();
    void squareWaveAndAutoFrequency();
    void validationAndMissingSamples();
    void highOrderWorkload();
};
namespace { constexpr double pi = 3.14159265358979323846; }
void TestHarmonicDecomposition::amplitudePhaseAndDc()
{
    std::vector<float> samples;
    const double rate = 1000, f = 13.7, start = 0.123;
    for (int i = 0; i < 2000; ++i) {
        const double t = i / rate + start;
        samples.push_back(float(0.3 + 1.2 * std::cos(2*pi*f*t + 0.4) + 0.4 * std::cos(2*pi*3*f*t - 0.8)));
    }
    for (int i = 0; i < 2000; i += 97) samples[size_t(i)] = std::numeric_limits<float>::quiet_NaN();
    const auto fit = analyze(samples, rate, f, 5);
    QVERIFY2(fit.error.isEmpty(), qPrintable(fit.error)); QCOMPARE(fit.components.size(), 6);
    QVERIFY(std::abs(fit.components[0].cosine - 0.3) < 1e-7);
    QVERIFY(std::abs(fit.components[1].amplitude() - 1.2) < 1e-7);
    QVERIFY(std::abs(fit.components[3].amplitude() - 0.4) < 1e-7);
    const double expected = (2*pi*f*start + 0.4) * 180 / pi;
    QVERIFY(std::abs(std::remainder(fit.components[1].phaseDeg() - expected, 360.0)) < 1e-5);
    QVERIFY(fit.rmsError({0, 1, 3}) < 1e-6);
    QVERIFY(std::abs(fit.rmsError({1, 3}) - 0.3) < 1e-6);
    QVERIFY(fit.rmsError({0, 1}) > fit.rmsError({0, 1, 3}));
}
void TestHarmonicDecomposition::squareWaveAndAutoFrequency()
{
    std::vector<float> samples;
    for (int i = 0; i < 2048; ++i) samples.push_back(std::sin(2*pi*8*(i + 0.5)/1024) >= 0 ? 1.f : -1.f);
    const auto fit = analyze(samples, 1024, 8, 9);
    QVERIFY(fit.error.isEmpty());
    QVERIFY(std::abs(fit.components[1].amplitude() - 4/pi) < 0.002);
    QVERIFY(std::abs(fit.components[3].amplitude() - 4/(3*pi)) < 0.002);
    QVERIFY(fit.components[2].amplitude() < 1e-6);
    QVERIFY(fit.rmsError({0, 1, 3, 5, 7, 9}) < fit.rmsError({0, 1}));
    const auto automatic = analyze(samples, 1024, 0, 9);
    QVERIFY2(automatic.error.isEmpty(), qPrintable(automatic.error));
    QVERIFY(std::abs(automatic.fundamentalHz - 8) < 0.02);
}
void TestHarmonicDecomposition::validationAndMissingSamples()
{
    std::vector<float> samples(1024, 3);
    QVERIFY(!analyze(samples, 0).error.isEmpty());
    QVERIFY(!analyze(samples, 1000, -1).error.isEmpty());
    QVERIFY(!analyze(samples, 1000, 500).error.isEmpty());
    QVERIFY(!analyze(samples, 1000, 499.99999).error.isEmpty());
    QVERIFY(!analyze(samples, 1000, 0.5).error.isEmpty());
    QVERIFY(!analyze(samples, 1000, 10, 100).error.isEmpty());
    QVERIFY(!analyze(samples, 1000).error.isEmpty()); // 只有直流，不能自动认作基频
    const auto dc = analyze(samples, 1000, 10);
    QVERIFY(dc.error.isEmpty()); QVERIFY(std::abs(dc.components[0].cosine - 3) < 1e-10);
    QVERIFY(dc.rmsError({0}) < 1e-10); QVERIFY(std::abs(dc.rmsError({}) - 3) < 1e-10);
    for (auto &value : samples) value = std::numeric_limits<float>::quiet_NaN();
    QVERIFY(!analyze(samples, 1000, 10).error.isEmpty());
}
void TestHarmonicDecomposition::highOrderWorkload()
{
    std::vector<float> samples(8192);
    for (int i = 0; i < int(samples.size()); ++i) {
        double value = 0.3;
        for (int k = 1; k <= 16; ++k) value += std::cos(2*pi*8*k*i/1024 + 0.17*k) / k;
        samples[size_t(i)] = float(value);
    }
    QElapsedTimer timer; timer.start();
    for (int iteration = 0; iteration < 3; ++iteration) {
        const auto fit = analyze(samples, 1024, iteration == 2 ? 0 : 8, 16);
        QVERIFY2(fit.error.isEmpty(), qPrintable(fit.error));
        QCOMPARE(fit.components.size(), 17);
        QVERIFY(std::abs(fit.components[1].amplitude() - 1) < 1e-5);
    }
    qInfo() << "8192 samples / 16 harmonics / 3 analyses:" << timer.elapsed() << "ms";
}

QTEST_GUILESS_MAIN(TestHarmonicDecomposition)
#include "tst_harmonicdecomposition.moc"
