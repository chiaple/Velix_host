#include <QTest>
#include <QHash>
#include <QStandardPaths>
#include <QToolButton>
#include <QSignalSpy>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QApplication>
#include <QMessageBox>
#include <QTimer>
#include <QSettings>
#include <QImage>
#include <QProcess>
#include <QGuiApplication>
#include <thread>
#include <QLabel>

#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "ui/filepanel.h"
#include "ui/filegrid.h"
#include "ui/theme.h"

class TestFilePanel : public QObject
{
    Q_OBJECT
private slots:
    void longFolderNameFitsSidebar();
    void importsLocalFolder();
    void doubleClickActivatesFile();
    void releasesLocalCopy();
    void folderCountIncludesSubfolders();
    void folderReleasesLocalCopies();
    void onlineFoldersInOwnSection();
    void remoteGoneShowsUploadBack();
    void disconnectsRemoteFolder();
    void realDragFileIntoFolder();
    void gridViewShowsTiles();
};

// 文件夹名很长(在线电影文件夹)时，标题截成「…」，不能把列表撑得比侧边栏还宽、整个列表挤到一边
void TestFilePanel::longFolderNameFitsSidebar()
{
    FileStore store;
    const QString parent = store.addFolder(QStringLiteral("电影"));
    const QString child = store.addFolder(
        QStringLiteral("007之国产凌凌漆[国粤多音轨+简繁英字幕].From.Beijing.With.Love.1994.BluRay.1080p.x264"), parent);
    QVERIFY(!child.isEmpty());
    FileEntry entry;
    entry.id = QStringLiteral("f1");
    entry.name = QStringLiteral("From.Beijing.With.Love.1994.BluRay.1080p.x264.DTS-HD.MA.5.1.mkv");
    entry.path = QStringLiteral("/nonexistent/a.mkv");
    entry.folder = child;
    store.add(entry);

    FilePanel panel(&store);
    panel.resize(300, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *scroll = panel.findChild<QScrollArea *>();
    QVERIFY(scroll);
    // 每个文件夹标题都点一遍(折叠 / 展开)，列表都不能比可视区宽
    for (int round = 0; round < 2; ++round) {
        const auto headers = scroll->widget()->findChildren<QPushButton *>();
        for (QPushButton *header : headers) {
            if (header->property("role").toString() != QLatin1String("folderHeader") || !header->isVisible())
                continue;
            QTest::mouseClick(header, Qt::LeftButton);
            QCoreApplication::processEvents();
            QVERIFY2(scroll->widget()->width() <= scroll->viewport()->width(),
                     qPrintable(QStringLiteral("%1 > %2").arg(scroll->widget()->width()).arg(scroll->viewport()->width())));
            QCOMPARE(scroll->horizontalScrollBar()->value(), 0);
            for (QPushButton *shown : scroll->widget()->findChildren<QPushButton *>()) {
                if (shown->property("role").toString() == QLatin1String("folderHeader") && shown->isVisible())
                    QVERIFY(shown->fontMetrics().horizontalAdvance(shown->text()) <= shown->width());
                if (shown->property("role").toString() == QLatin1String("folderHeader") && shown->text().contains(QStringLiteral("…")))
                    QVERIFY(shown->text().endsWith(QLatin1Char('1')));  // 截中间，末尾的文件数留着
            }
            break;  // 点完一个就重建了，重新找
        }
    }
}

// 添加电脑上的文件夹：建同名文件夹、子文件夹照搬，隐藏的跳过；再导入一次不重复
void TestFilePanel::importsLocalFolder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString base = dir.filePath(QStringLiteral("固件"));
    QVERIFY(QDir().mkpath(base + QStringLiteral("/boot")));
    QVERIFY(QDir().mkpath(base + QStringLiteral("/.git")));
    for (const QString &name : {QStringLiteral("/app.bin"), QStringLiteral("/boot/loader.hex"), QStringLiteral("/.git/config")}) {
        QFile file(base + name);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }

    FileStore store;
    FilePanel panel(&store);
    QCOMPARE(panel.importDirectory(base), 2);
    QVERIFY(store.folders().contains(QStringLiteral("固件")));
    QVERIFY(store.folders().contains(QStringLiteral("固件/boot")));
    QStringList placed;
    for (int i = 0; i < store.count(); ++i)
        placed << store.at(i).folder + QLatin1Char(':') + store.at(i).name;
    placed.sort();
    QCOMPARE(placed, (QStringList{QStringLiteral("固件/boot:loader"), QStringLiteral("固件:app")}));
    // 再导入一次：文件夹并进去，文件不重复
    QCOMPARE(panel.importDirectory(base), 0);
    QCOMPARE(store.count(), 2);
}

// 双击文件那一行：发 fileActivated(主窗口拿去在视频播放器里播)；多选时双击不算
void TestFilePanel::doubleClickActivatesFile()
{
    FileStore store;
    FileEntry entry;
    entry.id = QStringLiteral("v1");
    entry.name = QStringLiteral("clip");
    entry.path = QStringLiteral("/nonexistent/clip.mp4");
    store.add(entry);
    FilePanel panel(&store);
    panel.resize(300, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QSignalSpy spy(&panel, &FilePanel::fileActivated);
    QWidget *row = nullptr;
    for (QWidget *widget : panel.findChildren<QWidget *>())
        if (widget->property("fileId").toString() == QLatin1String("v1") && widget->property("role").toString() == QLatin1String("commandRow"))
            row = widget;
    QVERIFY(row);
    QTest::mouseDClick(row, Qt::LeftButton, {}, QPoint(20, row->height() / 2));
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.first().first().toString(), QStringLiteral("v1"));
}

// 在线文件：本机有副本时显示「已保存」(绿色勾)，再点删掉副本，变回云图标
void TestFilePanel::releasesLocalCopy()
{
    QStandardPaths::setTestModeEnabled(true);
    const RemoteRef ref{QStringLiteral("c1"), QStringLiteral("/视频/a.mp4")};
    const QString cache = RemoteConnectionStore::cachePath(ref);
    QVERIFY(QDir().mkpath(QFileInfo(cache).absolutePath()));
    {
        QFile file(cache);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("video");
    }
    FileStore store;
    FileEntry entry;
    entry.id = QStringLiteral("r1");
    entry.name = QStringLiteral("a");
    entry.path = cache;
    entry.remote = ref.toString();
    store.add(entry);
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto button = [&panel] { return panel.findChild<QToolButton *>(QStringLiteral("updateFromRemote")); };
    QVERIFY(button());
    QVERIFY(button()->property("saved").toBool());
    button()->click();
    QVERIFY(!QFileInfo::exists(cache));
    QTRY_VERIFY(button() && !button()->property("saved").toBool());
}

// 文件夹标题上的数：直接的子文件夹 + 文件；在线文件夹还没读过时不写数
void TestFilePanel::folderCountIncludesSubfolders()
{
    FileStore store;
    const QString disk = store.addFolder(QStringLiteral("移动硬盘"));
    const QString e = store.addFolder(QStringLiteral("e"), disk);
    store.addFolder(QStringLiteral("极品"), e);
    const QString fresh = store.addFolder(QStringLiteral("新建文件夹"), e);
    store.setFolderRemote(fresh, QStringLiteral("c1:/e/新建文件夹"));
    FileEntry entry;
    entry.path = QStringLiteral("/nonexistent/a.bin");
    entry.name = QStringLiteral("a");
    entry.folder = e;
    store.add(entry);
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QHash<QString, QString> texts;
    for (QPushButton *header : panel.findChildren<QPushButton *>())
        if (header->property("role").toString() == QLatin1String("folderHeader"))
            texts.insert(header->property("folderPath").toString(), header->property("baseText").toString());
    QVERIFY2(texts.value(disk).endsWith(QStringLiteral("  1")), qPrintable(texts.value(disk)));  // e
    QVERIFY2(texts.value(e).endsWith(QStringLiteral("  3")), qPrintable(texts.value(e)));  // 两个子文件夹 + 一个文件
    QVERIFY2(texts.value(fresh).endsWith(QStringLiteral("新建文件夹")), qPrintable(texts.value(fresh)));  // 没读过：不写数
}

// 在线文件夹标题的云按钮：里面(含子文件夹)的在线文件都保存了显示勾，点一下确认后释放全部本机副本
void TestFilePanel::folderReleasesLocalCopies()
{
    QStandardPaths::setTestModeEnabled(true);
    FileStore store;
    const QString top = store.addFolder(QStringLiteral("视频"));
    const QString sub = store.addFolder(QStringLiteral("第一季"), top);
    store.setFolderRemote(top, QStringLiteral("c9:/视频"));
    QStringList caches;
    const QStringList paths{QStringLiteral("/视频/a.mp4"), QStringLiteral("/视频/第一季/b.mp4")};
    for (int i = 0; i < paths.size(); ++i) {
        const RemoteRef ref{QStringLiteral("c9"), paths[i]};
        const QString cache = RemoteConnectionStore::cachePath(ref);
        QVERIFY(QDir().mkpath(QFileInfo(cache).absolutePath()));
        QFile file(cache);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("video");
        file.close();
        caches << cache;
        FileEntry entry;
        entry.id = QStringLiteral("v%1").arg(i);
        entry.name = QFileInfo(paths[i]).fileName();
        entry.path = cache;
        entry.remote = ref.toString();
        entry.folder = i == 0 ? top : sub;
        store.add(entry);
    }
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto button = [&panel]() -> QToolButton * {
        for (QToolButton *b : panel.findChildren<QToolButton *>(QStringLiteral("saveFolderLocally")))
            if (b->parentWidget()->findChild<QPushButton *>()->property("folderPath").toString() == QStringLiteral("视频"))
                return b;
        return nullptr;
    };
    QVERIFY(button());
    QVERIFY(button()->property("saved").toBool());
    QTimer::singleShot(0, [] {  // 确认框点「是」
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->button(QMessageBox::Yes)->click();
    });
    button()->click();
    for (const QString &cache : caches)
        QVERIFY(!QFileInfo::exists(cache));
    QTRY_VERIFY(button() && !button()->property("saved").toBool());
}

// 本机文件夹和在线文件夹分两区：「本机」在上，「在线」在下，跟添加的先后无关
void TestFilePanel::onlineFoldersInOwnSection()
{
    FileStore store;
    const QString nas = store.addFolder(QStringLiteral("NAS"));
    store.setFolderRemote(nas, QStringLiteral("c1:/"));
    store.addFolder(QStringLiteral("电影"), nas);
    const QString flash = store.addFolder(QStringLiteral("flash"));
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *scroll = panel.findChild<QScrollArea *>();
    QStringList order;  // 从上到下：小标题写文字，文件夹写路径
    QList<QPair<int, QString>> items;
    for (QWidget *w : scroll->widget()->findChildren<QWidget *>()) {
        if (!w->isVisible())
            continue;
        const int y = w->mapTo(scroll->widget(), QPoint()).y();
        if (w->objectName() == QLatin1String("fileSectionTitle"))
            items.append({y, static_cast<QLabel *>(w)->text()});
        else if (w->property("role").toString() == QLatin1String("folderHeader"))
            items.append({y, w->property("folderPath").toString()});
    }
    std::sort(items.begin(), items.end());
    for (const auto &item : std::as_const(items))
        order << item.second;
    QCOMPARE(order, (QStringList{QStringLiteral("本机"), flash, QStringLiteral("在线"), nas, nas + QStringLiteral("/电影")}));
    if (const QByteArray shot = qgetenv("VELIX_SCREENSHOT"); !shot.isEmpty()) {
        QTest::qWait(100);
        panel.grab().save(QString::fromLocal8Bit(shot));
    }
}

// 云端已删除、本机改过的文件：提示文字标出来，右边是「上传回云端」，没有释放本机副本的勾(点了改动就没了)
void TestFilePanel::remoteGoneShowsUploadBack()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("d.mp4"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("x");
    file.close();
    FileStore store;
    FileEntry entry;
    entry.id = QStringLiteral("g1");
    entry.name = QStringLiteral("d");
    entry.path = path;
    entry.remote = QStringLiteral("c1:/Data/d.mp4");
    entry.remoteGone = true;
    store.add(entry);
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QVERIFY(panel.findChild<QToolButton *>(QStringLiteral("uploadBack")));
    QVERIFY(!panel.findChild<QToolButton *>(QStringLiteral("updateFromRemote")));
    auto *info = panel.findChild<QLabel *>(QStringLiteral("fileInfo"));
    QVERIFY(info);
    QCOMPARE(info->property("role").toString(), QStringLiteral("hintError"));
}

// 断开在线文件夹：文件夹、子文件夹、在线文件从文件区去掉，下载的副本删掉；用户自己放进去的本机文件挪到外面
void TestFilePanel::disconnectsRemoteFolder()
{
    QStandardPaths::setTestModeEnabled(true);
    FileStore store;
    const QString nas = store.addFolder(QStringLiteral("NAS2"));
    store.setFolderRemote(nas, QStringLiteral("c7:/"));
    const QString movies = store.addFolder(QStringLiteral("电影"), nas);
    store.setFolderRemote(movies, QStringLiteral("c7:/电影"));
    const RemoteRef ref{QStringLiteral("c7"), QStringLiteral("/电影/a.mp4")};
    const QString cache = RemoteConnectionStore::cachePath(ref);
    QVERIFY(QDir().mkpath(QFileInfo(cache).absolutePath()));
    QFile file(cache);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("x");
    file.close();
    FileEntry online;
    online.name = QStringLiteral("a");
    online.path = cache;
    online.remote = ref.toString();
    online.folder = movies;
    store.add(online);
    FileEntry mine;
    mine.name = QStringLiteral("mine");
    mine.path = QStringLiteral("/nonexistent/mine.bin");
    mine.folder = nas;
    store.add(mine);

    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QList<QAction *> actions = panel.findChildren<QAction *>(QStringLiteral("disconnectRemoteFolder"));
    QCOMPARE(actions.size(), 1);  // 只有最上层的在线文件夹能断开，子文件夹跟着云端走
    QTimer::singleShot(0, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        QVERIFY(box->text().contains(QStringLiteral("1 个副本")));
        for (QAbstractButton *b : box->buttons())
            if (b->text() == QStringLiteral("断开"))
                b->click();
    });
    actions.first()->trigger();
    QVERIFY(!store.folders().contains(nas));
    QVERIFY(!store.folders().contains(movies));
    QVERIFY(!QFileInfo::exists(cache));
    QCOMPARE(store.count(), 1);
    QCOMPARE(store.at(0).name, QStringLiteral("mine"));
    QVERIFY(store.at(0).folder.isEmpty());
}

// 用真的鼠标把文件拖进文件夹(xdotool，只在 xcb 平台上跑)：放下后列表重建，被拖的那一行被删掉，
// 不能在 QDrag::exec 还没返回时删(以前在 macOS 上闪退)
void TestFilePanel::realDragFileIntoFolder()
{
    if (QGuiApplication::platformName() != QLatin1String("xcb") || QStandardPaths::findExecutable(QStringLiteral("xdotool")).isEmpty())
        QSKIP("需要 xcb 平台和 xdotool");
    FileStore store;
    const QString target = store.addFolder(QStringLiteral("目标"));
    FileEntry entry;
    entry.id = QStringLiteral("d1");
    entry.name = QStringLiteral("拖我");
    entry.path = QStringLiteral("/nonexistent/a.bin");
    store.add(entry);
    FilePanel panel(&store);
    panel.resize(320, 400);
    panel.move(0, 0);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QTest::qWait(200);
    QWidget *row = nullptr;
    QWidget *header = nullptr;
    for (QWidget *w : panel.findChildren<QWidget *>()) {
        if (w->property("fileId").toString() == QLatin1String("d1") && w->isVisible() && !row)
            row = w;
        if (w->property("role").toString() == QLatin1String("folderBar") && w->property("dropFolder").toString() == target)
            header = w;
    }
    QVERIFY(row && header);
    const QPoint from = row->mapToGlobal(QPoint(30, row->height() / 2));
    const QPoint to = header->mapToGlobal(QPoint(60, header->height() / 2));
    auto run = [](const QStringList &args) { QProcess::execute(QStringLiteral("xdotool"), args); };
    QTimer::singleShot(100, [=] {
        run({"mousemove", QString::number(from.x()), QString::number(from.y()), "mousedown", "1"});
        for (int step = 1; step <= 10; ++step) {
            const QPoint p = from + (to - from) * step / 10;
            run({"mousemove", QString::number(p.x()), QString::number(p.y())});
        }
    });
    // 拖动在 exec 里进行：松开要等拖起来之后，从别的线程发(主线程卡在 exec 里)
    std::thread release([to] {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        QProcess::execute(QStringLiteral("xdotool"), {"mousemove", QString::number(to.x() + 2), QString::number(to.y()), "mouseup", "1"});
    });
    QTRY_COMPARE_WITH_TIMEOUT(store.at(0).folder, target, 5000);
    release.join();
    QTest::qWait(300);
    QVERIFY(panel.isVisible());
}

// 方格视图：一个文件一张卡片，侧边栏宽度下至少 2 列；双击照样打开，右上角是在线文件的云按钮；切换记住
void TestFilePanel::gridViewShowsTiles()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));  // Windows 上没设组织名时 QSettings() 读写都失败
    QSettings().remove("files/view");
    QTemporaryDir dir;
    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("图片"));
    for (int i = 0; i < 5; ++i) {
        QImage image(160, 100, QImage::Format_RGB32);
        image.fill(QColor::fromHsv(i * 60, 160, 200));
        const QString path = dir.filePath(QStringLiteral("图%1.png").arg(i));
        QVERIFY(image.save(path));
        FileEntry entry;
        entry.name = QStringLiteral("图%1").arg(i);
        entry.path = path;
        entry.folder = folder;
        store.add(entry);
    }
    const QString nas = store.addFolder(QStringLiteral("NAS"));
    store.setFolderRemote(nas, QStringLiteral("c1:/"));
    FileEntry online;
    online.id = QStringLiteral("o1");
    online.name = QStringLiteral("电影");
    online.path = dir.filePath(QStringLiteral("none.mp4"));
    online.remote = QStringLiteral("c1:/电影.mp4");
    online.folder = nas;
    store.add(online);

    FilePanel panel(&store);
    panel.resize(320, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QVERIFY(panel.findChildren<FileTile *>().isEmpty());
    auto *toggle = panel.findChild<QToolButton *>(QStringLiteral("fileViewToggle"));
    QVERIFY(toggle);
    toggle->click();
    QCOMPARE(QSettings().value("files/view").toString(), QStringLiteral("grid"));
    QTRY_COMPARE(panel.findChildren<FileTile *>().size(), 6);
    auto *grid = panel.findChild<FileGrid *>(QStringLiteral("fileGrid"));
    QVERIFY(grid);
    QVERIFY(grid->columnsFor(grid->width()) >= 2);
    FileTile *tile = nullptr;
    for (FileTile *t : panel.findChildren<FileTile *>())
        if (t->property("fileId").toString() == QLatin1String("o1"))
            tile = t;
    QVERIFY(tile);
    QVERIFY(tile->findChild<QToolButton *>(QStringLiteral("updateFromRemote")));  // 云按钮在卡片上
    QSignalSpy activated(&panel, &FilePanel::fileActivated);
    QTest::mouseDClick(tile, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QCOMPARE(activated.size(), 1);
    QCOMPARE(activated.first().first().toString(), QStringLiteral("o1"));
    if (const QByteArray shot = qgetenv("VELIX_SCREENSHOT"); !shot.isEmpty()) {
        QTest::qWait(1500);  // 等缩略图
        panel.grab().save(QString::fromLocal8Bit(shot));
    }
    // 新开一个面板：还是方格
    FilePanel again(&store);
    again.show();
    QVERIFY(!again.findChildren<FileTile *>().isEmpty());
    QSettings().remove("files/view");
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("VELIX_SCREENSHOT"))  // 截图时套上样式表，平时测试不用
        Theme::apply(app);
    TestFilePanel test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_filepanel.moc"
