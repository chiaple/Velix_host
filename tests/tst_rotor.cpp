// 转子角度视图：单位换算、电角度 / 机械角互换、误差绕一圈取近的那边；控件读通道算角度、设置存取、通道编号跟着挪
#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

#include <cmath>

#include "analysis/rotorangle.h"
#include "data/channelstore.h"
#include "ui/rotortile.h"

class TestRotor : public QObject
{
    Q_OBJECT

private slots:
    void conversions();
    void tileAnglesAndError();
    void settingsRoundTrip();
};

void TestRotor::conversions()
{
    using namespace RotorAngle;
    QCOMPARE(toDegrees(M_PI, Unit::Radians, 0), 180.0);
    QCOMPARE(toDegrees(-90, Unit::Degrees, 0), 270.0);
    QCOMPARE(toDegrees(725, Unit::Degrees, 0), 5.0);
    QCOMPARE(toDegrees(1024, Unit::Counts, 4096), 90.0);
    QVERIFY(std::isnan(toDegrees(1, Unit::Counts, 0)));
    QVERIFY(std::isnan(toDegrees(NAN, Unit::Degrees, 0)));
    QCOMPARE(wrap180(359.0 - 1.0), -2.0);
    QCOMPARE(wrap180(1.0 - 359.0), 2.0);
    QCOMPARE(wrap180(180.0), -180.0);
    QCOMPARE(convert(100, Kind::Mechanical, Kind::Electrical, 4), 40.0);  // 400° → 40°
    QCOMPARE(convert(40, Kind::Electrical, Kind::Mechanical, 4), 10.0);
    QCOMPARE(convert(40, Kind::Electrical, Kind::Electrical, 4), 40.0);
    QCOMPARE(convert(40, Kind::Electrical, Kind::Mechanical, 0), 40.0);  // 极对数填错按 1
}

// 实测角(编码器计数，机械角)和估计角(弧度，电角度)放在一起：都换成电角度比，误差绕一圈取近的
void TestRotor::tileAnglesAndError()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("enc"), QString()}, {QStringLiteral("hfi"), QString()}});
    RotorTile tile(QStringLiteral("r"), &store);
    RotorTile::Settings s;
    s.measured = 0;
    s.estimates[0] = 1;
    s.unit = RotorAngle::Unit::Degrees;
    s.input = RotorAngle::Kind::Mechanical;
    s.display = RotorAngle::Kind::Mechanical;
    s.polePairs = 4;
    tile.setSettings(s);
    QVERIFY(std::isnan(tile.displayedAngle(0)));  // 还没数据
    QVERIFY(std::isnan(tile.errorDegrees(0)));
    store.appendFrames({{89.0f, 92.0f}});  // 机械 89° / 92° → 电角度 356° / 8°：差 +12°，不是 −348°
    QCOMPARE(tile.displayedAngle(0), 89.0);
    QVERIFY(std::abs(tile.errorDegrees(0) - 12.0) < 1e-9);
    s.display = RotorAngle::Kind::Electrical;
    tile.setSettings(s);
    QCOMPARE(tile.displayedAngle(0), 356.0);
    QVERIFY(std::isnan(tile.errorDegrees(1)));  // 第二路没选
    tile.grab();  // 画一遍不崩
}

void TestRotor::settingsRoundTrip()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("a"), QString()}, {QStringLiteral("b"), QString()}, {QStringLiteral("c"), QString()}});
    RotorTile tile(QStringLiteral("r"), &store);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"measured", 2}, {"estimates", QJsonArray{0, 1}},
                                                       {"unit", "counts"}, {"fullScale", 1000},
                                                       {"input", "mechanical"}, {"display", "mechanical"},
                                                       {"polePairs", 7}}}});
    const RotorTile::Settings &s = tile.settings();
    QCOMPARE(s.measured, 2);
    QCOMPARE(s.estimates[0], 0);
    QCOMPARE(s.estimates[1], 1);
    QCOMPARE(s.estimates[2], -1);
    QVERIFY(s.unit == RotorAngle::Unit::Counts);
    QCOMPARE(s.fullScale, 1000.0);
    QVERIFY(s.input == RotorAngle::Kind::Mechanical);
    QCOMPARE(s.polePairs, 7);
    RotorTile again(QStringLiteral("x"), &store);
    again.loadJson(tile.toJson());
    QCOMPARE(again.settings().estimates[1], 1);
    QCOMPARE(again.settings().polePairs, 7);
    // 删了第 1 路(b)：估计角 2 不用了，实测角 c 挪到 1
    again.channelRemoved(1);
    QCOMPARE(again.settings().estimates[1], -1);
    QCOMPARE(again.settings().measured, 1);
    again.channelInserted(0);
    QCOMPARE(again.settings().measured, 2);
    QCOMPARE(again.settings().estimates[0], 1);
    // 老布局 / 空设置：默认值，不崩
    RotorTile empty(QStringLiteral("e"), &store);
    empty.loadJson(QJsonObject{});
    QCOMPARE(empty.settings().measured, -1);
    QCOMPARE(empty.settings().polePairs, 4);
}

QTEST_MAIN(TestRotor)
#include "tst_rotor.moc"
