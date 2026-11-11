// 摇杆控件：位置换成值(死区、量程)、拖动时按间隔发、松手回中发中间值、保存再读回
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include "ui/joysticktile.h"

class TestJoystick : public QObject
{
    Q_OBJECT
private slots:
    void valueMapping();
    void dragSendsAndReturnsToCenter();
    void saveAndLoad();
};

void TestJoystick::valueMapping()
{
    const JoystickTile::Axis axis{-100.0, 100.0};
    QCOMPARE(JoystickTile::valueOf(0.0, 0.1, axis), 0.0);
    QCOMPARE(JoystickTile::valueOf(0.05, 0.1, axis), 0.0);   // 死区里
    QCOMPARE(JoystickTile::valueOf(1.0, 0.1, axis), 100.0);
    QCOMPARE(JoystickTile::valueOf(-1.0, 0.1, axis), -100.0);
    QCOMPARE(JoystickTile::valueOf(0.55, 0.1, axis), 50.0);  // 死区外从 0 重新铺：(0.55 - 0.1) / 0.9 = 0.5
    QCOMPARE(JoystickTile::valueOf(2.0, 0.0, axis), 100.0);  // 超出的截住
    // 不对称的量程：中间是 1500
    QCOMPARE(JoystickTile::valueOf(0.0, 0.0, {1000.0, 2000.0}), 1500.0);
    QCOMPARE(JoystickTile::valueOf(-1.0, 0.0, {1000.0, 2000.0}), 1000.0);
    // 反过来的量程(最小值比最大值大)：往右推变小
    QCOMPARE(JoystickTile::valueOf(1.0, 0.0, {100.0, -100.0}), -100.0);
}

void TestJoystick::dragSendsAndReturnsToCenter()
{
    JoystickTile tile(QStringLiteral("t"));
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "JOY ${x} ${y}"}, {"lineEnding", "\n"},
                                                       {"deadZone", 0.0}, {"intervalMs", 30}}}});
    tile.resize(240, 240);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *pad = tile.findChild<JoystickPad *>();
    QVERIFY(pad);
    QSignalSpy sent(&tile, &Tile::commandRequested);

    const QPoint center(pad->width() / 2, pad->height() / 2);
    const int half = (std::min(pad->width(), pad->height()) - 4) / 2;
    QTest::mousePress(pad, Qt::LeftButton, Qt::NoModifier, center);
    QTest::mouseMove(pad, center + QPoint(half, -half));  // 推到右上角
    QTRY_VERIFY(!sent.isEmpty());
    QCOMPARE(sent.last().at(0).toByteArray(), QByteArray("JOY 100 100\n"));
    const qsizetype before = sent.size();
    QTest::qWait(100);
    QCOMPARE(sent.size(), before);  // 停住不动：值没变不重复发

    QTest::mouseRelease(pad, Qt::LeftButton, Qt::NoModifier, center + QPoint(half, -half));
    QCOMPARE(sent.last().at(0).toByteArray(), QByteArray("JOY 0 0\n"));  // 松手回中
    QCOMPARE(pad->position(), QPointF());
}

void TestJoystick::saveAndLoad()
{
    JoystickTile tile(QStringLiteral("t"));
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"command", "S ${x},${y}"}, {"xMin", 1000}, {"xMax", 2000},
                                                       {"decimals", 1}, {"returnToCenter", false}}}});
    QCOMPARE(tile.payloadText(), QStringLiteral("S 1500.0,0.0"));
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("xMin").toDouble(), 1000.0);
    QCOMPARE(saved.value("returnToCenter").toBool(), false);
    QCOMPARE(saved.value("decimals").toInt(), 1);
    // 什么都没存过(刚添加的)：默认命令和量程
    JoystickTile fresh(QStringLiteral("f"));
    fresh.loadJson(QJsonObject());
    QCOMPARE(fresh.payloadText(), QStringLiteral("JOY 0 0"));
}

QTEST_MAIN(TestJoystick)
#include "tst_joystick.moc"
