#include <QTest>
#include <QMenu>
#include <QAction>
#include "ui/imagetile.h"
#include "ui/contourtile.h"
#include "analysis/imagecontour.h"
#include <QPainter>
#include <cmath>
#include <QGridLayout>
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
    void extractsContours();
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
    ContourTile contour("contour");
    int images = 0;
    int frames = 0;
    connect(&source, &DataSource::bytesReceived, &decoder, [&decoder](const QByteArray &bytes) { decoder.feed(bytes); });
    connect(&decoder, &StreamDecoder::imageReceived, &tile, [&](const ImageFrame &image) {
        ++images;
        tile.receiveImage(image.id, image.toImage());
        contour.receiveImage(image.id, image.toImage());
    });
    connect(&decoder, &StreamDecoder::framesDecoded, &tile, [&] { ++frames; });
    source.open();
    QTRY_VERIFY(images >= 3 && frames > 0);
    QCOMPARE(tile.currentImage().size(), QSize(160, 120));
    QVERIFY(!contour.points().isEmpty());
    source.close();
    tile.resize(480, 320);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    if (!qEnvironmentVariable("VELIX_IMAGE_PREVIEW").isEmpty()) {
        QWidget page;
        auto *layout = new QGridLayout(&page);
        auto *xy = new ContourTile("XY", &page);
        auto *picture = new ImageTile("Image", &page);
        auto *curves = new ContourTile("X / Y", &page);
        curves->loadJson({{"settings", QJsonObject{{"view", "signals"}}}});
        const QImage frame = tile.currentImage();
        xy->receiveImage(0, frame);
        picture->receiveImage(0, frame);
        curves->receiveImage(0, frame);
        layout->addWidget(xy, 0, 0);
        layout->addWidget(picture, 0, 1);
        layout->addWidget(curves, 1, 0, 1, 2);
        page.resize(1000, 720);
        page.show();
        QVERIFY(QTest::qWaitForWindowExposed(&page));
        QVERIFY(page.grab().save(qEnvironmentVariable("VELIX_IMAGE_PREVIEW")));
    }
}

void TestImageTile::extractsContours()
{
    QVERIFY(ImageContour::extract({}).isEmpty());
    QImage image(100, 80, QImage::Format_RGB32);
    image.fill(Qt::white);
    QVERIFY(ImageContour::extract(image).isEmpty());
    {
        QPainter p(&image);
        p.fillRect(QRect(10, 20, 40, 40), Qt::black);
        p.fillRect(QRect(70, 10, 3, 3), Qt::black); // 小噪点不应被选中
        p.fillRect(QRect(20, 30, 10, 10), Qt::white); // 孔洞不能替代外轮廓
    }
    const auto points = ImageContour::extract(image, 128, true, 256);
    QCOMPARE(points.size(), 257);
    QCOMPARE(points.first(), points.last());
    double xmin = 1e9, xmax = -1e9, ymin = 1e9, ymax = -1e9;
    for (const auto &point : points) {
        QVERIFY(std::isfinite(point.x()) && std::isfinite(point.y()));
        xmin = qMin(xmin, point.x()); xmax = qMax(xmax, point.x());
        ymin = qMin(ymin, point.y()); ymax = qMax(ymax, point.y());
    }
    QVERIFY(std::abs(xmin + 40) < 1 && std::abs(xmax) < 1);
    QVERIFY(std::abs(ymin + 20) < 1 && std::abs(ymax - 20) < 1);
    QImage inverse = image; inverse.invertPixels();
    QCOMPARE(ImageContour::extract(inverse, 128, false, 256), points);
    ContourTile tile("轮廓");
    tile.loadJson({{"settings", QJsonObject{{"imageId", 3}, {"view", "signals"}, {"samples", 256}}}});
    tile.receiveImage(0, image);
    QVERIFY(tile.points().isEmpty());
    tile.receiveImage(3, image);
    QCOMPARE(tile.points(), points);
    ContourTile restored("restored");
    restored.loadJson(tile.toJson());
    QCOMPARE(restored.toJson().value("settings"), tile.toJson().value("settings"));
    // 新帧为空白时清除旧曲线，不能残留上一次的目标。
    image.fill(Qt::white);
    tile.receiveImage(3, image);
    QVERIFY(tile.points().isEmpty());
}

QTEST_MAIN(TestImageTile)
#include "tst_imagetile.moc"
