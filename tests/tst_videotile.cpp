#include <QTest>
#include <QStringConverter>
#include <QMenu>
#include <QFileDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QMimeData>
#include <QDropEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QLabel>
#include <QLineEdit>
#include <QTcpServer>
#include <QTcpSocket>
#include <QListWidget>
#include <QSlider>
#include <QToolButton>
#ifdef VELIX_HAS_MULTIMEDIA
#include <QMediaMetaData>
#include <QMediaPlayer>
#endif
#include <QStandardPaths>
#include <QTemporaryDir>

#include "comm/smbremote.h"
#include "ui/localmediaserver.h"
#include "data/filestore.h"
#include "ui/videotile.h"

class ExposedVideoTile : public VideoTile
{
public:
    using VideoTile::VideoTile;
    using VideoTile::loadSettings;
    using VideoTile::fillContextMenu;
    using VideoTile::saveSettings;
};

class TestVideoTile : public QObject
{
    Q_OBJECT
private slots:
    void subtitleTiming();
    void subtitleEncodings();
    void switchesSubtitles();
    void scalesFrames();
    void glassFadesTowardsMiddle();
    void pickerGlassSurroundsColumn();
    void recognisesTypesAndFiles();
    void keepsExtensionSettings();
    void playsFileAreaVideo();
    void showsLoadingWhileOpening();
};

void TestVideoTile::subtitleTiming()
{
    QTemporaryDir dir;
    QFile file(dir.filePath("demo.vtt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("WEBVTT\r\n\r\ncue-2\r\n00:01.500 --> 00:02.000 align:center\r\n<b>字幕</b>\r\n\r\n"
               "00:00:00.100 --> 00:00:02.500\r\nHello &amp; hi\r\nline 2\r\n");
    file.close();
    VideoSubtitles track;
    QVERIFY(track.load(file.fileName()));
    QCOMPARE(track.textAt(99), QString());
    QCOMPARE(track.textAt(1500), QStringLiteral("Hello & hi\nline 2\n字幕"));
    QCOMPARE(track.textAt(2000), QStringLiteral("Hello & hi\nline 2"));
    QCOMPARE(track.textAt(2500), QString());
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("invalid");
    file.close();
    QVERIFY(!track.load(file.fileName()));
    QCOMPARE(track.textAt(100), QStringLiteral("Hello & hi\nline 2"));
}

void TestVideoTile::subtitleEncodings()
{
    VideoSubtitles track;
    const QString name = QStringLiteral("demo.srt");
    const QString text = QStringLiteral("1\r\n00:00:01,000-->00:00:02,000\r\n字幕\r\nTest\r\n");
    QStringEncoder encoder(QStringEncoder::Utf16LE, QStringConverter::Flag::WriteBom);
    const QByteArray utf16 = encoder(text);
    QVERIFY(track.loadData(utf16, name));
    QCOMPARE(track.textAt(1500), QStringLiteral("字幕\nTest"));
    QVERIFY(!track.loadData({}, name));
    const auto empty = track.errorString();
    QVERIFY(!empty.isEmpty());
    QVERIFY(!track.loadData(QByteArray(VideoSubtitles::maxBytes + 1, 'x'), name));
    QVERIFY(track.errorString() != empty);
    QVERIFY(!track.loadData("not a subtitle", name));
    QVERIFY(!track.errorString().isEmpty());
    QCOMPARE(track.textAt(1500), QStringLiteral("字幕\nTest"));
    QVERIFY(track.loadData(text.toUtf8(), name));
    QVERIFY(track.errorString().isEmpty());
}

void TestVideoTile::switchesSubtitles()
{
#ifndef VELIX_HAS_MULTIMEDIA
    QSKIP("没有 Qt Multimedia");
#else
    const auto ffmpeg = QStandardPaths::findExecutable("ffmpeg");
    if (ffmpeg.isEmpty())
        QSKIP("没有 ffmpeg");
    QTemporaryDir dir;
    QFile embedded(dir.filePath("track.srt"));
    QVERIFY(embedded.open(QIODevice::WriteOnly));
    embedded.write("1\n00:00:01,000 --> 00:00:04,000\nEmbedded\n");
    embedded.close();
    const auto movie = dir.filePath("clip.test.mkv");
    QProcess process;
    process.start(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "color=black:size=160x90:duration=5",
                           "-f", "lavfi", "-i", "anullsrc=d=5", "-i", embedded.fileName(),
                           "-map", "0:v", "-map", "1:a", "-map", "2:s", "-map", "2:s", "-c:s", "srt",
                           "-metadata:s:s:1", "language=eng", "-metadata:s:s:1", "title=SDH", movie});
    QVERIFY(process.waitForFinished(30000));
    QCOMPARE(process.exitCode(), 0);
    QFile sidecar(dir.filePath("clip.test.srt"));
    QVERIFY(sidecar.open(QIODevice::WriteOnly));
    sidecar.write("1\n00:00:00,000 --> 00:00:02,000\n第一行\n\n2\n00:00:02,000 --> 00:00:04,500\n第二行\n");
    sidecar.close();

    FileStore files;
    FileEntry entry;
    entry.id = "sub1";
    entry.name = "subtitles";
    entry.path = movie;
    files.add(entry);
    ExposedVideoTile tile("video", &files);
    tile.resize(480, 300);
    tile.show();
    QVERIFY(tile.playFile(entry.id));
    auto *player = tile.findChild<QMediaPlayer *>();
    auto *label = tile.findChild<QLabel *>("videoSubtitle");
    QVERIFY(player && label);
    QTRY_COMPARE(player->playbackState(), QMediaPlayer::PlayingState);
    QTRY_COMPARE(player->subtitleTracks().size(), 2);
    player->pause();
    player->setPosition(2300);
    QTRY_COMPARE(label->text(), QStringLiteral("第二行"));
    QVERIFY(label->isVisible() && label->height() >= label->fontMetrics().height());
    QMenu menu;
    tile.fillContextMenu(&menu);
    auto *subs = menu.findChild<QMenu *>("videoSubtitleMenu");
    QVERIFY(subs);
    const auto actions = subs->actions();
    QVERIFY(actions.size() >= 6);
    QVERIFY(actions.at(2)->text().contains("SDH"));
    QVERIFY(actions.at(3)->isChecked());
    auto *timing = subs->findChild<QAction *>("videoSubtitleTiming");
    QVERIFY(timing);
    timing->trigger();
    auto *dialogTiming = tile.findChild<QDialog *>("videoTimingDialog");
    QVERIFY(dialogTiming && !dialogTiming->isModal());
    auto *offset = dialogTiming->findChild<QDoubleSpinBox *>("subtitleOffsetSeconds");
    QVERIFY(offset);
    const auto position = player->position();
    offset->setValue(0.5);
    QCOMPARE(label->text(), QStringLiteral("第一行"));
    QCOMPARE(player->position(), position);
    offset->setValue(-2.5);
    QVERIFY(!label->isVisible());
    auto *buttons = dialogTiming->findChild<QDialogButtonBox *>();
    QVERIFY(buttons);
    for (auto *button : buttons->buttons())
        if (buttons->buttonRole(button) == QDialogButtonBox::ResetRole)
            button->click();
    QCOMPARE(offset->value(), 0.0);
    QCOMPARE(label->text(), QStringLiteral("第二行"));
    QVERIFY(label->styleSheet().contains("background: transparent"));
    player->setPosition(1500);
    offset->setValue(-0.6);
    QCOMPARE(label->text(), QStringLiteral("第二行"));
    offset->setValue(0);
    dialogTiming->close();
    actions.at(0)->trigger();
    QVERIFY(!label->isVisible());
    player->setPosition(200);
    actions.at(3)->trigger();
    QCOMPARE(label->text(), QStringLiteral("第一行"));
    actions.at(1)->trigger();
    QCOMPARE(player->activeSubtitleTrack(), 0);
    player->play();
    QTRY_VERIFY_WITH_TIMEOUT(label->text().contains("Embedded"), 3000);
    player->pause();
    player->setPosition(1500);
    actions.at(3)->trigger();
    QCOMPARE(player->activeSubtitleTrack(), -1);
    QTRY_COMPARE(label->text(), QStringLiteral("第一行"));
    // 更换外挂文件后不能继承上一个字幕的偏移。
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    timing->trigger();
    auto *newOffset = tile.findChild<QDoubleSpinBox *>("subtitleOffsetSeconds");
    QVERIFY(newOffset);
    newOffset->setValue(3.0);
    QVERIFY(!label->isVisible());
    // 将字幕拖入播放区，不应把字幕当成新视频。
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(embedded.fileName())});
    auto *surface = tile.findChild<QWidget *>("videoSurface");
    QVERIFY(surface);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    QDragEnterEvent enter(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
#else
    QDragEnterEvent enter(QPoint(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
#endif
    QCoreApplication::sendEvent(surface, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(surface, &drop);
    QCOMPARE(player->source(), QUrl::fromLocalFile(movie));
    QCOMPARE(label->text(), QStringLiteral("Embedded"));
    // 走实际 CC 菜单：弹出文件选择框后菜单可以先销毁，选完字幕仍能回到当前视频。
    const bool previous = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([previous] {
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previous);
    });
    QToolButton *cc = nullptr;
    for (auto *button : tile.findChildren<QToolButton *>())
        if (button->accessibleName() == QStringLiteral("字幕"))
            cc = button;
    QVERIFY(cc);
    cc->click();
    QPointer<QMenu> popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    QVERIFY(popup);
    const QRect loadFile = popup->actionGeometry(popup->actions().last());
    QTest::mouseClick(popup, Qt::LeftButton, Qt::NoModifier, loadFile.center());
    QPointer<QFileDialog> dialog = tile.findChild<QFileDialog *>("videoSubtitleDialog");
    QVERIFY(dialog);
    QTRY_VERIFY(popup.isNull());
    QTest::qWait(150);
    auto *edit = dialog->findChild<QLineEdit *>("fileNameEdit");
    QVERIFY(edit);
    edit->setText(sidecar.fileName());
    QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
    QTRY_VERIFY(dialog.isNull());
    QTRY_COMPARE(label->text(), QStringLiteral("第一行"));
    QCOMPARE(player->source(), QUrl::fromLocalFile(movie));
    // 文件区只列字幕，同目录优先。浏览和选本机文件都不连接在线位置。
    FileEntry online;
    online.id = "online";
    online.folder = "Cloud";
    QFile gbk(dir.filePath("online.srt"));
    QVERIFY(gbk.open(QIODevice::WriteOnly));
    gbk.write("1\r\n00:00:01,000 --> 00:00:02,000\r\n");
    gbk.write(QByteArray::fromHex("d7d6c4bb")); // GBK「字幕」
    gbk.write("\r\nTest\r\n");
    gbk.close();
    online.remote = "c1:/online.srt";
    online.path = dir.filePath("cache/online.srt");
    files.add(online);
    FileEntry local;
    local.name = "Local";
    local.path = embedded.fileName();
    files.add(local);
    int opens = 0;
    LocalMediaServer::instance()->setRemoteOpener([&opens, root = dir.path()](const QString &id, QObject *parent) -> RemoteFs * {
        ++opens;
        if (id != "c1")
            return nullptr;
        return new ThreadedRemoteFs([root] { return std::make_unique<LocalDirRemote>(root); }, parent);
    });
    const auto resetOpener = qScopeGuard([] { LocalMediaServer::instance()->setRemoteOpener({}); });
    QAction *choose = nullptr;
    for (auto *action : actions)
        if (action->text() == QStringLiteral("从文件区选择…"))
            choose = action;
    QVERIFY(choose);
    choose->trigger();
    auto *list = tile.findChild<QListWidget *>("videoSubtitleFiles");
    QVERIFY(list);
    QCOMPARE(list->count(), 2);
    QVERIFY(list->item(0)->text().contains("track.srt"));
    QPointer<QDialog> picker = qobject_cast<QDialog *>(list->window());
    QVERIFY(picker);
    picker->accept();
    QTRY_VERIFY(picker.isNull());
    QCOMPARE(label->text(), QStringLiteral("Embedded"));
    QCOMPARE(opens, 0);
    choose->trigger();
    list = tile.findChild<QListWidget *>("videoSubtitleFiles");
    QVERIFY(list);
    picker = qobject_cast<QDialog *>(list->window());
    QVERIFY(picker);
    auto *filter = picker->findChild<QLineEdit *>();
    QVERIFY(filter);
    filter->setText("cloud");
    QCOMPARE(list->currentRow(), 1);
    QCOMPARE(opens, 0);
    picker->accept();
    QTRY_COMPARE(label->text(), QStringLiteral("字幕\nTest"));
    QCOMPARE(opens, 1);
    QVERIFY(!QFileInfo::exists(online.path));
    QCOMPARE(player->source(), QUrl::fromLocalFile(movie));
    entry.id = "sub2";
    entry.path = dir.filePath("next.mkv");
    QVERIFY(QFile::copy(movie, entry.path));
    files.add(entry);
    QVERIFY(tile.playFile(entry.id));
    QVERIFY(label->text().isEmpty() && label->isHidden());
#endif
}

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

// 选择视频的毛玻璃：按钮那一栏后面不透明，往外渐渐透明；只返回盖得到的那一块，画面变了毛玻璃跟着变
void TestVideoTile::pickerGlassSurroundsColumn()
{
    QImage frame(800, 600, QImage::Format_RGB32);
    frame.fill(Qt::red);
    frame.setDevicePixelRatio(2.0);  // 逻辑 400×300
    const QRect around(150, 120, 100, 60);
    QPoint offset;
    const QImage layer = VideoTile::pickerGlass(frame, {400, 300}, around, Qt::black, &offset);
    QVERIFY(!layer.isNull());
    QVERIFY(QRect(offset, layer.size()).contains(around));
    QVERIFY(QRect(offset, layer.size()) != QRect(0, 0, 400, 300));  // 四周留出清楚的画面
    const QPoint middle = around.center() - offset;
    QVERIFY(qAlpha(layer.pixel(middle)) > 240);
    QVERIFY(qRed(layer.pixel(middle)) > 60);  // 透得出画面
    QVERIFY(qAlpha(layer.pixel(0, 0)) < 16);

    QImage blue = frame;
    blue.fill(Qt::blue);
    const QImage changed = VideoTile::pickerGlass(blue, {400, 300}, around, Qt::black);
    QVERIFY(qBlue(changed.pixel(middle)) > 60);
    QVERIFY(VideoTile::pickerGlass(QImage(), {400, 300}, around, Qt::black).isNull());
    QImage big(3800, 2160, QImage::Format_RGB32);
    big.fill(Qt::green);
    big.setDevicePixelRatio(2.0);
    // 大的按一半分辨率算，摆的时候还是逻辑大小
    QPoint bigOffset;
    const QImage half = VideoTile::pickerGlass(big, {1900, 1080}, QRect(500, 400, 900, 200), Qt::black, &bigOffset);
    QCOMPARE(half.devicePixelRatio(), 0.5);
    QVERIFY(QRect(bigOffset, half.deviceIndependentSize().toSize()).contains(QRect(500, 400, 900, 200)));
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

    // 放的时候打开「更换视频」：选择视频的毛玻璃跟着画面变
    {
        QToolButton *change = nullptr;
        for (QToolButton *button : tile.findChildren<QToolButton *>())
            if (button->toolTip() == QStringLiteral("更换视频"))
                change = button;
        QVERIFY(change);
        player->setPosition(0);
        player->play();
        change->click();
        auto *picker = tile.findChild<QWidget *>(QStringLiteral("videoPicker"));
        QVERIFY(picker && picker->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!picker->grab().toImage().isNull(), 2000);
        QTest::qWait(200);
        const QImage first = picker->grab().toImage();
        QTest::qWait(400);
        const QImage second = picker->grab().toImage();
        QVERIFY2(first != second, "毛玻璃没跟着画面变");
    }

    // 关掉控件(先藏起来留着撤销)：暂停，听不到声音；外面藏起来(切换页面)不停
    QWidget page;
    tile.setParent(&page);
    page.show();
    tile.show();
    player->play();
    QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);
    page.hide();
    QCOMPARE(player->playbackState(), QMediaPlayer::PlayingState);
    page.show();
    tile.hide();
    QCOMPARE(player->playbackState(), QMediaPlayer::PausedState);
    // 拖出主窗口、放进独立窗口：换地方时的藏起来不暂停，重新显示后标记自动清掉
    tile.show();
    player->play();
    QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);
    tile.setRelocating(true);
    tile.hide();
    QWidget floating;
    tile.setParent(&floating);
    floating.show();
    tile.show();
    QCOMPARE(player->playbackState(), QMediaPlayer::PlayingState);
    QVERIFY(!tile.isRelocating());
    tile.setParent(nullptr);

    // 切到第二个视频、以及重新打开同一个视频，都要重新触发自动播放并出画面
    const QString path2 = dir.filePath(QStringLiteral("clip2.mp4"));
    QVERIFY(QFile::copy(path, path2));
    FileEntry entry2;
    entry2.id = QStringLiteral("f2");
    entry2.name = QStringLiteral("第二段录像");
    entry2.path = path2;
    files.add(entry2);
    player->pause();
    QCOMPARE(player->playbackState(), QMediaPlayer::PausedState);
    tile.loadSettings({{"play", QJsonObject{{"file", "第二段录像"}}}});
    QCOMPARE(tile.title(), QStringLiteral("第二段录像"));
    QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!tile.currentFrame().isNull(), 5000);

    player->pause();
    QCOMPARE(player->playbackState(), QMediaPlayer::PausedState);
    tile.loadSettings({{"play", QJsonObject{{"file", "第二段录像"}}}});
    QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!tile.currentFrame().isNull(), 5000);

    // 上一个 / 下一个视频：文件区同一文件夹，按文件名(clip.mp4 在 clip2.mp4 前)；到头了不动
    {
        QToolButton *prev = nullptr, *next = nullptr;
        for (QToolButton *button : tile.findChildren<QToolButton *>()) {
            if (button->toolTip().startsWith(QStringLiteral("上一个视频")))
                prev = button;
            if (button->toolTip().startsWith(QStringLiteral("下一个视频")))
                next = button;
        }
        QVERIFY(prev && next);
        prev->click();
        QCOMPARE(tile.title(), QStringLiteral("测试录像"));
        prev->click();
        QCOMPARE(tile.title(), QStringLiteral("测试录像"));
        next->click();
        QCOMPARE(tile.title(), QStringLiteral("第二段录像"));
        QTRY_VERIFY_WITH_TIMEOUT(!tile.currentFrame().isNull(), 5000);
    }

    // 收藏：存进文件区 JSON；选择视频的列表里收藏的排前面，正在播放的标出来
    {
        // 控制栏的收藏按钮：收藏的是正在放的视频(f2)，再点取消；文件区里改了按钮跟着变
        QToolButton *star = nullptr;
        for (QToolButton *button : tile.findChildren<QToolButton *>())
            if (button->toolTip() == QStringLiteral("收藏"))
                star = button;
        QVERIFY(star && star->isEnabled());
        star->click();
        QVERIFY(files.at(files.indexOf(QStringLiteral("f2"))).favorite);
        QCOMPARE(star->toolTip(), QStringLiteral("取消收藏"));
        star->click();
        QVERIFY(!files.at(files.indexOf(QStringLiteral("f2"))).favorite);
        files.setFavorite(QStringLiteral("f2"), true);
        QCOMPARE(star->toolTip(), QStringLiteral("取消收藏"));
        FileStore copy;
        copy.loadJson(files.toJson());
        QVERIFY(copy.at(copy.indexOf(QStringLiteral("f2"))).favorite);
        QVERIFY(!copy.at(copy.indexOf(QStringLiteral("f1"))).favorite);
        QToolButton *change = nullptr;
        for (QToolButton *button : tile.findChildren<QToolButton *>())
            if (button->toolTip() == QStringLiteral("更换视频"))
                change = button;
        QVERIFY(change);
        change->click();
        auto *list = tile.findChild<QListWidget *>(QStringLiteral("videoFileList"));
        QVERIFY(list);
        QCOMPARE(list->count(), 2);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toString(), QStringLiteral("f2"));
        QVERIFY(list->item(0)->data(Qt::UserRole + 3).toBool());  // 收藏
        QVERIFY(list->item(0)->data(Qt::UserRole + 2).toBool());  // 正在播放
        QVERIFY(!list->item(1)->data(Qt::UserRole + 2).toBool());
        // 列表开着换视频：标记跟着换
        emit list->itemClicked(list->item(1));
        QCOMPARE(tile.title(), QStringLiteral("测试录像"));
        QVERIFY(list->item(1)->data(Qt::UserRole + 2).toBool());
        QVERIFY(!list->item(0)->data(Qt::UserRole + 2).toBool());
        files.setFavorite(QStringLiteral("f2"), false);
    }

    // 换成大小不一样的视频(竖的 48×64)：比例跟着新视频调，不会停在上一个视频的比例上
    {
        const QString portrait = dir.filePath(QStringLiteral("portrait.mp4"));
        QProcess make;
        make.start(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "testsrc=size=48x64:rate=30:duration=1",
                            "-pix_fmt", "yuv420p", portrait});
        QVERIFY(make.waitForFinished(30000));
        QCOMPARE(make.exitCode(), 0);
        FileEntry entry3;
        entry3.id = QStringLiteral("f3");
        entry3.name = QStringLiteral("竖屏录像");
        entry3.path = portrait;
        files.add(entry3);
        tile.show();  // 藏着时比例等显示出来再调
        player->play();
        QTRY_VERIFY_WITH_TIMEOUT(player->playbackState() == QMediaPlayer::PlayingState, 5000);
        tile.loadSettings({{"play", QJsonObject{{"file", "竖屏录像"}}}});
        QTRY_COMPARE_WITH_TIMEOUT(tile.aspectLock(), 48.0 / 64.0, 5000);
        QCOMPARE(ratio.last().first().toDouble(), 48.0 / 64.0);
        // 再换回横的
        tile.loadSettings({{"play", QJsonObject{{"file", "测试录像"}}}});
        QTRY_COMPARE_WITH_TIMEOUT(tile.aspectLock(), 64.0 / 48.0, 5000);
        files.remove(files.indexOf(QStringLiteral("f3")));
    }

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

// 在线视频打开时服务器迟迟不回：画面中央显示「正在加载…」，连接断了就收起
void TestVideoTile::showsLoadingWhileOpening()
{
#ifndef VELIX_HAS_MULTIMEDIA
    QSKIP("没有 Qt Multimedia");
#else
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    VideoTile tile(QStringLiteral("视频"), nullptr);
    tile.resize(320, 240);
    tile.show();
    auto *input = tile.findChild<QLineEdit *>(QStringLiteral("videoUrlInput"));
    QVERIFY(input);
    input->setText(QStringLiteral("http://127.0.0.1:%1/clip.mp4").arg(server.serverPort()));
    QMetaObject::invokeMethod(input, "returnPressed");
    QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections() || server.waitForNewConnection(50), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(tile.isBusy(), 5000);
    QCOMPARE(tile.busyText(), QStringLiteral("正在加载…"));
    QTcpSocket *socket = server.nextPendingConnection();
    QVERIFY(socket);
    socket->abort();
    server.close();
    QTRY_VERIFY_WITH_TIMEOUT(!tile.isBusy(), 15000);
#endif
}

QTEST_MAIN(TestVideoTile)
#include "tst_videotile.moc"
