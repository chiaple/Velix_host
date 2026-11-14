#include <QTest>
#include <cmath>
#include <random>
#include "analysis/measuredresponse.h"
#include "analysis/frequencyresponse.h"
using namespace MeasuredResponse;
static std::vector<float> noise(int count, unsigned seed = 17)
{
    std::mt19937 engine(seed); std::uniform_real_distribution<float> distribution(-1, 1);
    std::vector<float> values; values.reserve(size_t(count));
    for (int i = 0; i < count; ++i) values.push_back(distribution(engine));
    return values;
}
class TestMeasuredResponse : public QObject {
    Q_OBJECT
private slots:
    void gainAndDelay();
    void firstOrderMatchesModel();
    void lowCoherenceRejected();
    void missingSamplesKeepTime();
    void narrowExcitationKeepsGaps();
    void validatesInputs();
};
void TestMeasuredResponse::gainAndDelay()
{
    const auto input = noise(65536); std::vector<float> output(input.size(), 0);
    for (size_t i = 2; i < output.size(); ++i) output[i] = 2 * input[i - 2];
    Options options; options.maximumHz = 450; options.minimumInputDb = -80;
    const auto result = calculate(input, output, 1000, options);
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error)); QVERIFY(result.validPoints > 400);
    QCOMPARE(result.segments, 127);
    for (const auto &point : result.points) if (point.hz >= 10) {
        QVERIFY(point.accepted); QVERIFY(point.coherence > 0.99);
        QVERIFY(std::abs(point.magnitudeDb - 20 * std::log10(2.0)) < 0.06);
        QVERIFY(std::abs(point.phaseDeg + 720 * point.hz / 1000) < 0.4);
    }
}
void TestMeasuredResponse::firstOrderMatchesModel()
{
    const auto input = noise(65536); std::vector<float> output; double state = 0;
    for (float x : input) { state = 0.9 * state + 0.1 * x; output.push_back(float(state)); }
    Options options; options.maximumHz = 400;
    const auto result = calculate(input, output, 1000, options);
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
    FrequencyResponse::Model model; model.domain = FrequencyResponse::Domain::Z;
    model.numerator = {0.1}; model.denominator = {1, -0.9}; model.sampleRate = 1000; model.maximumHz = 500;
    for (const auto &point : result.points) if (point.hz >= 10) {
        QVERIFY(point.accepted);
        const auto reference = FrequencyResponse::evaluate(model, point.hz);
        QVERIFY(std::abs(point.magnitudeDb - reference.magnitudeDb) < 0.15);
        QVERIFY(std::abs(point.phaseDeg - reference.phaseDeg) < 1.0);
    }
}
void TestMeasuredResponse::lowCoherenceRejected()
{
    const auto result = calculate(noise(65536, 3), noise(65536, 99), 1000);
    QVERIFY(!result.error.isEmpty()); QCOMPARE(result.validPoints, 0);
    for (const auto &point : result.points) { QVERIFY(!point.accepted); QVERIFY(std::isnan(point.magnitudeDb)); QVERIFY(point.coherence < 0.8); }
}
void TestMeasuredResponse::missingSamplesKeepTime()
{
    auto input = noise(8192); std::vector<float> output;
    for (float value : input) output.push_back(3 * value);
    input[1000] = std::numeric_limits<float>::quiet_NaN(); output[2000] = std::numeric_limits<float>::infinity();
    Options options; options.segmentSize = 256;
    const auto result = calculate(input, output, 1024, options);
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
    QCOMPARE(result.attemptedSegments, 63); QCOMPARE(result.segments, 59); QCOMPARE(result.binHz, 4.0);
    for (const auto &point : result.points) { QVERIFY(point.accepted); QVERIFY(std::abs(point.magnitudeDb - 20 * std::log10(3.0)) < 1e-5); QVERIFY(std::abs(point.phaseDeg) < 1e-5); }
}
void TestMeasuredResponse::narrowExcitationKeepsGaps()
{
    std::vector<float> input, output;
    for (int i = 0; i < 8192; ++i) { input.push_back(float(std::sin(2 * std::acos(-1) * 50 * i / 1024))); output.push_back(input.back() * 0.5f); }
    Options options; options.maximumHz = 500;
    const auto result = calculate(input, output, 1024, options);
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error)); QVERIFY(result.validPoints > 0 && result.validPoints <= 5);
    for (const auto &point : result.points) {
        if (point.accepted) { QVERIFY(std::abs(point.hz - 50) <= 1); QVERIFY(std::abs(point.magnitudeDb + 20 * std::log10(2.0)) < 1e-9); }
        else { QVERIFY(std::isnan(point.magnitudeDb)); QVERIFY(std::isnan(point.phaseDeg)); }
    }
}
void TestMeasuredResponse::validatesInputs()
{
    const auto input = noise(4096); Options options;
    QVERIFY(!calculate(input, input, 0).error.isEmpty());
    QVERIFY(!calculate(input, {}, 1000).error.isEmpty());
    options.segmentSize = 1000; QVERIFY(!calculate(input, input, 1000, options).error.isEmpty());
    options.segmentSize = 1024; options.maximumHz = std::numeric_limits<double>::quiet_NaN(); QVERIFY(!calculate(input, input, 1000, options).error.isEmpty());
    options.maximumHz = 500; options.minimumCoherence = 1.1; QVERIFY(!calculate(input, input, 1000, options).error.isEmpty());
    options.minimumCoherence = 0.8; options.minimumHz = 600; QVERIFY(!calculate(input, input, 1000, options).error.isEmpty());
    QVERIFY(!calculate(std::vector<float>(4096, 1), input, 1000).error.isEmpty());
    QVERIFY(!calculate(input, std::vector<float>(4096, 0), 1000).error.isEmpty());
}
QTEST_GUILESS_MAIN(TestMeasuredResponse)
#include "tst_measuredresponse.moc"
