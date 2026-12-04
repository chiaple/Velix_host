#include <QTest>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "data/filestore.h"
#include "ui/videotile.h"

class ExposedVideoTile : public VideoTile
{
public:
    using VideoTile::VideoTile;
    using VideoTile::loadSettings;
    using VideoTile::saveSettings;
};

class TestVideoTile : public QObject
{
    Q_OBJECT
private slots:
    void scalesFrames();
    void recognisesTypesAndFiles();
    void keepsExtensionSettings();
    void playsFileAreaVideo();
};

void TestVideoTile::scalesFrames()
{
    QImage frame(200, 100, QImage::Format_RGB32);
    frame.fill(Qt::black);
    for (int y = 0; y < 100; ++y)
        frame.setPixel(0, y, qRgb(255, 0, 0));  // 最左一列红色

    // 适应：整幅放进去，留黑边
    QCOMPARE(VideoTile::scaleFrame(frame, {100, 100}, false, false).size(), QSize(100, 50));
    // 铺满：填满目标，多出来的裁掉
    QCOMPARE(VideoTile::scaleFrame(frame, {100, 100}, true, false).size(), QSize(100, 100));
    // 镜像：红色跑到最右边
    const QImage mirrored = VideoTile::scaleFrame(frame, {200, 100}, false, true);
    QVERIFY(qRed(mirrored.pixel(199, 50)) > 200);
    QVERIFY(qRed(mirrored.pixel(0, 50)) < 50);
    QVERIFY(VideoTile::scaleFrame(QImage(), {100, 100}, false, false).isNull());
}

void TestVideoTile::recognisesTypesAndFiles()
{
    QVERIFY(VideoTile::isLegacyType(QStringLiteral("custom:velix.video-player.player")));
    QVERIFY(VideoTile::isLegacyType(QStringLiteral("custom:video-player")));
    QVERIFY(!VideoTile::isLegacyType(QStringLiteral("video")));
    QVERIFY(VideoTile::isVideoFileName(QStringLiteral("run.MP4")));
    QVERIFY(VideoTile::isVideoFileName(QStringLiteral("a/b/c.mkv")));
    QVERIFY(!VideoTile::isVideoFileName(QStringLiteral("firmware.bin")));
}

// 网页版扩展存的设置(prefs、positions)原样读进来，再原样存回去；play 请求不存
void TestVideoTile::keepsExtensionSettings()
{
    ExposedVideoTile tile(QStringLiteral("视频"), nullptr);
    const QJsonObject positions{{"src:a.mp4", QJsonObject{{"t", 12.5}, {"at", 1000.0}}}};
    QJsonObject settings{
        {"prefs", QJsonObject{{"volume", 0.3}, {"muted", true}, {"loop", true}, {"playbackRate", 1.5},
                              {"cover", true}, {"mirror", true}, {"lockRatio", false},
                              {"lastUrl", "https://example.com/v.mp4"}}},
        {"positions", positions},
    };
    tile.loadSettings(settings);
    const QJsonObject saved = tile.saveSettings();
    const QJsonObject prefs = saved.value("prefs").toObject();
    QCOMPARE(prefs.value("volume").toDouble(), 0.3);
    QCOMPARE(prefs.value("muted").toBool(), true);
    QCOMPARE(prefs.value("loop").toBool(), true);
    QCOMPARE(prefs.value("playbackRate").toDouble(), 1.5);
    QCOMPARE(prefs.value("cover").toBool(), true);
    QCOMPARE(prefs.value("mirror").toBool(), true);
    QCOMPARE(prefs.value("lockRatio").toBool(), false);
    QCOMPARE(prefs.value("lastUrl").toString(), QStringLiteral("https://example.com/v.mp4"));
    QCOMPARE(saved.value("positions").toObject(), positions);

    // 不支持的倍速退回 1×
    tile.loadSettings({{"prefs", QJsonObject{{"playbackRate", 7.0}}}});
    QCOMPARE(tile.saveSettings().value("prefs").toObject().value("playbackRate").toDouble(), 1.0);

    // 播放请求：文件区里没有 → 不播放，也不存进设置
    tile.loadSettings({{"play", QJsonObject{{"file", "不存在的视频"}}}});
    QVERIFY(!tile.hasSource());
    QVERIFY(!tile.saveSettings().contains("play"));
}

// 真的放一段：用 ffmpeg 生成 64×48 的小视频放进文件区，按 play 请求播放，画面要到界面上
void TestVideoTile::playsFileAreaVideo()
{
#ifndef VELIX_HAS_MULTIMEDIA
    QSKIP("没有 Qt Multimedia");
#else
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty())
        QSKIP("没有 ffmpeg，生成不了测试视频");
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("clip.mp4"));
    QProcess process;
    process.start(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "testsrc=size=64x48:rate=30:duration=1",
                           "-pix_fmt", "yuv420p", path});
    QVERIFY(process.waitForFinished(30000));
    QCOMPARE(process.exitCode(), 0);

    FileStore files;
    FileEntry entry;
    entry.id = QStringLiteral("f1");
    entry.name = QStringLiteral("测试录像");
    entry.path = path;
    files.add(entry);

    ExposedVideoTile tile(QStringLiteral("视频"), &files);
    tile.resize(320, 240);
    tile.show();
    QSignalSpy ratio(&tile, &Tile::aspectRatioRequested);
    tile.loadSettings({{"play", QJsonObject{{"file", "测试录像"}}}});
    QVERIFY(tile.hasSource());
    QCOMPARE(tile.title(), QStringLiteral("测试录像"));
    QTRY_VERIFY_WITH_TIMEOUT(!tile.currentFrame().isNull(), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(ratio.count(), 1, 5000);
    QCOMPARE(ratio.first().first().toDouble(), 64.0 / 48.0);
    QCOMPARE(tile.aspectLock(), 64.0 / 48.0);

    // 打开布局：控件先读设置、文件区后读进来，也要接着放上次的视频
    FileStore later;
    ExposedVideoTile restored(QStringLiteral("视频"), &later);
    restored.loadSettings({{"prefs", QJsonObject{{"lastFileId", "f1"}}}});
    QVERIFY(!restored.hasSource());
    later.add(entry);
    QVERIFY(restored.hasSource());
    QCOMPARE(restored.title(), QStringLiteral("测试录像"));
#endif
}

QTEST_MAIN(TestVideoTile)
#include "tst_videotile.moc"
