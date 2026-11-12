#include <QTest>
#include <QMenu>
#include <QAction>
#include "ui/imagetile.h"
#include "comm/simulatedsource.h"
#include "comm/streamdecoder.h"

class ExposedImageTile : public ImageTile
{
public:
    using ImageTile::ImageTile;
    using ImageTile::fillContextMenu;
};

class TestImageTile : public QObject
{
    Q_OBJECT
private slots:
    void routesAndRestores();
    void mixedDemo();
};

void TestImageTile::routesAndRestores()
{
    ExposedImageTile tile("camera");
    tile.loadJson({{"settings", QJsonObject{{"imageId", 7}, {"fit", 1}, {"gray", true}}}});
    QImage image(80, 60, QImage::Format_RGB32);
    image.fill(Qt::red);
    tile.receiveImage(0, image);
    QVERIFY(tile.currentImage().isNull());
    tile.receiveImage(7, image);
    QVERIFY(!tile.currentImage().isNull());
    QCOMPARE(tile.currentImage().format(), QImage::Format_Grayscale8);
    const QImage previous = tile.currentImage();
    tile.receiveImage(7, {});
    QCOMPARE(tile.currentImage(), previous);
    QMenu menu;
    tile.fillContextMenu(&menu);
    menu.actions().first()->setChecked(true);
    image.fill(Qt::blue);
    tile.receiveImage(7, image);
    QCOMPARE(tile.currentImage(), previous);
    menu.actions().first()->setChecked(false);
    tile.receiveImage(7, image);
    QVERIFY(tile.currentImage() != previous);
    ImageTile restored("restored");
    restored.loadJson(tile.toJson());
    QCOMPARE(restored.toJson().value("settings"), tile.toJson().value("settings"));
    restored.receiveImage(7, image);
    QVERIFY(!restored.currentImage().isNull());
    tile.resize(480, 320);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    QVERIFY(!tile.grab().isNull());
    if (!qEnvironmentVariable("VELIX_IMAGE_PREVIEW").isEmpty())
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_IMAGE_PREVIEW")));
}

void TestImageTile::mixedDemo()
{
    SimulatedSource source;
    source.setImageEnabled(true);
    StreamDecoder decoder;
    ImageTile tile("demo");
    int images = 0;
    int frames = 0;
    connect(&source, &DataSource::bytesReceived, &decoder, [&decoder](const QByteArray &bytes) { decoder.feed(bytes); });
    connect(&decoder, &StreamDecoder::imageReceived, &tile, [&](const ImageFrame &image) {
        ++images;
        tile.receiveImage(image.id, image.toImage());
    });
    connect(&decoder, &StreamDecoder::framesDecoded, &tile, [&] { ++frames; });
    source.open();
    QTRY_VERIFY(images >= 3 && frames > 0);
    QCOMPARE(tile.currentImage().size(), QSize(160, 120));
    source.close();
    tile.resize(480, 320);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    if (!qEnvironmentVariable("VELIX_IMAGE_PREVIEW").isEmpty())
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_IMAGE_PREVIEW")));
}

QTEST_MAIN(TestImageTile)
#include "tst_imagetile.moc"
