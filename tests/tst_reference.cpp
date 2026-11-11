// 波形图的参考波形：读 CSV、存进布局再读回、文件没了不出错
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QTest>

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/waveformtile.h"
#include "ui/waveformview.h"

class TestReference : public QObject
{
    Q_OBJECT
private slots:
    void loadSaveAndMissing();
};

void TestReference::loadSaveAndMissing()
{
    const QString path = QDir::temp().filePath(QStringLiteral("velix-reference-test.csv"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\xEF\xBB\xBF帧号,时间 (s),正弦,电流 (A)\r\n0,0,0,1\r\n1,0.001,0.5,2\r\n2,0.002,1,\r\n");
    }
    ChannelStore store(1000);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    WaveformTile tile(QStringLiteral("t"), &store, &window, &meter);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", true}, {"reference", path}}}});

    const WaveformView::Reference &reference = tile.view()->reference();
    QCOMPARE(reference.names, (QList<QString>{QStringLiteral("正弦"), QStringLiteral("电流")}));
    QCOMPARE(reference.units.at(1), QStringLiteral("A"));
    QCOMPARE(reference.frames(), 3);
    QCOMPARE(reference.data[1][1], 2.0f);
    QVERIFY(std::isnan(reference.data[1][2]));  // 空格子
    QCOMPARE(reference.intervalUs, 1000.0);
    QCOMPARE(reference.fileName, QStringLiteral("velix-reference-test.csv"));
    QCOMPARE(tile.toJson().value("settings").toObject().value("reference").toString(), path);

    // 文件没了：不显示参考，也不存了
    QFile::remove(path);
    WaveformTile again(QStringLiteral("a"), &store, &window, &meter);
    again.loadJson(QJsonObject{{"settings", QJsonObject{{"reference", path}}}});
    QVERIFY(again.view()->reference().isEmpty());
    QVERIFY(!again.toJson().value("settings").toObject().contains("reference"));
}

QTEST_MAIN(TestReference)
#include "tst_reference.moc"
