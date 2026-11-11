// 光环控件：按名字自动找三相通道、算出来的有效值和相序对、跟着时间窗口(暂停)、
// 删插通道时编号跟着挪、设置存取
#include <QJsonArray>
#include <QJsonObject>
#include <QTest>

#include <cmath>

#include "comm/protocolparser.h"
#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/halotile.h"

class TestHaloTile : public QObject
{
    Q_OBJECT
private slots:
    void guessesByName();
    void analyzesWindow();
    void followsPause();
    void channelShift();
    void saveAndLoad();
};

namespace {
constexpr double kTwoPi = 6.283185307179586;

// 通道：0 温度、1 A相、2 B相、3 C相；50 Hz、峰值 amplitude，1 kHz 采样
void fill(ChannelStore &store, qint64 from, int count, double amplitude, bool reverse = false)
{
    QList<QList<float>> frames;
    for (int i = 0; i < count; ++i) {
        const double t = double(from + i) / 1000.0;
        const double shift = reverse ? -kTwoPi / 3.0 : kTwoPi / 3.0;
        frames.append({25.0f, float(amplitude * std::cos(kTwoPi * 50.0 * t)),
                       float(amplitude * std::cos(kTwoPi * 50.0 * t - shift)),
                       float(amplitude * std::cos(kTwoPi * 50.0 * t + shift))});
    }
    store.appendFrames(frames);
}

void name(ChannelStore &store)
{
    store.applyMeta({{QStringLiteral("温度"), QStringLiteral("°C")},
                     {QStringLiteral("A相"), QStringLiteral("A")},
                     {QStringLiteral("B相"), QStringLiteral("A")},
                     {QStringLiteral("C相"), QStringLiteral("A")}});
}
} // namespace

void TestHaloTile::guessesByName()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    HaloTile tile(QStringLiteral("t"), &store, &window, nullptr);
    // 还没通道：先按 0 / 1 / 2
    QCOMPARE(tile.view()->channels[0], 0);
    name(store);
    fill(store, 0, 10, 1.0);
    QCOMPARE(tile.view()->channels[0], 1);
    QCOMPARE(tile.view()->channels[1], 2);
    QCOMPARE(tile.view()->channels[2], 3);
    // 没设置过的不存通道，下次照样按名字找
    QVERIFY(!tile.toJson().value("settings").toObject().contains("channels"));
}

void TestHaloTile::analyzesWindow()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000.0);
    HaloTile tile(QStringLiteral("t"), &store, &window, nullptr);
    name(store);
    fill(store, 0, 1000, 10.0);
    QCOMPARE(tile.view()->sampleRate(), 1000.0);
    ThreePhase::Result result = tile.view()->analyze();
    QCOMPARE(result.count, 200);  // 默认最近 200 帧
    for (double rms : result.rms)
        QVERIFY(std::abs(rms - 10.0 / std::sqrt(2.0)) < 0.05);
    QVERIFY(std::abs(result.frequency - 50.0) < 1.0);  // 正序

    // 反序：频率是负的
    store.clear();
    fill(store, 0, 1000, 10.0, true);
    result = tile.view()->analyze();
    QVERIFY(std::abs(result.frequency + 50.0) < 1.0);

    // 通道编号不存在：什么也不算
    tile.view()->channels[2] = 9;
    QCOMPARE(tile.view()->analyze().count, 0);
}

void TestHaloTile::followsPause()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000.0);
    HaloTile tile(QStringLiteral("t"), &store, &window, nullptr);
    name(store);
    fill(store, 0, 1000, 10.0);
    window.setPaused(true);
    // 暂停后电流变大：光环还停在暂停那一刻
    fill(store, 1000, 1000, 20.0);
    QVERIFY(std::abs(tile.view()->analyze().rms[0] - 10.0 / std::sqrt(2.0)) < 0.05);
    window.setPaused(false);
    QVERIFY(std::abs(tile.view()->analyze().rms[0] - 20.0 / std::sqrt(2.0)) < 0.1);
}

void TestHaloTile::channelShift()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    HaloTile tile(QStringLiteral("t"), &store, &window, nullptr);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channels", QJsonArray{4, 5, 6}}}}});
    tile.channelInserted(2);  // 前面插了一个 function 通道：都往后挪
    QCOMPARE(tile.view()->channels[0], 5);
    QCOMPARE(tile.view()->channels[2], 7);
    tile.channelRemoved(2);
    QCOMPARE(tile.view()->channels[0], 4);
    QCOMPARE(tile.view()->channels[2], 6);
}

void TestHaloTile::saveAndLoad()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    HaloTile tile(QStringLiteral("t"), &store, &window, nullptr);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channels", QJsonArray{3, 1, 2}},
                                                        {"window", 500},
                                                        {"fullScale", 15.0},
                                                        {"warnRms", 8.5},
                                                        {"slowMotion", false}}}});
    QCOMPARE(tile.view()->channels[0], 3);
    QCOMPARE(tile.view()->windowFrames, 500);
    // 设置过通道：之后通道出来不再按名字猜
    name(store);
    fill(store, 0, 10, 1.0);
    QCOMPARE(tile.view()->channels[0], 3);

    HaloTile copy(QStringLiteral("t"), &store, &window, nullptr);
    copy.loadJson(tile.toJson());
    QCOMPARE(copy.view()->channels[0], 3);
    QCOMPARE(copy.view()->channels[1], 1);
    QCOMPARE(copy.view()->windowFrames, 500);
    QCOMPARE(copy.view()->fullScale, 15.0);
    QCOMPARE(copy.view()->warnRms, 8.5);
    QCOMPARE(copy.view()->slowMotion, false);
    // 没存这一项(刚加这个选项前的布局)：默认慢放
    HaloTile old(QStringLiteral("t"), &store, &window, nullptr);
    old.loadJson(QJsonObject{{"settings", QJsonObject{{"window", 300}}}});
    QVERIFY(old.view()->slowMotion);
    QCOMPARE(copy.typeName(), QStringLiteral("halo"));
}

QTEST_MAIN(TestHaloTile)
#include "tst_halotile.moc"
