// 「协议帧」控件：列出记录、过滤、暂停、点一行看详细，控件在时解码器才记
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTest>
#include <QElapsedTimer>
#include <QTimer>
#include <memory>
#include <vector>

#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "data/framelog.h"
#include "ui/frameinspectortile.h"

class TestFrameInspector : public QObject
{
    Q_OBJECT
private slots:
    void listsAndFilters();
    void pauseAndDetails();
    void logLifetime();
    void hiddenTablesDeferAndCatchUp();
};

static QTableWidget *tableOf(FrameInspectorTile &tile)
{
    return tile.findChild<QTableWidget *>();
}

void TestFrameInspector::listsAndFilters()
{
    FrameLog log;
    ChannelStore store(100);
    StreamDecoder decoder;
    decoder.setFrameLog(&log);
    decoder.feed("before\n");  // 控件还没建：不记
    QCOMPARE(log.lastSequence(), 0);

    FrameInspectorTile tile(QStringLiteral("t"), &log, &store);
    QVERIFY(log.isActive());
    decoder.setMode(StreamDecoder::Mode::TextOnly);  // 只认文字：0x01 马上算认不出(自动识别时可能是波形帧的开头，要等)
    decoder.feed("hello\n1.5,2\n");
    decoder.feed(QByteArray("\x01\x02ok\n", 5));
    tile.refresh();
    QTableWidget *table = tableOf(tile);
    QCOMPARE(table->rowCount(), 4);
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("文字"));
    QCOMPARE(table->item(0, 4)->text(), QStringLiteral("hello"));
    QCOMPARE(table->item(1, 1)->text(), QStringLiteral("FireWater"));
    QCOMPARE(table->item(1, 4)->text(), QStringLiteral("CH0 = 1.5, CH1 = 2"));  // 还没有通道名：CH0、CH1

    auto *filter = tile.findChild<QComboBox *>();
    filter->setCurrentIndex(filter->findData(int(FrameInspectorTile::Filter::Frames)));
    QCOMPARE(table->rowCount(), 1);
    filter->setCurrentIndex(filter->findData(int(FrameInspectorTile::Filter::Problems)));
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("未识别"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("01 02"));

    // 过滤方式存进布局
    const QJsonObject saved = tile.toJson();
    FrameInspectorTile other(QStringLiteral("o"), &log, &store);
    other.loadJson(saved);
    QCOMPARE(other.findChild<QComboBox *>()->currentData().toInt(), int(FrameInspectorTile::Filter::Problems));
}

void TestFrameInspector::pauseAndDetails()
{
    FrameLog log;
    ChannelStore store(100);
    StreamDecoder decoder;
    decoder.setFrameLog(&log);
    FrameInspectorTile tile(QStringLiteral("t"), &log, &store);
    QTableWidget *table = tableOf(tile);

    decoder.feed("a\n");
    tile.refresh();
    QCOMPARE(table->rowCount(), 1);

    QPushButton *pause = nullptr;
    for (QPushButton *button : tile.findChildren<QPushButton *>()) {
        if (button->isCheckable())
            pause = button;
    }
    QVERIFY(pause);
    pause->setChecked(true);
    decoder.feed("b\nc\n");
    tile.refresh();
    QCOMPARE(table->rowCount(), 1);  // 暂停：表不动
    pause->setChecked(false);        // 继续：补上
    QCOMPARE(table->rowCount(), 3);

    table->selectRow(2);
    const QString details = tile.findChild<QPlainTextEdit *>()->toPlainText();
    QVERIFY2(details.contains(QStringLiteral("63 0A")), qPrintable(details));  // "c\n" 的十六进制
    QVERIFY(details.contains(QStringLiteral("文字")));

    // 超过上限：只留最近的
    for (int i = 0; i < FrameInspectorTile::kMaxRows + 20; ++i)
        decoder.feed("x\n");
    tile.refresh();
    QCOMPARE(table->rowCount(), FrameInspectorTile::kMaxRows);
}

void TestFrameInspector::logLifetime()
{
    ChannelStore store(100);
    auto *log = new FrameLog;
    {
        FrameInspectorTile a(QStringLiteral("a"), log, &store);
        FrameInspectorTile b(QStringLiteral("b"), log, &store);
        QVERIFY(log->isActive());
    }
    QVERIFY(!log->isActive());  // 控件都关了：不再记

    // 程序退出时 FrameLog 可能先删：控件后析构不能崩
    auto *tile = new FrameInspectorTile(QStringLiteral("c"), log, &store);
    delete log;
    tile->refresh();
    delete tile;
}

void TestFrameInspector::hiddenTablesDeferAndCatchUp()
{
    FrameLog log;
    ChannelStore store(100);
    std::vector<std::unique_ptr<FrameInspectorTile>> tiles;
    for (int i = 0; i < 6; ++i) tiles.push_back(std::make_unique<FrameInspectorTile>(QString::number(i), &log, &store));
    auto append = [&](int count) {
        for (int i = 0; i < count; ++i) {
            FrameLog::Record record;
            record.source = QStringLiteral("JustFloat"); record.raw = QByteArray(256, 'x');
            record.values = QList<float>(64, 1.25f); log.add(record);
        }
    };
    append(200);
    QElapsedTimer gap; gap.start(); qint64 longest = 0; int beats = 0;
    QTimer heartbeat; heartbeat.setTimerType(Qt::PreciseTimer); heartbeat.setInterval(16);
    connect(&heartbeat, &QTimer::timeout, this, [&] { ++beats; longest = qMax(longest, gap.restart()); });
    heartbeat.start(); QTest::qWait(450); heartbeat.stop();
    int rows = 0; for (const auto &tile : tiles) rows += tableOf(*tile)->rowCount();
    qInfo() << "6个隐藏协议帧表：已构建行数" << rows << "界面心跳次数" << beats << "最大间隔(ms)" << longest;
    QCOMPARE(rows, 0);
    QVERIFY(log.isActive()); // 继续采集中心日志，隐藏表格不应丢掉数据。
    tiles.front()->resize(800, 400); tiles.front()->show();
    QVERIFY(QTest::qWaitForWindowExposed(tiles.front().get()));
    QCOMPARE(tableOf(*tiles.front())->rowCount(), 200);
    QVERIFY(tableOf(*tiles.front())->item(0, 4)->text().contains(QStringLiteral("共 64 路")));
    tableOf(*tiles.front())->selectRow(0);
    QVERIFY(tiles.front()->findChild<QPlainTextEdit *>()->toPlainText().contains(QStringLiteral("CH63 = 1.25")));
    tiles.front()->hide(); append(100); QTest::qWait(250);
    QCOMPARE(tableOf(*tiles.front())->rowCount(), 200);
    tiles.front()->show();
    QCOMPARE(tableOf(*tiles.front())->rowCount(), 300);
    for (size_t i = 1; i < tiles.size(); ++i) QCOMPARE(tableOf(*tiles[i])->rowCount(), 0);
}

QTEST_MAIN(TestFrameInspector)
#include "tst_frameinspector.moc"
