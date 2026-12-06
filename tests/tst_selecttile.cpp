// 模式选择控件：选一项发它的命令、跟着通道显示、滚轮不换项、保存再读回
#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QWheelEvent>

#include "data/channelstore.h"
#include "ui/selecttile.h"

class TestSelectTile : public QObject
{
    Q_OBJECT
private slots:
    void sendsCommandOfChosenOption();
    void followsFeedbackChannel();
    void wheelDoesNotChange();
    void saveAndLoad();
    void operateByTextOrIndex();
};

static QJsonObject settings(int feedbackChannel = -1)
{
    return QJsonObject{
        {"text", "控制模式"},
        {"options", QJsonArray{QJsonObject{{"value", 0}, {"text", "停机"}, {"command", "MODE 0"}},
                               QJsonObject{{"value", 1}, {"text", "速度环"}, {"command", "MODE 1"}},
                               QJsonObject{{"value", 5}, {"text", "只看不发"}, {"command", ""}}}},
        {"lineEnding", "\n"},
        {"feedbackChannel", feedbackChannel},
    };
}

static QComboBox *boxOf(SelectTile &tile)
{
    return tile.findChild<QComboBox *>(QStringLiteral("selectBox"));
}

// 模拟用户在下拉列表里点了第 index 项(QComboBox 这时先换当前项，再发 activated)
static void choose(QComboBox *box, int index)
{
    box->setCurrentIndex(index);
    emit box->activated(index);
}

void TestSelectTile::sendsCommandOfChosenOption()
{
    ChannelStore store(100);
    SelectTile tile(QStringLiteral("t"), &store);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    QComboBox *box = boxOf(tile);
    QVERIFY(box);
    QCOMPARE(box->count(), 3);
    QCOMPARE(box->currentIndex(), -1);  // 还没选过：不替用户选第一项

    QSignalSpy sent(&tile, &Tile::commandRequested);
    choose(box, 1);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("MODE 1\n"));
    QCOMPARE(box->currentIndex(), 1);

    choose(box, 2);  // 没有命令的一项：只切换不发
    QCOMPARE(sent.size(), 1);
    QCOMPARE(box->currentIndex(), 2);
}

void TestSelectTile::followsFeedbackChannel()
{
    ChannelStore store(100);
    store.appendFrames({{0.0f}});
    SelectTile tile(QStringLiteral("t"), &store);
    tile.loadJson(QJsonObject{{"settings", settings(0)}});
    tile.setVisible(true);
    QComboBox *box = boxOf(tile);
    QCOMPARE(box->currentIndex(), 0);  // 设备说现在是 0：停机

    // 选「速度环」：只发命令，显示的还是设备回报的「停机」
    QSignalSpy sent(&tile, &Tile::commandRequested);
    choose(box, 1);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(box->currentIndex(), 0);

    // 设备回报 1(传过来是 0.9999)：变成「速度环」
    store.appendFrames({{0.9999f}});
    QTRY_COMPARE(box->currentIndex(), 1);
    // 表里没有的数值：哪一项都不选
    store.appendFrames({{3.0f}});
    QTRY_COMPARE(box->currentIndex(), -1);
    QCOMPARE(sent.size(), 1);  // 跟着通道变不发命令
}

void TestSelectTile::wheelDoesNotChange()
{
    ChannelStore store(100);
    SelectTile tile(QStringLiteral("t"), &store);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    QComboBox *box = boxOf(tile);
    choose(box, 0);
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QWheelEvent wheel(QPointF(5, 5), box->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, -120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(box, &wheel);
    QCOMPARE(box->currentIndex(), 0);
    QCOMPARE(sent.size(), 0);
}

void TestSelectTile::saveAndLoad()
{
    ChannelStore store(100);
    SelectTile tile(QStringLiteral("t"), &store);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    choose(boxOf(tile), 1);
    const QJsonObject saved = tile.toJson();

    SelectTile other(QStringLiteral("o"), &store);
    QSignalSpy sent(&other, &Tile::commandRequested);
    other.loadJson(saved);
    QComboBox *box = boxOf(other);
    QCOMPARE(box->count(), 3);
    QCOMPARE(box->itemText(1), QStringLiteral("速度环"));
    QCOMPARE(box->currentIndex(), 1);  // 重启后还显示上次选的
    QCOMPARE(sent.size(), 0);          // 但不重新发命令
    choose(box, 0);
    QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray("MODE 0\n"));

    // 什么都没存过(刚添加的控件)：没有选项，不崩
    SelectTile empty(QStringLiteral("e"), &store);
    empty.loadJson(QJsonObject());
    QCOMPARE(boxOf(empty)->count(), 0);
}

void TestSelectTile::operateByTextOrIndex()
{
    ChannelStore store;
    SelectTile tile(QStringLiteral("t"), &store);
    tile.loadJson(QJsonObject{{"settings", settings()}});
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QString error;
    QVERIFY(tile.operate(QJsonValue(QStringLiteral("速度环")), &error));
    QVERIFY(tile.operate(QJsonValue(0), &error));
    QCOMPARE(sent.size(), 2);
    QVERIFY(sent.at(0).at(0).toByteArray().startsWith("MODE 1"));
    QVERIFY(sent.at(1).at(0).toByteArray().startsWith("MODE 0"));
    QVERIFY(!tile.operate(QJsonValue(QStringLiteral("没有这项")), &error));
    QVERIFY(error.contains(QStringLiteral("速度环")));
    QCOMPARE(sent.size(), 2);
}

QTEST_MAIN(TestSelectTile)
#include "tst_selecttile.moc"
