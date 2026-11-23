// 转子角度视图：单位换算、电角度 / 机械角互换、误差绕一圈取近的那边；控件读通道算角度、设置存取、通道编号跟着挪
#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

#include <cmath>
#include <limits>

#include "analysis/rotorangle.h"
#include "data/channelstore.h"
#include "ui/rotortile.h"
#include "ui/statictile.h"
#include "ui/theme.h"

class TestRotor : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { Theme::apply(*qApp); }  // 主题颜色(磁钢 N / S)要先装上
    void conversions();
    void tileAnglesAndError();
    void settingsRoundTrip();
    void view3d();
    void staticTile();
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
// 3D 视图：存取、画出来有磁钢的颜色、转子转了画面跟着变。设了 VELIX_ROTOR_SHOT 时把画面存成图片看看
void TestRotor::view3d()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("enc"), QString()}, {QStringLiteral("hfi"), QString()}});
    RotorTile tile(QStringLiteral("r"), &store);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"measured", 0}, {"estimates", QJsonArray{1}}, {"unit", "deg"},
                                                       {"view", "3d"}}}});
    QVERIFY(tile.settings().view3d);
    QCOMPARE(tile.toJson().value("settings").toObject().value("view").toString(), QStringLiteral("3d"));
    store.appendFrames({{30.0f, 40.0f}});
    tile.resize(360, 340);
    const QImage first = tile.grab().toImage();
    if (!qEnvironmentVariableIsEmpty("VELIX_ROTOR_SHOT"))
        first.save(qEnvironmentVariable("VELIX_ROTOR_SHOT"));
    // 画面里有 N 极磁钢的颜色(带明暗，取色相接近的)
    const QColor north = Theme::color(QStringLiteral("rotorNorth"));
    int matches = 0;
    for (int y = 0; y < first.height(); y += 2)
        for (int x = 0; x < first.width(); x += 2) {
            const QColor c = first.pixelColor(x, y);
            if (c.saturation() > 60 && std::abs(c.hue() - north.hue()) < 12)
                ++matches;
        }
    QVERIFY2(matches > 50, qPrintable(QString::number(matches)));
    store.appendFrames({{120.0f, 130.0f}});
    QVERIFY(tile.grab().toImage() != first);  // 转了：画面变了
    // 老布局没有 view：2D
    RotorTile old(QStringLiteral("o"), &store);
    old.loadJson(QJsonObject{{"settings", QJsonObject{{"measured", 0}}}});
    QVERIFY(!old.settings().view3d);
}

// 静态通道控件：默认列出所有静态通道，可以只挑几个；值换成文字；存取设置；画出来不崩。
// (放在这里是因为这个测试程序已经带着主题颜色表)设了 VELIX_STATIC_SHOT 时把画面存下来看
void TestRotor::staticTile()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")}});
    StaticTile tile(QStringLiteral("s"), &store);
    QVERIFY(tile.shownChannels().isEmpty());
    store.setStaticValues({{QStringLiteral("模式"), QString()}, {QStringLiteral("故障码"), QString()},
                           {QStringLiteral("目标转速"), QStringLiteral("rpm")}},
                          {2, 0, 1500});
    QCOMPARE(tile.shownChannels().size(), 3);  // 全部
    tile.setValueLabels(QStringLiteral("模式"), QStringLiteral("0=停机, 1=运行，2=位置环; 0x10=标定"));
    QCOMPARE(tile.valueText(QStringLiteral("模式"), 2.0f), QStringLiteral("位置环"));
    QCOMPARE(tile.valueText(QStringLiteral("模式"), 16.0f), QStringLiteral("标定"));
    QCOMPARE(tile.valueText(QStringLiteral("模式"), 7.0f), QStringLiteral("7"));  // 没写到的显示数
    QCOMPARE(tile.valueText(QStringLiteral("故障码"), std::numeric_limits<float>::quiet_NaN()), QStringLiteral("—"));
    tile.setChannels({QStringLiteral("故障码"), QStringLiteral("还没出现")});
    QCOMPARE(tile.shownChannels(), (QList<int>{2}));

    StaticTile again(QStringLiteral("t"), &store);
    again.loadJson(tile.toJson());
    QCOMPARE(again.channels(), tile.channels());
    QCOMPARE(again.valueText(QStringLiteral("模式"), 1.0f), QStringLiteral("运行"));

    tile.setChannels({});
    store.setStaticValues({{QStringLiteral("故障码"), QString()}}, {3});  // 刚变：边框亮
    tile.resize(420, 200);
    const QImage image = tile.grab().toImage();
    if (!qEnvironmentVariableIsEmpty("VELIX_STATIC_SHOT"))
        image.save(qEnvironmentVariable("VELIX_STATIC_SHOT"));
    QVERIFY(!image.isNull());
}

#include "tst_rotor.moc"
