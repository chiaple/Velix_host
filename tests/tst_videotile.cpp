#include <QTest>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QLabel>
#include <QSlider>
#ifdef VELIX_HAS_MULTIMEDIA
#include <QMediaPlayer>
#endif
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
    void glassFadesTowardsMiddle();
    void frostBlursStrongly();  // 选择视频时的毛玻璃：细节(字幕、水印)看不出来，颜色不发灰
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

// 毛玻璃：贴边的地方不透明，往画面中间越来越透明，到总高度处完全透明
void TestVideoTile::frostBlursStrongly()
{
    // 左黑右白，中间一行细细的白字(模拟水印)
    QImage frame(1280, 720, QImage::Format_RGB32);
    frame.fill(Qt::black);
    for (int y = 0; y < 720; ++y)
        for (int x = 640; x < 1280; ++x)
            frame.setPixel(x, y, qRgb(255, 255, 255));
    for (int x = 40; x < 400; x += 6)
        for (int y = 650; y < 680; ++y)
            frame.setPixel(x, y, qRgb(255, 255, 255));
    const QImage frost = VideoTile::frostImage(frame);
    QCOMPARE(frost.width(), 160);
    QCOMPARE(frost.height(), 90);
    // 相邻像素差得很少：放大后是平滑的过渡，没有块
    int maxStep = 0;
    for (int y = 0; y < frost.height(); ++y)
        for (int x = 1; x < frost.width(); ++x)
            maxStep = qMax(maxStep, qAbs(qGray(frost.pixel(x, y)) - qGray(frost.pixel(x - 1, y))));
    QVERIFY2(maxStep <= 16, qPrintable(QString::number(maxStep)));
    // 黑白交界处糊成一大片过渡：交界两边各 1/20 宽的地方还是灰的
    QVERIFY(qGray(frost.pixel(72, 45)) > 25);
    QVERIFY(qGray(frost.pixel(88, 45)) < 230);
    // 水印那一片几乎是平的
    int lo = 255, hi = 0;
    for (int x = 8; x < 48; ++x) {
        lo = qMin(lo, qGray(frost.pixel(x, 83)));
        hi = qMax(hi, qGray(frost.pixel(x, 83)));
    }
    QVERIFY2(hi - lo <= 6, qPrintable(QStringLiteral("%1 %2").arg(lo).arg(hi)));

    // 饱和度提高：偏红的画面模糊后更红，不发灰
    QImage red(320, 180, QImage::Format_RGB32);
    red.fill(qRgb(180, 100, 100));
    const QRgb c = VideoTile::frostImage(red).pixel(80, 45);
    QVERIFY(qRed(c) > 185 && qGreen(c) < 100);
    QVERIFY(VideoTile::frostImage(QImage()).isNull());
}

void TestVideoTile::glassFadesTowardsMiddle()
{
    QImage strip(80, 64, QImage::Format_RGB32);
    strip.fill(Qt::red);
    const QImage top = VideoTile::glassStrip(strip, 64, 0, true, 1.0);
    QCOMPARE(top.size(), strip.size());
    QVERIFY(qAlpha(top.pixel(40, 0)) > 240);
    QVERIFY(qAlpha(top.pixel(40, 54)) < qAlpha(top.pixel(40, 8)));
    QVERIFY(qAlpha(top.pixel(40, 63)) < 16);
    const QImage bottom = VideoTile::glassStrip(strip, 64, 0, false, 1.0);
    QVERIFY(qAlpha(bottom.pixel(40, 63)) > 240);
    QVERIFY(qAlpha(bottom.pixel(40, 0)) < 16);
    // 画面上下留了黑边(skip)：画面最上一行离画面区的边已经有一段距离，不再完全不透明
    const QImage letterboxed = VideoTile::glassStrip(strip.copy(0, 0, 80, 14), 64, 50, true, 1.0);
    QVERIFY(qAlpha(letterboxed.pixel(40, 0)) < qAlpha(top.pixel(40, 0)));
    QVERIFY(VideoTile::glassStrip(QImage(), 64, 0, true, 1.0).isNull());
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
    // 名称默认鼠标移上来才显示：鼠标不在控件上时藏着，也按不到(不能按住看不见的名称拖动)
    QLabel *name = nullptr;
    for (QLabel *label : tile.findChildren<QLabel *>())
        if (label->property("role").toString() == QLatin1String("tileTitle"))
            name = label;
    QVERIFY(name);
    QCOMPARE(tile.titleMode(), Tile::ChromeMode::Hover);
    QVERIFY(!name->isVisible());
    QVERIFY(!tile.isInHeader(name->geometry().center()));
    QTRY_VERIFY_WITH_TIMEOUT(!tile.currentFrame().isNull(), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(ratio.count(), 1, 5000);
    QCOMPARE(ratio.first().first().toDouble(), 64.0 / 48.0);
    QCOMPARE(tile.aspectLock(), 64.0 / 48.0);

    // 点进度条 3/4 处松开：播放器跳过去，进度条停在松手的地方，不往回跳
    auto *player = tile.findChild<QMediaPlayer *>();
    auto *seek = tile.findChild<QSlider *>(QStringLiteral("videoSeek"));
    QVERIFY(player && seek);
    QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);  // 请求播放会自动开始
    player->pause();
    seek->resize(400, 20);
    const QPoint at(seek->width() * 3 / 4, seek->height() / 2);
    QTest::mousePress(seek, Qt::LeftButton, {}, at);
    QTest::mouseRelease(seek, Qt::LeftButton, {}, at);
    const int released = seek->value();
    QVERIFY(qAbs(released - 750) < 60);
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(player->position() - player->duration() * released / 1000) < 150, 5000);
    QTest::qWait(300);
    QVERIFY2(qAbs(seek->value() - released) < 60, qPrintable(QStringLiteral("%1 → %2，播放器 %3 / %4")
        .arg(released).arg(seek->value()).arg(player->position()).arg(player->duration())));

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
