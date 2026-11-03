#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>
#include <QUndoStack>

#include "ui/buttontile.h"
#include "ui/tilecanvas.h"

class TestLayoutLock : public QObject
{
    Q_OBJECT
private slots:
    void lockedButtonStillSends();
    void closeUndoKeepsStateAndLifetime();
    void resizeCanBeUndone();
};

void TestLayoutLock::lockedButtonStillSends()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *tile = new ButtonTile("test");
    tile->loadJson(QJsonObject{{"settings", QJsonObject{{"command", "PING"}, {"lineEnding", "\n"}}}});
    canvas.addTile(tile, QRect(0, 0, 100, 40));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    auto *button = tile->findChild<QPushButton *>("commandButton");
    QVERIFY(button);
    QSignalSpy sent(tile, &Tile::commandRequested);
    QSignalSpy dragged(tile, &Tile::handleDragStarted);
    canvas.setLayoutLocked(true);
    const QRect original = tile->gridRect();
    QVERIFY(tile->isLayoutLocked());
    QTest::mouseClick(button, Qt::LeftButton);
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("PING\n"));

    const QPoint start = button->rect().center();
    QTest::mousePress(button, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(button, start + QPoint(50, 20), 30);
    QTest::mouseRelease(button, Qt::LeftButton, Qt::NoModifier, start + QPoint(50, 20));
    QCOMPARE(dragged.size(), 0);
    QCOMPARE(tile->gridRect(), original);
    QVERIFY(!tile->resizeGrip()->isVisible());
    auto *close = tile->findChild<QToolButton *>("closeButton");
    QVERIFY(close);
    QVERIFY(!close->isVisible());
    QSignalSpy closed(tile, &Tile::closeRequested);
    close->click();
    QCOMPARE(closed.size(), 0);

    canvas.setLayoutLocked(false);
    const int sentBeforeDrag = sent.size();
    QTest::mousePress(button, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(button, start + QPoint(80, 40), 30);
    QTest::mouseRelease(button, Qt::LeftButton, Qt::NoModifier, start + QPoint(80, 40));
    QCOMPARE(dragged.size(), 1);
    QCOMPARE(sent.size(), sentBeforeDrag); // 解锁后拖动不会误发命令
    QVERIFY(tile->gridRect() != original);
    const QRect moved = tile->gridRect();
    canvas.undoStack()->undo();
    QCOMPARE(tile->gridRect(), original);
    canvas.undoStack()->redo();
    QCOMPARE(tile->gridRect(), moved);

    canvas.setLayoutLocked(true);
    auto *later = new ButtonTile("new");
    canvas.addTile(later);
    QVERIFY(later->isLayoutLocked());
}

void TestLayoutLock::closeUndoKeepsStateAndLifetime()
{
    TileCanvas canvas;
    canvas.undoStack()->setUndoLimit(2);
    auto *tile = new ButtonTile("saved");
    tile->loadJson(QJsonObject{{"title", "saved"}, {"settings", QJsonObject{{"command", "PING"}}}});
    const auto settings = tile->toJson().value("settings");
    QPointer<Tile> retained(tile);
    canvas.addTile(tile, QRect(0, 0, 80, 30), true);
    canvas.addTile(new ButtonTile("other"), QRect(90, 0, 80, 30), true);
    canvas.closeTile(tile); // 淘汰最早的添加命令，但关闭命令仍需要保留同一个控件
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(retained);
    QVERIFY(!canvas.tiles().contains(tile));
    canvas.undoStack()->undo();
    QVERIFY(canvas.tiles().contains(tile));
    QCOMPARE(tile->title(), QString("saved"));
    QCOMPARE(tile->toJson().value("settings"), settings);
    canvas.undoStack()->redo();
    QVERIFY(!canvas.tiles().contains(tile));
    canvas.undoStack()->clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(retained.isNull());
}

void TestLayoutLock::resizeCanBeUndone()
{
    TileCanvas canvas;
    canvas.resize(800, 400);
    auto *tile = new ButtonTile("resize");
    canvas.addTile(tile, QRect(0, 0, 80, 30));
    canvas.show();
    QVERIFY(QTest::qWaitForWindowExposed(&canvas));
    QTest::mouseMove(tile, tile->rect().bottomRight() - QPoint(10, 10));
    QWidget *grip = tile->resizeGrip();
    const QRect before = tile->gridRect();
    const QPoint origin = grip->rect().center();
    QTest::mousePress(grip, Qt::LeftButton, Qt::NoModifier, origin);
    QTest::mouseMove(grip, origin + QPoint(60, 35), 30);
    QTest::mouseRelease(grip, Qt::LeftButton, Qt::NoModifier, origin + QPoint(60, 35));
    const QRect after = tile->gridRect();
    QVERIFY(before != after);
    canvas.undoStack()->undo();
    QCOMPARE(tile->gridRect(), before);
    canvas.undoStack()->redo();
    QCOMPARE(tile->gridRect(), after);
}

QTEST_MAIN(TestLayoutLock)
#include "tst_layoutlock.moc"
