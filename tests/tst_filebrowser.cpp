#include <QTest>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QToolButton>

#include "data/filestore.h"
#include "ui/breadcrumb.h"
#include "ui/filebrowsertile.h"
#include "ui/thumbnailcache.h"

class ExposedBrowser : public FileBrowserTile
{
public:
    using FileBrowserTile::FileBrowserTile;
    using FileBrowserTile::loadSettings;
    using FileBrowserTile::saveSettings;
};

class TestFileBrowser : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void browsesFoldersAndFilters();
    void playsVideoAndKeepsSettings();
    void makesThumbnails();
    void savesOnlineFiles();

private:
    QTemporaryDir m_dir;
};

void TestFileBrowser::initTestCase()
{
    QVERIFY(m_dir.isValid());
    ThumbnailCache::instance()->setCacheDir(m_dir.filePath(QStringLiteral("cache")));
}

static QStringList texts(QListWidget *list)
{
    QStringList out;
    for (int i = 0; i < list->count(); ++i)
        out.append(list->item(i)->text());
    return out;
}

static FileEntry entry(const QString &id, const QString &name, const QString &path, const QString &folder = {})
{
    FileEntry file;
    file.id = id;
    file.name = name;
    file.path = path;
    file.folder = folder;
    return file;
}

void TestFileBrowser::browsesFoldersAndFilters()
{
    FileStore files;
    files.addFolder(QStringLiteral("录像"));
    files.addFolder(QStringLiteral("2024"), QStringLiteral("录像"));
    files.add(entry("a", "固件", "/nowhere/fw.bin"));
    files.add(entry("b", "第10段", "/nowhere/10.mp4", "录像"));
    files.add(entry("c", "第2段", "/nowhere/2.mp4", "录像"));
    files.add(entry("d", "旧录像", "/nowhere/old.mp4", "录像/2024"));

    ExposedBrowser tile(QStringLiteral("文件管理器"), &files);
    auto *list = tile.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(list);
    // 最上层：文件夹在前，再是没分类的文件
    QCOMPARE(texts(list), QStringList({"录像", "固件"}));
    QVERIFY(list->item(0)->data(FileBrowserTile::kIdRole).toString().isEmpty());
    QVERIFY(list->item(1)->data(FileBrowserTile::kMissingRole).toBool());

    // 双击文件夹进去：子文件夹在前，文件按名字(数字按大小)
    emit list->itemActivated(list->item(0));
    QCOMPARE(tile.folder(), QStringLiteral("录像"));
    QCOMPARE(texts(list), QStringList({"2024", "第2段", "第10段"}));

    // 搜索不分文件夹
    auto *search = tile.findChild<QLineEdit *>();
    QVERIFY(search);
    search->setText(QStringLiteral("旧"));
    QCOMPARE(texts(list), QStringList({"旧录像"}));  // 在子文件夹里也搜得到
    search->clear();
    QCOMPARE(texts(list), QStringList({"2024", "第2段", "第10段"}));
    const QPersistentModelIndex originalRow(list->model()->index(1, 0));
    files.setTags(files.indexOf(QStringLiteral("c")), {QStringLiteral("reviewed")});
    QVERIFY(originalRow.isValid());
    QCOMPARE(list->item(1)->data(FileBrowserTile::kTagsRole).toStringList(), QStringList{QStringLiteral("reviewed")});
    search->setText(QStringLiteral("reviewed"));
    QCOMPARE(texts(list), QStringList({QStringLiteral("第2段")}));
    files.setTags(files.indexOf(QStringLiteral("c")), {});
    QTRY_VERIFY(texts(list).isEmpty());
    search->clear();

    // 只看收藏。收藏只发 favoriteChanged(文件多时不让整个文件区列表重建)
    QSignalSpy changed(&files, &FileStore::changed);
    QSignalSpy favorited(&files, &FileStore::favoriteChanged);
    files.setFavorite(QStringLiteral("d"), true);
    QCOMPARE(changed.count(), 0);
    QCOMPARE(favorited.count(), 1);
    files.setFavorite(QStringLiteral("c"), true);  // 不在「只看收藏」时只改那一项的星标
    QVERIFY(list->item(1)->data(FileBrowserTile::kFavoriteRole).toBool());
    QCOMPARE(list->item(1)->text(), QStringLiteral("第2段"));
    files.setFavorite(QStringLiteral("c"), false);
    QToolButton *favorites = nullptr;
    for (QToolButton *button : tile.findChildren<QToolButton *>())
        if (button->toolTip() == QStringLiteral("仅显示收藏的文件"))
            favorites = button;
    QVERIFY(favorites);
    favorites->click();
    QCOMPARE(texts(list), QStringList({"旧录像"}));
    QVERIFY(list->item(0)->data(FileBrowserTile::kFavoriteRole).toBool());
    favorites->click();

    // 路径能点：进到「录像/2024」，点中间的「录像」直接到那一层，点「文件区」回最上层
    tile.openFolder(QStringLiteral("录像/2024"));
    auto *path = tile.findChild<Breadcrumb *>();
    QVERIFY(path);
    QCOMPARE(path->text(), QStringLiteral("文件区 / 录像 / 2024"));
    const auto segment = [&](const QString &name) -> QToolButton * {
        for (QToolButton *button : path->findChildren<QToolButton *>())
            if (button->property("role") == "breadcrumb" && button->text() == name)
                return button;
        return nullptr;
    };
    QVERIFY(segment(QStringLiteral("录像")));
    segment(QStringLiteral("录像"))->click();
    QCOMPARE(tile.folder(), QStringLiteral("录像"));
    segment(QStringLiteral("文件区"))->click();
    QCOMPARE(tile.folder(), QString());
    // 搜索时显示一句文字，没有可点的段
    search->setText(QStringLiteral("旧"));
    QCOMPARE(path->text(), QStringLiteral("搜索「旧」"));
    QVERIFY(!segment(QStringLiteral("文件区")));
    search->clear();
    // 太窄放不下：中间几级收进「…」，根和当前位置还在
    files.addFolder(QStringLiteral("第一季度的全部测试录像"), QStringLiteral("录像/2024"));
    tile.openFolder(QStringLiteral("录像/2024/第一季度的全部测试录像"));
    path->resize(path->minimumSizeHint().width() * 3, path->height());
    QVERIFY(segment(QStringLiteral("文件区"))->isVisible() || !path->isVisible());
    QVERIFY(segment(QStringLiteral("录像"))->isHidden());
    QToolButton *more = nullptr;
    for (QToolButton *button : path->findChildren<QToolButton *>())
        if (button->text() == QStringLiteral("…"))
            more = button;
    QVERIFY(more && !more->isHidden());
    tile.openFolder(QStringLiteral("录像"));

    // 当前文件夹删掉了：退回上一层
    files.removeFolder(QStringLiteral("录像"));
    QCOMPARE(tile.folder(), QString());
}

void TestFileBrowser::playsVideoAndKeepsSettings()
{
    QTemporaryDir dir;
    const QString video = dir.filePath(QStringLiteral("clip.mp4"));
    QFile file(video);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("x");
    file.close();
    FileStore files;
    files.add(entry("v", "录像", video));
    files.add(entry("m", "缺失的录像", "/nowhere/gone.mp4"));
    ExposedBrowser tile(QStringLiteral("文件管理器"), &files);
    auto *list = tile.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QSignalSpy play(&tile, &FileBrowserTile::playRequested);
    auto itemOf = [list](const QString &id) {
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(FileBrowserTile::kIdRole).toString() == id)
                return list->item(i);
        return static_cast<QListWidgetItem *>(nullptr);
    };
    emit list->itemActivated(itemOf(QStringLiteral("m")));  // 缺失的录像：不播放
    QCOMPARE(play.count(), 0);
    emit list->itemActivated(itemOf(QStringLiteral("v")));
    QCOMPARE(play.count(), 1);
    QCOMPARE(play.first().first().toString(), QStringLiteral("v"));

    tile.setView(FileBrowserTile::View::List);
    QCOMPARE(list->viewMode(), QListView::ListMode);
    const QJsonObject saved = tile.saveSettings();
    QCOMPARE(saved.value("view").toString(), QStringLiteral("list"));
    ExposedBrowser restored(QStringLiteral("文件管理器"), &files);
    restored.loadSettings(saved);
    QCOMPARE(restored.view(), FileBrowserTile::View::List);
    restored.loadSettings({{"view", "grid"}});
    QCOMPARE(restored.findChild<QListWidget *>(QStringLiteral("fileBrowserList"))->viewMode(), QListView::IconMode);
}

// 图片缩成缩略图并存进缓存目录；视频取一帧(有 ffmpeg 才测)
void TestFileBrowser::makesThumbnails()
{
    ThumbnailCache *cache = ThumbnailCache::instance();
    const QString png = m_dir.filePath(QStringLiteral("big.png"));
    QImage big(1200, 600, QImage::Format_RGB32);
    big.fill(Qt::red);
    QVERIFY(big.save(png));
    QSignalSpy ready(cache, &ThumbnailCache::ready);
    QVERIFY(cache->thumbnail(png, {}).isNull());  // 第一次排队
    QTRY_VERIFY_WITH_TIMEOUT(!cache->thumbnail(png, {}).isNull(), 5000);
    const QImage thumb = cache->thumbnail(png, {});
    QCOMPARE(thumb.width(), ThumbnailCache::kSize);
    QCOMPARE(thumb.height(), ThumbnailCache::kSize / 2);
    QVERIFY(QFileInfo::exists(m_dir.filePath(QStringLiteral("cache/%1.jpg").arg(ThumbnailCache::keyOf(png, {})))));
    QVERIFY(cache->thumbnail(QStringLiteral("/nowhere/a.txt"), {}).isNull());  // 不是图片 / 视频

    // 自然顺序：数字按大小
    QVERIFY(FileStore::naturalCompare(QStringLiteral("第2段"), QStringLiteral("第10段")) < 0);
    QVERIFY(FileStore::naturalCompare(QStringLiteral("clip9.mp4"), QStringLiteral("clip010.mp4")) < 0);
    QVERIFY(FileStore::naturalCompare(QStringLiteral("A1"), QStringLiteral("a1")) != 0);
    QVERIFY(FileStore::naturalCompare(QStringLiteral("a"), QStringLiteral("a1")) < 0);
    QVERIFY(FileStore::naturalCompare(QStringLiteral("clip.mp4"), QStringLiteral("clip2.mp4")) < 0);
    QVERIFY(FileStore::naturalCompare(QStringLiteral("Clip3"), QStringLiteral("clip20")) < 0);
    QCOMPARE(FileStore::naturalCompare(QStringLiteral("x"), QStringLiteral("x")), 0);

#ifdef VELIX_HAS_MULTIMEDIA
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty())
        QSKIP("没有 ffmpeg，生成不了测试视频");
    const QString mp4 = m_dir.filePath(QStringLiteral("clip.mp4"));
    QProcess process;
    process.start(ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "testsrc=size=160x90:rate=30:duration=4",
                           "-pix_fmt", "yuv420p", mp4});
    QVERIFY(process.waitForFinished(30000));
    QCOMPARE(process.exitCode(), 0);
    QVERIFY(cache->thumbnail(mp4, {}).isNull());
    QTRY_VERIFY_WITH_TIMEOUT(!cache->thumbnail(mp4, {}).isNull() || cache->hasFailed(ThumbnailCache::keyOf(mp4, {})), 15000);
    const QImage frame = cache->thumbnail(mp4, {});
    QVERIFY2(!frame.isNull(), "视频缩略图没生成");
    QCOMPARE(frame.size(), QSize(160, 90));
#endif
}

// 在线文件：列表视图每行右边是云 / 绿色勾(跟侧边栏一样)，点了请求保存 / 释放；右键菜单里也有
void TestFileBrowser::savesOnlineFiles()
{
    QTemporaryDir dir;
    const QString savedPath = dir.filePath(QStringLiteral("b.mp4"));
    QFile file(savedPath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    FileStore files;
    const QString nas = files.addFolder(QStringLiteral("NAS"));
    files.setFolderRemote(nas, QStringLiteral("c1:/"));
    FileEntry unsaved = entry("u", "未保存", dir.filePath(QStringLiteral("a.mp4")), nas);
    unsaved.remote = QStringLiteral("c1:/a.mp4");
    files.add(unsaved);
    FileEntry saved = entry("s", "已保存", savedPath, nas);
    saved.remote = QStringLiteral("c1:/b.mp4");
    files.add(saved);
    files.add(entry("l", "本机", savedPath, QString()));

    ExposedBrowser tile(QStringLiteral("文件管理器"), &files);
    tile.resize(420, 320);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *list = tile.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(list && list->count() >= 1);
    QCOMPARE(list->item(0)->data(FileBrowserTile::kFolderRole).toString(), nas);
    QVERIFY(list->item(0)->data(FileBrowserDelegate::kOnlineFolderRole).toBool());

    tile.openFolder(nas);
    tile.setView(FileBrowserTile::View::List);
    QSignalSpy save(&tile, &FileBrowserTile::saveRequested);
    QSignalSpy release(&tile, &FileBrowserTile::releaseRequested);
    auto itemOf = [list](const QString &id) {
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(FileBrowserTile::kIdRole).toString() == id)
                return list->item(i);
        return static_cast<QListWidgetItem *>(nullptr);
    };
    QCOMPARE(itemOf("u")->data(FileBrowserTile::kSaveRole).toInt(), int(FileBrowserTile::Unsaved));
    QCOMPARE(itemOf("s")->data(FileBrowserTile::kSaveRole).toInt(), int(FileBrowserTile::Saved));
    auto clickListButton = [list](QListWidgetItem *item) {
        const QRect row = list->visualItemRect(item);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(row.right() - 20, row.center().y()));
    };
    clickListButton(itemOf("u"));
    QCOMPARE(save.count(), 1);
    QCOMPARE(save.first().first().toString(), QStringLiteral("u"));
    clickListButton(itemOf("s"));
    QCOMPARE(release.count(), 1);
    // 点在名字上不触发
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualItemRect(itemOf("u")).center() - QPoint(100, 0));
    QCOMPARE(save.count(), 1);

    // 方格视图右上角云 / 绿色勾按钮也响应点击
    tile.setView(FileBrowserTile::View::Grid);
    QCoreApplication::processEvents();
    const QRect gridU = FileBrowserDelegate::saveIconRect(FileBrowserTile::View::Grid, list->visualItemRect(itemOf("u")));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, gridU.center());
    QCOMPARE(save.count(), 2);
    const QRect gridS = FileBrowserDelegate::saveIconRect(FileBrowserTile::View::Grid, list->visualItemRect(itemOf("s")));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, gridS.center());
    QCOMPARE(release.count(), 2);

    tile.openFolder(QString());
    QCOMPARE(itemOf("l")->data(FileBrowserTile::kSaveRole).toInt(), int(FileBrowserTile::NotOnline));

    // 文件标签也会传给 FileBrowserTile 的列表项并在方格/列表视图下绘制
    FileEntry tagged = entry("t", "带标签", savedPath);
    tagged.tags = {QStringLiteral("0x8000"), QStringLiteral("Boot")};
    files.add(tagged);
    QListWidgetItem *tItem = itemOf("t");
    QVERIFY(tItem);
    QCOMPARE(tItem->data(FileBrowserTile::kTagsRole).toStringList(), tagged.tags);
    QVERIFY(!tile.grab().isNull());
    tile.setView(FileBrowserTile::View::List);
    QCoreApplication::processEvents();
    QVERIFY(!tile.grab().isNull());
}

QTEST_MAIN(TestFileBrowser)
#include "tst_filebrowser.moc"
