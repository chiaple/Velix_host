#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>

#include "ui/buttontile.h"
#include "ui/tilecanvas.h"

class TestLayoutLock : public QObject
{
    Q_OBJECT
private slots:
    void lockedButtonStillSends();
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

    canvas.setLayoutLocked(true);
    auto *later = new ButtonTile("new");
    canvas.addTile(later);
    QVERIFY(later->isLayoutLocked());
}

QTEST_MAIN(TestLayoutLock)
#include "tst_layoutlock.moc"
