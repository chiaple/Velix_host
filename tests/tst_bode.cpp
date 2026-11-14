#include <QTest>
#include <QJsonArray>
#include <cmath>
#include <random>
#include <QSignalSpy>
#include <QTimer>
#include <QDialog>
#include <QComboBox>
#include <QMenu>
#include "data/channelstore.h"
#include "data/timewindow.h"
#include "data/frameratemeter.h"
#include "ui/theme.h"
#include "analysis/frequencyresponse.h"
#include "ui/bodetile.h"
using namespace FrequencyResponse;

class TestBode : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { Theme::apply(*qApp); }
    void measuredModeAndPersistence();
    void settingsCanShrinkAndCancel();
    void continuousModels();
    void discreteModels();
    void validationAndPrecision();
    void layoutRoundTrip();
};
class MenuBode : public BodeTile {
public:
    using BodeTile::BodeTile;
    using BodeTile::fillContextMenu;
};
void TestBode::measuredModeAndPersistence()
{
    ChannelStore store(100000);
    QList<QList<float>> rows;
    std::mt19937 engine(17); std::uniform_real_distribution<float> distribution(-1, 1); double state = 0;
    for (int i = 0; i < 32768; ++i) { const float input = distribution(engine); state = 0.9 * state + 0.1 * input; rows.append({input, float(state)}); }
    store.appendFrames(rows); store.applyMeta({{"输入", "V"}, {"输出", "V"}});
    TimeWindow window(&store); window.setFrameIntervalUs(1000); window.setSize(rows.size()); window.setPaused(true);
    FrameRateMeter meter(&store);
    BodeTile tile("实测与一阶低通模型"); tile.setDataContext(&store, &window, &meter);
    Model model; model.domain = Domain::Z; model.numerator = {0.1}; model.denominator = {1, -0.9}; model.maximumHz = 400; model.minimumHz = 1;
    auto settings = model.toJson(); settings.insert("viewMode", "compare");
    settings.insert("measurement", QJsonObject{{"input", 0}, {"output", 1}, {"segmentSize", 1024}, {"coherence", 0.8}});
    tile.loadJson({{"settings", settings}}); tile.resize(1000, 700); tile.show();
    QTRY_VERIFY(tile.measuredResponse().validPoints > 300);
    QVERIFY(tile.measuredResponse().error.isEmpty()); QVERIFY(tile.findChild<QTimer *>("bodeMeasurementRefresh")->isActive());
    const auto csv = tile.responseCsv(); QVERIFY(csv.contains("Coherence")); QVERIFY(csv.contains("Model magnitude"));
    BodeTile restored("restored"); restored.setDataContext(&store, &window, &meter); restored.loadJson(tile.toJson());
    QCOMPARE(restored.toJson().value("settings"), tile.toJson().value("settings"));
    restored.show(); QTRY_COMPARE(restored.measuredResponse().validPoints, tile.measuredResponse().validPoints);
    QCOMPARE(restored.measuredResponse().points[50].magnitudeDb, tile.measuredResponse().points[50].magnitudeDb);
    if (!qEnvironmentVariable("VELIX_MEASURED_BODE_PREVIEW").isEmpty()) {
        QVERIFY(QTest::qWaitForWindowExposed(&tile));
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_MEASURED_BODE_PREVIEW")));
    }
    tile.hide(); QVERIFY(!tile.findChild<QTimer *>("bodeMeasurementRefresh")->isActive());
    tile.show(); QSignalSpy ready(&tile, &BodeTile::measurementReady); QTRY_VERIFY(!ready.isEmpty());
    settings.insert("measurement", QJsonObject{{"input", 0}, {"output", 0}});
    tile.loadJson({{"settings", settings}}); QVERIFY(!tile.response().error.isEmpty()); QCOMPARE(tile.measuredResponse().validPoints, 0);
    settings.insert("measurement", QJsonObject{{"input", 0}, {"output", 1}}); tile.loadJson({{"settings", settings}});
    QTRY_VERIFY(tile.measuredResponse().validPoints > 300);
    store.clear(); QTest::qWait(40); QCOMPARE(tile.measuredResponse().validPoints, 0); QVERIFY(!tile.response().error.isEmpty());
    tile.loadJson({{"settings", model.toJson()}}); QCOMPARE(tile.response().points.size(), 600);
    QVERIFY(!tile.findChild<QTimer *>("bodeMeasurementRefresh")->isActive());
}
void TestBode::settingsCanShrinkAndCancel()
{
    MenuBode tile("settings"); const auto before = tile.toJson().value("settings");
    QMenu menu; tile.fillContextMenu(&menu);
    bool found = false, shrank = false;
    QTimer::singleShot(0, &tile, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        found = true; dialog->resize(560, 380); QCoreApplication::processEvents(); shrank = dialog->height() <= 400;
        dialog->reject();
    });
    menu.actions().first()->trigger();
    QVERIFY(found); QVERIFY(shrank); QCOMPARE(tile.toJson().value("settings"), before);
}

void TestBode::continuousModels()
{
    Model m; m.numerator = {1}; m.denominator = {1, 1};
    auto p = evaluate(m, 1 / (2 * std::acos(-1)));
    QVERIFY(std::abs(p.magnitudeDb + 3.010299956639812) < 1e-9);
    QVERIFY(std::abs(p.phaseDeg + 45) < 1e-9);
    m.denominator = {1, 0}; p = evaluate(m, 1);
    QVERIFY(std::abs(p.magnitudeDb + 20 * std::log10(2 * std::acos(-1))) < 1e-9);
    QVERIFY(std::abs(p.phaseDeg + 90) < 1e-9);
    m.numerator = {2}; m.denominator = {1}; p = evaluate(m, 100);
    QVERIFY(std::abs(p.magnitudeDb - 6.020599913279624) < 1e-9);
    QCOMPARE(p.phaseDeg, 0.0);
    m.numerator = {1}; m.denominator = {1, 0, 0, 0, 0}; m.minimumHz = 100; m.maximumHz = 10000;
    auto highOrder = calculate(m);
    QVERIFY(std::abs(highOrder.points.first().phaseDeg + 360) < 1e-8);
    m.denominator = {1, 4, 6, 4, 1}; highOrder = calculate(m);
    QVERIFY(std::abs(highOrder.points.first().phaseDeg + 4 * std::atan(2 * std::acos(-1) * 100) * 180 / std::acos(-1)) < 1e-8);
    m.minimumHz = 0.1; m.maximumHz = 1000;
    m.numerator = {1}; m.denominator = {1, 0.02, 1}; p = evaluate(m, 1 / (2 * std::acos(-1)));
    QVERIFY(std::abs(p.magnitudeDb - 20 * std::log10(50)) < 1e-8);
    QVERIFY(std::abs(p.phaseDeg + 90) < 1e-8);
}
void TestBode::discreteModels()
{
    Model m; m.domain = Domain::Z; m.maximumHz = 500;
    m.numerator = {0, 1}; m.denominator = {1};
    auto p = evaluate(m, 250);
    QVERIFY(std::abs(p.magnitudeDb) < 1e-9); QVERIFY(std::abs(p.phaseDeg + 90) < 1e-9);
    m.numerator = {0.5, 0.5}; p = evaluate(m, 250);
    QVERIFY(std::abs(p.magnitudeDb + 3.010299956639812) < 1e-9);
    QVERIFY(std::abs(p.phaseDeg + 45) < 1e-9);
    p = evaluate(m, 500); QVERIFY(std::isinf(p.magnitudeDb) && p.magnitudeDb < 0); QVERIFY(std::isnan(p.phaseDeg));
    m.numerator = {1}; m.denominator = {1, 1};
    p = evaluate(m, 500); QVERIFY(std::isnan(p.magnitudeDb));
    m.denominator = {1}; m.numerator = QList<double>(33, 0); m.numerator.last() = 1;
    m.points = 64; m.minimumHz = 1e-6; m.maximumHz = 499;
    const auto response = calculate(m);
    QVERIFY(response.error.isEmpty()); QCOMPARE(response.points.size(), 64);
    QVERIFY(std::abs(response.points.last().phaseDeg + 360 * 32 * 499.0 / 1000) < 1e-7);
    QVERIFY(std::isnan(evaluate(m, 501).magnitudeDb));
    m.minimumHz = 400;
    const auto lateStart = calculate(m);
    QVERIFY(std::abs(lateStart.points.first().phaseDeg + 360 * 32 * 0.4) < 1e-7);
    m.minimumHz = 1; m.maximumHz = 100; m.numerator = {1}; m.denominator = {1, -4, 6, -4, 1};
    const auto integrator = calculate(m);
    QVERIFY(std::abs(integrator.points.last().phaseDeg + 288) < 1e-7);
}
void TestBode::validationAndPrecision()
{
    QList<double> values; QString error;
    QVERIFY(parseCoefficients("[1, 0, 1e-3]", &values, &error)); QCOMPARE(values, QList<double>({1, 0, 0.001}));
    QVERIFY(!parseCoefficients("1+s", &values, &error)); QVERIFY(!parseCoefficients("nan", &values, &error));
    QVERIFY(!parseCoefficients("", &values, &error));
    Model m; m.denominator = {0, 0}; QVERIFY(!calculate(m).error.isEmpty());
    m.denominator = {1}; m.numerator = {0, 0, 1}; m.maximumHz = 1e12;
    QVERIFY(std::abs(evaluate(m, 1e12).magnitudeDb) < 1e-9);
    m.numerator = QList<double>(33, 0); m.denominator = QList<double>(33, 0);
    m.numerator.first() = 2e300; m.denominator.first() = 1e300;
    QVERIFY(std::abs(evaluate(m, 1e12).magnitudeDb - 6.020599913279624) < 1e-8);
    m.numerator = {0}; m.denominator = {1};
    QVERIFY(std::isinf(evaluate(m, 1).magnitudeDb));
    m.domain = Domain::Z; QVERIFY(!validate(m).isEmpty());
    m.maximumHz = 500; m.sampleRate = 0; QVERIFY(!validate(m).isEmpty());
    QVERIFY(!validate(Model::fromJson(QJsonObject{{"domain", "wrong"}})).isEmpty());
}
void TestBode::layoutRoundTrip()
{
    BodeTile tile("Bode");
    QCOMPARE(tile.response().points.size(), 600);
    Model m; m.domain = Domain::Z; m.numerator = {0.1}; m.denominator = {1, -0.9}; m.maximumHz = 500;
    tile.loadJson(QJsonObject{{"settings", m.toJson()}});
    BodeTile restored("restored"); restored.loadJson(tile.toJson());
    QCOMPARE(restored.toJson().value("settings"), tile.toJson().value("settings"));
    QCOMPARE(restored.response().points.size(), 600);
    QVERIFY(std::abs(restored.response().points[100].magnitudeDb - tile.response().points[100].magnitudeDb) < 1e-12);
    tile.resize(650, 500); tile.show(); QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QVERIFY(!tile.grab().isNull());
    if (!qEnvironmentVariable("VELIX_BODE_PREVIEW").isEmpty())
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_BODE_PREVIEW")));
    m.denominator = {0}; tile.loadJson(QJsonObject{{"settings", m.toJson()}});
    QVERIFY(!tile.response().error.isEmpty()); QVERIFY(tile.response().points.isEmpty());
}
QTEST_MAIN(TestBode)
#include "tst_bode.moc"
