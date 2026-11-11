// 频谱瀑布图：有新数据才算一行、最亮的频点在信号频率上、暂停不往下流、设置存取
#include <QJsonObject>
#include <QTest>

#include <cmath>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/waterfalltile.h"

class TestWaterfall : public QObject
{
    Q_OBJECT
private slots:
    void rowsFollowSignal();
    void saveAndLoad();
};

static void appendSine(ChannelStore &store, qint64 from, int count, double hz, double rate)
{
    QList<QList<float>> frames;
    for (int i = 0; i < count; ++i)
        frames.append(QList<float>{float(std::sin(2.0 * 3.14159265358979323846 * hz * double(from + i) / rate))});
    store.appendFrames(frames);
}

static double peakHz(const WaterfallView::Row &row)
{
    const auto best = std::max_element(row.decibels.begin() + 1, row.decibels.end());
    return double(best - row.decibels.begin()) * row.binHz;
}

void TestWaterfall::rowsFollowSignal()
{
    ChannelStore store(20000);
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000.0);  // 1 kHz 采样
    FrameRateMeter meter(&store);
    WaterfallTile tile(QStringLiteral("t"), &store, &window, &meter);
    QCOMPARE(tile.sampleRate(), 1000.0);

    QVERIFY(!tile.captureRow());  // 还没数据
    appendSine(store, 0, 2000, 100.0, 1000.0);
    QVERIFY(tile.captureRow());
    QVERIFY(!tile.captureRow());  // 没新数据：不算
    QCOMPARE(int(tile.view()->rows().size()), 1);
    QVERIFY(std::abs(peakHz(tile.view()->rows().front()) - 100.0) < 2.0);

    // 频率变了：新的一行在最前面
    appendSine(store, 2000, 2000, 250.0, 1000.0);
    QVERIFY(tile.captureRow());
    QCOMPARE(int(tile.view()->rows().size()), 2);
    QVERIFY(std::abs(peakHz(tile.view()->rows().front()) - 250.0) < 2.0);
    QVERIFY(std::abs(peakHz(tile.view()->rows().back()) - 100.0) < 2.0);

    // 暂停：不往下流
    window.setPaused(true);
    appendSine(store, 4000, 500, 250.0, 1000.0);
    QVERIFY(!tile.captureRow());
    window.setPaused(false);
    QVERIFY(tile.captureRow());

    // 清空数据：以前的行也清掉
    store.clear();
    QCOMPARE(int(tile.view()->rows().size()), 0);
}

void TestWaterfall::saveAndLoad()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    WaterfallTile tile(QStringLiteral("t"), &store, &window, &meter);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channel", 3}, {"points", 2048}, {"rangeDb", 80},
                                                       {"sampleRate", 500.0}}}});
    QCOMPARE(tile.sampleRate(), 500.0);
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("channel").toInt(), 3);
    QCOMPARE(saved.value("points").toInt(), 2048);
    QCOMPARE(saved.value("rangeDb").toDouble(), 80.0);
    // 乱写的点数：按 1024
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"points", 1000}}}});
    QCOMPARE(tile.toJson().value("settings").toObject().value("points").toInt(), 1024);
}

QTEST_MAIN(TestWaterfall)
#include "tst_waterfall.moc"
