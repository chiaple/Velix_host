// 「协议帧」控件：列出记录、过滤、暂停、点一行看详细，控件在时解码器才记
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTest>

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

QTEST_MAIN(TestFrameInspector)
#include "tst_frameinspector.moc"
