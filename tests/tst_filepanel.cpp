#include <QTest>
#include <QAbstractItemModel>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QTreeWidget>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>

#include "comm/remotefs.h"
#include "data/fileareaops.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "data/remotefileops.h"
#include "data/remotefoldersync.h"
#include "ui/breadcrumb.h"
#include "ui/filebrowserdelegate.h"
#include "ui/filepanel.h"
#include "ui/theme.h"

class TestFilePanel : public QObject
{
    Q_OBJECT
private slots:
    void init()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
        QSettings().remove("files/folderViews");
    }
    void configRoundTrip();
    void mixedFolderSelection();
    void managesMissingFiles();
    void remembersViewPerFolder();
    void browsesFoldersBreadcrumbAndSearch();
    void importsLocalFolder();
    void doubleClickActivatesVideo();
    void savesReleasesAndRemoteGonePreserved();
    void folderCountOnlineActionsAndDisconnect();
    void remoteAutoSyncIgnoresOldOptOut();
    void remoteAutoSyncQueuesTheLatestSave();
    void failedRemoteRefreshKeepsUnknownAndRetries();
    void viewToggleFavoriteAndMultiSelect();
    void sortsFilesAndRestoresPreference();
    void areaMenuAccessibleWithFullList();
    void movesFileViaDrop();
    void displaysTagsInListAndGrid();
    void removesFolderWithNestedFilesAndCaches();
    void linksLocalDirectory();
    void linkedFolderUiAndWatcher();
    void linkedFolderEditsRealFiles();
};

namespace {

class SuccessfulUploadFs : public WebDavFs
{
public:
    using WebDavFs::WebDavFs;

    void upload(const QString &, const QString &path) override { emit uploaded(path, {}); }
};

class HeldUploadFs : public WebDavFs
{
public:
    using WebDavFs::WebDavFs;

    void upload(const QString &localFile, const QString &remote) override
    {
        path = remote;
        QFile file(localFile);
        if (file.open(QIODevice::ReadOnly))
            contents = file.readAll();
    }

    QString path;
    QByteArray contents;
};

QListWidgetItem *itemById(QListWidget *list, const QString &id)
{
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->data(FileBrowserDelegate::kIdRole).toString() == id)
            return list->item(i);
    return nullptr;
}

QListWidgetItem *itemByFolder(QListWidget *list, const QString &folder)
{
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->data(FileBrowserDelegate::kIdRole).toString().isEmpty()
            && list->item(i)->data(FileBrowserDelegate::kFolderRole).toString() == folder)
            return list->item(i);
    return nullptr;
}

}  // namespace

// 与文件管理器控件一致：路径面包屑浏览、上下级切换、超长文件夹名窄侧边栏不溢出、扁平搜索与仅看收藏
void TestFilePanel::browsesFoldersBreadcrumbAndSearch()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings().remove("files/view");

    FileStore store;
    const QString rootFolder = store.addFolder(QStringLiteral("录像"));
    const QString child = store.addFolder(
        QStringLiteral("007之国产凌凌漆[国粤多音轨+简繁英字幕].From.Beijing.With.Love.1994.BluRay.1080p.x264"), rootFolder);
    QVERIFY(!child.isEmpty());

    FileEntry fw;
    fw.id = QStringLiteral("fw1");
    fw.name = QStringLiteral("固件");
    fw.path = QStringLiteral("/nonexistent/fw.bin");
    store.add(fw);

    FileEntry clip10;
    clip10.id = QStringLiteral("c10");
    clip10.name = QStringLiteral("第10段");
    clip10.path = QStringLiteral("/nonexistent/10.mp4");
    clip10.folder = rootFolder;
    store.add(clip10);

    FileEntry clip2;
    clip2.id = QStringLiteral("c2");
    clip2.name = QStringLiteral("第2段");
    clip2.path = QStringLiteral("/nonexistent/2.mp4");
    clip2.folder = rootFolder;
    store.add(clip2);

    FileEntry oldVideo;
    oldVideo.id = QStringLiteral("old");
    oldVideo.name = QStringLiteral("From.Beijing.With.Love.1994.BluRay.1080p.x264.mkv");
    oldVideo.path = QStringLiteral("/nonexistent/old.mkv");
    oldVideo.folder = child;
    oldVideo.favorite = true;
    store.add(oldVideo);

    FilePanel panel(&store);
    panel.resize(280, 600);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    auto *path = panel.findChild<Breadcrumb *>();
    QVERIFY(list && path);
    QCOMPARE(list->horizontalScrollBar()->maximum(), 0);
    QCOMPARE(list->count(), 2);
    QVERIFY(itemByFolder(list, rootFolder));
    QVERIFY(itemById(list, QStringLiteral("fw1")));

    // 进入子目录 -> 窄侧边栏下不横向溢出
    emit list->itemActivated(itemByFolder(list, rootFolder));
    QCOMPARE(panel.folder(), rootFolder);
    QCOMPARE(list->count(), 3);
    QCOMPARE(list->item(0)->text(), child.section(QLatin1Char('/'), -1));
    QCOMPARE(list->item(1)->data(FileBrowserDelegate::kIdRole).toString(), QStringLiteral("c2"));  // 自然排序 2 < 10
    QCOMPARE(list->item(2)->data(FileBrowserDelegate::kIdRole).toString(), QStringLiteral("c10"));

    emit list->itemActivated(itemByFolder(list, child));
    QCOMPARE(panel.folder(), child);
    QCoreApplication::processEvents();
    QVERIFY(panel.width() <= 280);
    QCOMPARE(list->horizontalScrollBar()->value(), 0);

    // 面包屑点击返回根
    auto findCrumb = [path](const QString &name) -> QToolButton * {
        for (QToolButton *b : path->findChildren<QToolButton *>())
            if (b->property("role") == QLatin1String("breadcrumb") && b->text() == name)
                return b;
        return nullptr;
    };
    if (QToolButton *parentCrumb = findCrumb(QStringLiteral("录像"))) {
        parentCrumb->click();
        QCOMPARE(panel.folder(), rootFolder);
    }
    QTest::keyClick(list, Qt::Key_Backspace);
    QCOMPARE(panel.folder(), QString());

    // 搜索跨目录扁平展示
    auto *search = panel.findChild<QLineEdit *>();
    QVERIFY(search);
    search->setText(QStringLiteral("BluRay"));
    QCOMPARE(list->count(), 1);
    QCOMPARE(list->item(0)->data(FileBrowserDelegate::kIdRole).toString(), QStringLiteral("old"));
    search->clear();

    // 仅看收藏
    auto *favToggle = panel.findChild<QToolButton *>(QStringLiteral("fileFavoritesToggle"));
    QVERIFY(favToggle);
    favToggle->click();
    QCOMPARE(list->count(), 1);
    QCOMPARE(list->item(0)->data(FileBrowserDelegate::kIdRole).toString(), QStringLiteral("old"));
    favToggle->click();
    QCOMPARE(list->count(), 2);
}

// 导入本机目录：保留子目录、跳过隐藏目录、不重复导入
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
    QCOMPARE(panel.importDirectory(base), 0);
    QCOMPARE(store.count(), 2);
}

// 双击视频发 fileActivated 交给视频播放器；缺失文件提示错误
void TestFilePanel::doubleClickActivatesVideo()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings().setValue("files/view", QStringLiteral("list"));
    const auto cleanup = qScopeGuard([] { QSettings().remove("files/view"); });

    QTemporaryDir dir;
    const QString videoPath = dir.filePath(QStringLiteral("clip.mp4"));
    QFile f(videoPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("video");
    f.close();

    FileStore store;
    FileEntry video;
    video.id = QStringLiteral("v1");
    video.name = QStringLiteral("clip");
    video.path = videoPath;
    store.add(video);

    FileEntry missing;
    missing.id = QStringLiteral("m1");
    missing.name = QStringLiteral("lost");
    missing.path = QStringLiteral("/nonexistent/lost.bin");
    store.add(missing);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QSignalSpy spy(&panel, &FilePanel::fileActivated);

    QListWidgetItem *vItem = itemById(list, QStringLiteral("v1"));
    QVERIFY(vItem);
    const QPoint vCenter = list->visualItemRect(vItem).center() - QPoint(40, 0);
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, vCenter);
    QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, vCenter);
    QCOMPARE(spy.size(), 1);
    QCOMPARE(spy.first().first().toString(), QStringLiteral("v1"));

    QListWidgetItem *mItem = itemById(list, QStringLiteral("m1"));
    QVERIFY(mItem);
    emit list->itemActivated(mItem);
    QCOMPARE(spy.size(), 1);
}

// 在线文件列表与方格点击绿色勾释放本机副本；remoteGone 显示「云端已删除」且 hide/show 后保留
void TestFilePanel::savesReleasesAndRemoteGonePreserved()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));

    for (const QString &mode : {QStringLiteral("list"), QStringLiteral("grid")}) {
        QSettings().setValue("files/view", mode);
        const RemoteRef ref{QStringLiteral("c1"), QStringLiteral("/视频/a.mp4")};
        const QString cache = RemoteConnectionStore::cachePath(ref);
        QVERIFY(QDir().mkpath(QFileInfo(cache).absolutePath()));
        QFile file(cache);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("video");
        file.close();

        FileStore store;
        const QString nas = store.addFolder(QStringLiteral("NAS"));
        store.setFolderRemote(nas, QStringLiteral("c1:/"));
        FileEntry entry;
        entry.id = QStringLiteral("r1");
        entry.name = QStringLiteral("a");
        entry.path = cache;
        entry.remote = ref.toString();
        entry.folder = nas;
        store.add(entry);

        FilePanel panel(&store);
        panel.resize(340, 420);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.openFolder(nas);
        auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
        QListWidgetItem *item = itemById(list, QStringLiteral("r1"));
        QVERIFY(item);
        QCOMPARE(item->data(FileBrowserDelegate::kSaveRole).toInt(), int(FileBrowserDelegate::Saved));

        const QRect btnRect = FileBrowserDelegate::saveIconRect(panel.view(), list->visualItemRect(item));
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, btnRect.center());
        QVERIFY(!QFileInfo::exists(cache));
        QTRY_COMPARE(itemById(list, QStringLiteral("r1"))->data(FileBrowserDelegate::kSaveRole).toInt(),
                     int(FileBrowserDelegate::Unsaved));
    }
    QSettings().remove("files/view");

    QTemporaryDir dir;
    const QString gonePath = dir.filePath(QStringLiteral("d.mp4"));
    QFile goneFile(gonePath);
    QVERIFY(goneFile.open(QIODevice::WriteOnly));
    goneFile.write("edited");
    goneFile.close();

    FileStore store;
    const QString nas = store.addFolder(QStringLiteral("NAS"));
    store.setFolderRemote(nas, QStringLiteral("c1:/"));
    FileEntry gone;
    gone.id = QStringLiteral("g1");
    gone.name = QStringLiteral("d");
    gone.path = gonePath;
    gone.remote = QStringLiteral("c1:/d.mp4");
    gone.remoteGone = true;
    gone.folder = nas;
    store.add(gone);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.openFolder(nas);
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QListWidgetItem *item = itemById(list, QStringLiteral("g1"));
    QVERIFY(item);
    QCOMPARE(item->data(FileBrowserDelegate::kSaveRole).toInt(), int(FileBrowserDelegate::RemoteGone));
    QCOMPARE(item->data(FileBrowserDelegate::kMetaRole).toString(), QStringLiteral("云端已删除"));

    panel.hide();
    QCoreApplication::processEvents();
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QCoreApplication::processEvents();
    QCOMPARE(itemById(list, QStringLiteral("g1"))->data(FileBrowserDelegate::kMetaRole).toString(), QStringLiteral("云端已删除"));
}

// 文件夹计数、当前在线文件夹「全部保存 / 释放本机副本」、断开在线文件夹
void TestFilePanel::folderCountOnlineActionsAndDisconnect()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));

    FileStore store;
    const QString top = store.addFolder(QStringLiteral("视频"));
    const QString sub = store.addFolder(QStringLiteral("第一季"), top);
    const QString fresh = store.addFolder(QStringLiteral("新建"), top);
    store.setFolderRemote(top, QStringLiteral("c9:/视频"));
    store.setFolderRemote(sub, QStringLiteral("c9:/视频/第一季"));
    store.setFolderRemote(fresh, QStringLiteral("c9:/视频/新建"));

    const QStringList paths{QStringLiteral("/视频/a.mp4"), QStringLiteral("/视频/第一季/b.mp4")};
    QStringList caches;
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
    FileEntry mine;
    mine.id = QStringLiteral("local1");
    mine.name = QStringLiteral("mine");
    mine.path = QStringLiteral("/nonexistent/mine.bin");
    mine.folder = top;
    store.add(mine);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));

    QCOMPARE(itemByFolder(list, top)->data(FileBrowserDelegate::kMetaRole).toString(), QStringLiteral("4 项"));
    QVERIFY(itemByFolder(list, top)->data(FileBrowserDelegate::kOnlineFolderRole).toBool());

    panel.openFolder(top);
    QCOMPARE(itemByFolder(list, sub)->data(FileBrowserDelegate::kMetaRole).toString(), QStringLiteral("1 项"));
    QVERIFY(itemByFolder(list, fresh)->data(FileBrowserDelegate::kMetaRole).toString().isEmpty());  // 未读过的空在线文件夹不写 0

    // 导航栏上的保存开关释放整个文件夹的副本
    auto *folderSave = panel.findChild<QToolButton *>(QStringLiteral("saveFolderLocally"));
    QVERIFY(folderSave && folderSave->isVisible());
    QVERIFY(folderSave->property("saved").toBool());
    QTimer::singleShot(0, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->button(QMessageBox::Yes)->click();
    });
    folderSave->click();
    for (const QString &cache : caches)
        QVERIFY(!QFileInfo::exists(cache));
    QTRY_VERIFY(!folderSave->property("saved").toBool());

    // 导航栏 ⋯ 菜单「断开在线文件夹…」
    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    QVERIFY(more && more->isVisible());
    QVERIFY(more->menu());
    emit more->menu()->aboutToShow();
    auto *disconnectAction = more->menu()->findChild<QAction *>(QStringLiteral("disconnectRemoteFolder"));
    QVERIFY(disconnectAction);
    QTimer::singleShot(0, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        for (QAbstractButton *b : box->buttons())
            if (b->text() == QStringLiteral("断开"))
                b->click();
    });
    disconnectAction->trigger();
    QVERIFY(!store.folders().contains(top));
    QVERIFY(!store.folders().contains(sub));
    QCOMPARE(store.count(), 1);
    QCOMPARE(store.at(0).name, QStringLiteral("mine"));
    QVERIFY(store.at(0).folder.isEmpty());
}

// 在线文件夹首次读取失败：保持未知计数(不写成 0 项)，不进 30 秒冷却，恢复后可立即非手动重试
void TestFilePanel::failedRemoteRefreshKeepsUnknownAndRetries()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));

    bool allowSuccess = false;
    int requests = 0;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        QTcpSocket *s = server.nextPendingConnection();
        auto *buf = new QByteArray;
        QObject::connect(s, &QTcpSocket::readyRead, s, [s, buf, &allowSuccess, &requests] {
            buf->append(s->readAll());
            if (!buf->contains("\r\n\r\n"))
                return;
            ++requests;
            if (allowSuccess) {
                const QByteArray body =
                    "<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\">"
                    "<d:response><d:href>/dav/</d:href><d:propstat><d:prop>"
                    "<d:resourcetype><d:collection/></d:resourcetype>"
                    "</d:prop></d:propstat></d:response></d:multistatus>";
                s->write("HTTP/1.1 207 Multi-Status\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
            } else {
                s->write("HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            }
            s->disconnectFromHost();
            buf->clear();
        });
        QObject::connect(s, &QTcpSocket::disconnected, s, [s, buf] {
            delete buf;
            s->deleteLater();
        });
    });

    RemoteConnectionStore conns;
    const QString cid = conns.save(
        {QString(), QStringLiteral("webdav"), QStringLiteral("测试DAV"),
         QStringLiteral("http://127.0.0.1:%1/dav/").arg(server.serverPort()), QStringLiteral("u"), QString()},
        QStringLiteral("p"));
    QVERIFY(!cid.isEmpty());

    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("云端"));
    store.setFolderRemote(folder, cid + QStringLiteral(":/"));

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(itemByFolder(list, folder)->data(FileBrowserDelegate::kMetaRole).toString().isEmpty());

    panel.openFolder(folder);
    QTRY_VERIFY([&panel] {
        for (QLabel *label : panel.findChildren<QLabel *>())
            if (label->property("role").toString() == QLatin1String("hintError")
                && label->text().contains(QStringLiteral("读取失败")))
                return true;
        return false;
    }());

    panel.openFolder(QString());
    QListWidgetItem *failedItem = itemByFolder(list, folder);
    QVERIFY(failedItem);
    QVERIFY(failedItem->data(FileBrowserDelegate::kSyncErrorRole).toBool());

    allowSuccess = true;
    RemoteFolderSync *retry = panel.refreshRemoteFolder(folder, false);
    QVERIFY(retry != nullptr);
    QTRY_VERIFY(itemByFolder(list, folder)
                && !itemByFolder(list, folder)->data(FileBrowserDelegate::kSyncErrorRole).toBool()
                && itemByFolder(list, folder)->data(FileBrowserDelegate::kMetaRole).toString() == QStringLiteral("0 项"));

    // 刚读过：自动刷新 30 秒内不再读；但在线文件夹里刚上传过东西要马上重读
    QTRY_VERIFY(panel.refreshRemoteFolder(folder, false) == nullptr);
    const int before = requests;
    panel.rereadAfterChange(folder);
    QTRY_COMPARE(requests, before + 1);
    // 正在读时又改了：读完再读一次
    panel.rereadAfterChange(folder);
    QTRY_COMPARE(requests, before + 2);
    QTest::qWait(300);
    QCOMPARE(requests, before + 2);

    conns.remove(cid);
}

void TestFilePanel::remoteAutoSyncIgnoresOldOptOut()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings settings;
    const QString key = QStringLiteral("files/autoSyncRemote");
    const QVariant previous = settings.value(key);
    const auto restore = qScopeGuard([&] {
        if (previous.isValid())
            settings.setValue(key, previous);
        else
            settings.remove(key);
    });
    settings.setValue(key, false);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile copy(dir.filePath(QStringLiteral("saved.txt")));
    QVERIFY(copy.open(QIODevice::WriteOnly));
    QCOMPARE(copy.write("original"), qint64(8));
    copy.close();

    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("Online"));
    store.setFolderRemote(folder, QStringLiteral("test-auto-sync:/online"));
    FileEntry entry;
    entry.name = QStringLiteral("saved.txt");
    entry.path = copy.fileName();
    entry.folder = folder;
    entry.remote = QStringLiteral("test-auto-sync:/online/saved.txt");
    entry.markSaved();
    store.add(entry);
    FilePanel panel(&store);
    panel.remoteOps()->setFsFactoryForTesting([](const QString &, QObject *parent) {
        return new SuccessfulUploadFs(QString(), QString(), QString(), parent);
    });
    panel.openFolder(folder);
    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    QVERIFY(more && more->menu());
    emit more->menu()->aboutToShow();
    QVERIFY(!more->menu()->findChild<QAction *>(QStringLiteral("autoSyncRemote")));

    QVERIFY(copy.open(QIODevice::WriteOnly));
    QCOMPARE(copy.write("updated"), qint64(7));
    QVERIFY(copy.flush());
    QVERIFY(copy.setFileTime(QDateTime::fromMSecsSinceEpoch(entry.savedAt).addSecs(5),
                             QFileDevice::FileModificationTime));
    copy.close();
    QVERIFY(store.at(0).localCopyModified());
    QTRY_VERIFY(!store.at(0).localCopyModified());
}

void TestFilePanel::remoteAutoSyncQueuesTheLatestSave()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("saved.txt"));
    const auto originalTime = QDateTime::currentDateTime().addSecs(-10);
    const auto writeCopy = [&](const QByteArray &contents, qint64 offset) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size() && file.flush()
               && file.setFileTime(originalTime.addMSecs(offset), QFileDevice::FileModificationTime);
    };
    QVERIFY(writeCopy("original", 0));

    FileStore store;
    FileEntry entry;
    entry.name = QStringLiteral("saved.txt");
    entry.path = path;
    entry.folder = store.addFolder(QStringLiteral("Online"));
    store.setFolderRemote(entry.folder, QStringLiteral("test-auto-sync:/online"));
    entry.remote = QStringLiteral("test-auto-sync:/online/saved.txt");
    entry.markSaved();
    const QString id = store.add(entry);
    FilePanel panel(&store);
    int uploads = 0;
    QPointer<HeldUploadFs> active;
    panel.remoteOps()->setFsFactoryForTesting([&](const QString &, QObject *parent) {
        ++uploads;
        auto *fs = new HeldUploadFs(QString(), QString(), QString(), parent);
        active = fs;
        return fs;
    });

    using Sync = FileEntry::SyncState;
    QVERIFY(writeCopy("first", 500));
    QTRY_COMPARE(store.at(0).syncState, Sync::Pending);
    QTRY_COMPARE(uploads, 1);
    QCOMPARE(store.at(0).syncState, Sync::Uploading);
    QCOMPARE(active->contents, QByteArray("first"));
    const qint64 firstVersion = QFileInfo(path).lastModified().toMSecsSinceEpoch();

    QVERIFY(writeCopy("second", 1000));
    QTest::qWait(1700);
    QCOMPARE(uploads, 1);
    emit active->uploaded(active->path, {});
    QCOMPARE(store.at(0).savedAt, firstVersion);
    QCOMPARE(store.at(0).syncState, Sync::Pending);
    QVERIFY(store.at(0).localCopyModified());
    QTRY_COMPARE(uploads, 2);
    QCOMPARE(active->contents, QByteArray("second"));

    emit active->uploaded(active->path, QStringLiteral("temporary failure"));
    QCOMPARE(store.at(0).syncState, Sync::Failed);
    QVERIFY(store.at(0).localCopyModified());
    panel.uploadToCloud(id);
    QCOMPARE(uploads, 3);
    QCOMPARE(active->contents, QByteArray("second"));
    emit active->uploaded(active->path, {});
    QCOMPARE(store.at(0).syncState, Sync::Idle);
    QVERIFY(!store.at(0).localCopyModified());
}

void TestFilePanel::sortsFilesAndRestoresPreference()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings settings;
    settings.remove("files/sortBy");
    settings.remove("files/sortDescending");
    const auto cleanup = qScopeGuard([&] {
        settings.remove("files/sortBy");
        settings.remove("files/sortDescending");
    });
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("Folder"));
    const QDateTime old = QDateTime::fromSecsSinceEpoch(1735732800);
    const auto addLocal = [&](const QString &name, int bytes, const QDateTime &modified) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray(bytes, 'x')) != bytes || !file.flush()
            || !file.setFileTime(modified, QFileDevice::FileModificationTime))
            return false;
        FileEntry entry;
        entry.name = name;
        entry.path = file.fileName();
        store.add(entry);
        return true;
    };
    QVERIFY(addLocal(QStringLiteral("file10.txt"), 64, old));
    QVERIFY(addLocal(QStringLiteral("file2.bin"), 16, old.addDays(2)));
    FileEntry missing;
    missing.name = QStringLiteral("missing.dat");
    missing.path = dir.filePath(missing.name);
    store.add(missing);
    RemoteItem remote{QStringLiteral("online.dat"), QStringLiteral("/data/online.dat"), false, 32, old.addDays(1)};
    QCOMPARE(RemoteFolderSync::apply(&store, {}, QStringLiteral("conn"), QStringLiteral("/data"), {remote}), 1);

    FilePanel panel(&store);
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    auto *button = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    QVERIFY(list && button && button->menu());
    QVERIFY(!panel.findChild<QToolButton *>(QStringLiteral("fileSortButton")));
    const auto orderOf = [](QListWidget *items) {
        QStringList order;
        for (int i = 0; i < items->count(); ++i)
            order.append(items->item(i)->text());
        return order;
    };
    const auto choose = [&](const char *id) {
        emit button->menu()->aboutToShow();
        auto *action = button->menu()->findChild<QAction *>(QString::fromLatin1(id));
        QVERIFY(action);
        action->trigger();
    };
    QCOMPARE(orderOf(list), (QStringList{folder, "file2.bin", "file10.txt", "missing.dat", "online"}));
    choose("fileSortSize");
    QCOMPARE(orderOf(list), (QStringList{folder, "file2.bin", "online", "file10.txt", "missing.dat"}));
    choose("fileSortDescending");
    QCOMPARE(orderOf(list), (QStringList{folder, "file10.txt", "online", "file2.bin", "missing.dat"}));
    choose("fileSortModified");
    QCOMPARE(orderOf(list), (QStringList{folder, "file2.bin", "online", "file10.txt", "missing.dat"}));
    choose("fileSortType");
    QCOMPARE(orderOf(list), (QStringList{folder, "file10.txt", "online", "missing.dat", "file2.bin"}));

    FilePanel reopened(&store);
    auto *reopenedList = reopened.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(reopenedList);
    QCOMPARE(orderOf(reopenedList), orderOf(list));

    choose("fileSortSize");
    remote.size = 128;
    QCOMPARE(RemoteFolderSync::apply(&store, {}, QStringLiteral("conn"), QStringLiteral("/data"), {remote}), 0);
    choose("fileSortAscending");
    QCOMPARE(orderOf(list), (QStringList{folder, "file2.bin", "file10.txt", "online", "missing.dat"}));
}

void TestFilePanel::areaMenuAccessibleWithFullList()
{
    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("Firmware"));
    QList<FileEntry> files;
    for (int i = 0; i < 60; ++i) {
        FileEntry entry;
        entry.name = QStringLiteral("fw%1.bin").arg(i);
        entry.path = QStringLiteral("/nonexistent/") + entry.name;
        entry.folder = folder;
        files.append(entry);
    }
    store.addMany(files);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(more && more->isVisible() && more->menu() && list);
    emit more->menu()->aboutToShow();
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("newAreaFolder")));
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("fileSortName")));

    panel.openFolder(folder);
    QTRY_VERIFY(list->verticalScrollBar()->maximum() > 0);
    QCOMPARE(list->count(), 60);
    bool opened = false;
    bool hasActions = false;
    QTimer::singleShot(0, more, [&] {
        auto *menu = more->menu();
        opened = menu->isVisible();
        hasActions = menu->findChild<QAction *>(QStringLiteral("fileSortName"))
                     && menu->findChild<QAction *>(QStringLiteral("selectFiles"));
        menu->hide();
    });
    more->showMenu();
    QVERIFY(opened && hasActions);
    QCOMPARE(more->menu()->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly).size(), 1);

    panel.openFolder(QString());
    emit more->menu()->aboutToShow();
    QVERIFY(more->isVisible());
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("newAreaFolder")));
    QCOMPARE(more->menu()->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly).size(), 1);
}

void TestFilePanel::mixedFolderSelection()
{
    FileStore store;
    store.addFolder("A");
    store.addFolder("A2");
    store.addFolder("Target");
    FileEntry file;
    file.id = file.name = "nested";
    file.folder = "A/sub";
    file.tags = QStringList{"tag"};
    store.add(file);
    file.id = file.name = "single";
    file.folder.clear();
    store.add(file);
    FilePanel panel(&store);
    panel.resize(420, 480);
    panel.show();
    auto *list = panel.findChild<QListWidget *>("fileBrowserList");
    auto *all = panel.findChild<QPushButton *>("selectAllFiles");
    auto *move = panel.findChild<QPushButton *>("moveSelectedFiles");
    auto *del = panel.findChild<QPushButton *>("deleteSelectedFiles");
    auto *checksum = panel.findChild<QPushButton *>("checksumSelectedFiles");
    QVERIFY(list && all && move && del && checksum);
    QVERIFY(itemByFolder(list, "A") && itemById(list, "single"));
    itemByFolder(list, "A")->setSelected(true);
    itemById(list, "single")->setSelected(true);
    QCOMPARE(del->text(), QStringLiteral("删除 2 个"));
    QCOMPARE(all->text(), QStringLiteral("全选"));
    all->click();
    QCOMPARE(list->selectedItems().size(), 4);
    all->click();
    QCOMPARE(list->selectedItems().size(), 0);
    itemByFolder(list, "A")->setSelected(true);
    itemById(list, "single")->setSelected(true);
    panel.openFolder({});
    QCOMPARE(list->selectedItems().size(), 2);
    QSignalSpy requested(&panel, &FilePanel::checksumFilesRequested);
    checksum->click();
    QCOMPARE(requested.count(), 1);
    auto files = requested.first().first().toStringList();
    files.sort();
    QCOMPARE(files, (QStringList{"nested", "single"}));

    QMenu moveMenu;
    QVERIFY(panel.populateMoveMenu(&moveMenu));
    QAction *target = nullptr;
    for (auto *action : moveMenu.actions()) {
        const QString path = action->data().toString();
        QVERIFY(path != "A" && path != "A/sub");
        if (path == "Target")
            target = action;
    }
    QVERIFY(target);
    target->trigger();
    QCOMPARE(store.at(0).folder, QStringLiteral("Target/A/sub"));
    QCOMPARE(store.at(0).tags, QStringList{"tag"});
    QCOMPARE(store.at(1).folder, QStringLiteral("Target"));
    panel.openFolder("Target");
    all->click();
    QCOMPARE(list->selectedItems().size(), 2);
    QTimer::singleShot(0, &panel, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        for (auto *button : box->buttons())
            if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                button->click();
                return;
            }
        box->reject();
    });
    del->click();
    QCOMPARE(store.count(), 0);
    QVERIFY(!store.folders().contains("Target/A"));
    QVERIFY(!store.folders().contains("Target/A/sub"));
    QVERIFY(store.folders().contains("Target"));
    QVERIFY(store.folders().contains("A2"));

    // 只剩空文件夹仍可进入多选。
    panel.openFolder({});
    auto *more = panel.findChild<QToolButton *>("folderMoreButton");
    emit more->menu()->aboutToShow();
    auto *select = more->menu()->findChild<QAction *>("selectFiles");
    QVERIFY(select);
    select->trigger();
    all->click();
    QCOMPARE(list->selectedItems().size(), 2);
    QCOMPARE(del->text(), QStringLiteral("删除 2 个"));
}

void TestFilePanel::managesMissingFiles()
{
    const bool nativeDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([nativeDisabled] {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDisabled);
    });
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FileStore store;
    FileEntry file;
    file.tags = QStringList{"tag"};
    file.favorite = true;
    for (const auto &name : {"a.bin", "b.bin", "c.bin", "d.bin"}) {
        file.name = name;
        file.path = dir.filePath(QStringLiteral("old/") + name);
        file.id = name;
        store.add(file);
    }
    file.id = "cloud";
    file.remote = "c1:/cloud.bin";
    store.add(file);
    file.id = "linked";
    file.remote.clear();
    file.folder = "Mirror";
    store.setFolderLocalPath(file.folder, dir.filePath("offline"));
    store.add(file);
    FilePanel panel(&store);
    panel.show();
    QVERIFY(!panel.findChild<QPushButton *>("findMissingFiles"));
    auto *more = panel.findChild<QToolButton *>("folderMoreButton");
    QVERIFY(more && more->menu());
    emit more->menu()->aboutToShow();
    auto *action = more->menu()->findChild<QAction *>("showMissingFiles");
    QVERIFY(action);
    action->trigger();
    auto *tree = panel.findChild<QTreeWidget *>("missingFileList");
    auto *find = panel.findChild<QPushButton *>("findMissingFiles");
    auto *remove = panel.findChild<QPushButton *>("removeMissingFiles");
    QVERIFY(tree && find && remove);
    QCOMPARE(tree->topLevelItemCount(), 4);
    QVERIFY(!remove->isEnabled());
    for (int i = 0; i < 3; ++i) {
        QFile target(dir.filePath(tree->topLevelItem(i)->text(0)));
        QVERIFY(target.open(QIODevice::WriteOnly));
        if (i < 2)
            tree->topLevelItem(i)->setSelected(true);
    }
    QTimer::singleShot(0, &panel, [&] {
        auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        QVERIFY(picker);
        picker->setDirectory(dir.path());
        QTimer::singleShot(3000, picker, &QDialog::reject);
        QMetaObject::invokeMethod(picker, "accept");
    });
    find->click();
    QTRY_COMPARE(tree->topLevelItemCount(), 2);
    for (const auto &id : {"a.bin", "b.bin"}) {
        QVERIFY(store.indexOf(id) >= 0);
        const auto &entry = store.at(store.indexOf(id));
        QCOMPARE(entry.path, dir.filePath(id));
        QVERIFY(entry.favorite);
        QCOMPARE(entry.tags, QStringList{"tag"});
    }
    tree->selectAll();
    // 用户确认前 d.bin 已在原位置恢复，必须跳过它。
    QVERIFY(QDir(dir.path()).mkdir("old"));
    QFile restored(dir.filePath("old/d.bin"));
    QVERIFY(restored.open(QIODevice::WriteOnly));
    restored.close();
    QTimer::singleShot(0, &panel, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        box->button(QMessageBox::Yes)->click();
    });
    remove->click();
    QCOMPARE(store.indexOf("c.bin"), -1);
    QVERIFY(store.indexOf("d.bin") >= 0);
    QVERIFY(QFileInfo::exists(restored.fileName()));
    QVERIFY(QFileInfo::exists(dir.filePath("c.bin")));
    QCOMPARE(tree->topLevelItemCount(), 0);
}

void TestFilePanel::configRoundTrip()
{
    using View = FilePanel::View;
    FileStore store;
    FileEntry file;
    file.name = "sample.bin";
    file.path = "/tmp/sample.bin";
    file.folder = store.addFolder("docs");
    file.tags = {"tag"};
    store.add(file);
    FilePanel panel(&store);
    panel.openFolder(file.folder);
    const auto view = panel.view() == View::Grid ? View::List : View::Grid;
    panel.setView(view);
    const auto config = panel.exportConfig(false);
    QSettings().remove("files/folderViews");
    FileStore restored;
    FilePanel target(&restored);
    target.importConfig(config);
    QCOMPARE(restored.toJson(), store.toJson());
    target.openFolder(file.folder);
    QCOMPARE(target.view(), view);
}

void TestFilePanel::remembersViewPerFolder()
{
    using View = FilePanel::View;
    QSettings().setValue("files/view", QStringLiteral("list"));
    const auto cleanup = qScopeGuard([] {
        QSettings().remove("files/view");
        QSettings().remove("files/folderViews");
    });
    FileStore store;
    const auto a = store.addFolder("甲");
    const auto b = store.addFolder("乙");
    const auto child = store.addFolder("固件", a);
    const auto other = store.addFolder("固件", b);
    {
        FilePanel panel(&store);
        auto *grid = panel.findChild<QToolButton *>("fileViewGrid");
        auto *list = panel.findChild<QToolButton *>("fileViewList");
        auto *favorite = panel.findChild<QToolButton *>("fileFavoritesToggle");
        auto *search = panel.findChild<QLineEdit *>();
        auto *browser = panel.findChild<QListWidget *>("fileBrowserList");
        QVERIFY(grid && list && favorite && search && browser);
        QCOMPARE(panel.view(), View::List);
        grid->click();
        panel.openFolder(a);
        QCOMPARE(panel.view(), View::List);
        panel.openFolder(child);
        grid->click();
        grid->click();
        QVERIFY(grid->isChecked() && !list->isChecked());
        panel.openFolder(other);
        QVERIFY(list->isChecked() && !grid->isChecked());
        QCOMPARE(browser->viewMode(), QListView::ListMode);
        panel.openFolder(child);
        QCOMPARE(browser->viewMode(), QListView::IconMode);
        favorite->click();
        QCOMPARE(panel.view(), View::List);
        favorite->click();
        QCOMPARE(panel.view(), View::Grid);
        panel.openFolder(a);
        search->setText("固件");
        grid->click();
        search->clear();
        QCOMPARE(panel.view(), View::List);
    }
    QSettings().sync();
    FilePanel restored(&store);
    QCOMPARE(restored.view(), View::Grid);
    restored.openFolder(child);
    QCOMPARE(restored.view(), View::Grid);
    restored.openFolder(other);
    QCOMPARE(restored.view(), View::List);
    restored.openFolder(a);
    QCOMPARE(restored.view(), View::List);
    QCOMPARE(QSettings().value("files/view").toString(), QStringLiteral("list"));
}

void TestFilePanel::viewToggleFavoriteAndMultiSelect()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings().remove("files/view");

    FileStore store;
    FileEntry e1;
    e1.id = QStringLiteral("g1");
    e1.name = QStringLiteral("one");
    e1.path = QStringLiteral("/nonexistent/one.bin");
    FileEntry e2;
    e2.id = QStringLiteral("g2");
    e2.name = QStringLiteral("two");
    e2.path = QStringLiteral("/nonexistent/two.bin");
    store.add(e1);
    store.add(e2);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QCOMPARE(panel.view(), FilePanel::View::Grid);

    auto *listBtn = panel.findChild<QToolButton *>(QStringLiteral("fileViewList"));
    auto *gridBtn = panel.findChild<QToolButton *>(QStringLiteral("fileViewGrid"));
    QVERIFY(listBtn && gridBtn);
    listBtn->click();
    QCOMPARE(panel.view(), FilePanel::View::List);
    QCOMPARE(FilePanel(&store).view(), FilePanel::View::List);
    gridBtn->click();
    QCOMPARE(panel.view(), FilePanel::View::Grid);
    QCOMPARE(FilePanel(&store).view(), FilePanel::View::Grid);

    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QListWidgetItem *it1 = itemById(list, QStringLiteral("g1"));
    QListWidgetItem *it2 = itemById(list, QStringLiteral("g2"));
    QVERIFY(it1 && it2);
    store.setFavorite(QStringLiteral("g1"), true);
    QVERIFY(it1->data(FileBrowserDelegate::kFavoriteRole).toBool());
    QVERIFY(!it2->data(FileBrowserDelegate::kFavoriteRole).toBool());

    // Ctrl+点击进入多选并继续选择
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, list->visualItemRect(it1).center());
    QCoreApplication::processEvents();
    QVERIFY(it1->isSelected());
    auto *selectAll = panel.findChild<QPushButton *>(QStringLiteral("selectAllFiles"));
    QVERIFY(selectAll && selectAll->isVisible());
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualItemRect(it2).center());
    QCoreApplication::processEvents();
    QVERIFY(it1->isSelected() && it2->isSelected());

    selectAll->click();  // 全不选
    QVERIFY(!it1->isSelected() && !it2->isSelected());
    selectAll->click();  // 全选
    QVERIFY(it1->isSelected() && it2->isSelected());

    FilePanel again(&store);
    QCOMPARE(again.view(), FilePanel::View::Grid);
    QSettings().remove("files/view");
}

// 拖放内部文件到文件夹项：文件挪入目标文件夹
void TestFilePanel::movesFileViaDrop()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings().remove("files/view");
    const auto cleanup = qScopeGuard([] { QSettings().remove("files/view"); });

    FileStore store;
    const QString target = store.addFolder(QStringLiteral("目标"));
    FileEntry e;
    e.id = QStringLiteral("d1");
    e.name = QStringLiteral("拖我");
    e.path = QStringLiteral("/nonexistent/a.bin");
    store.add(e);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QCOMPARE(panel.view(), FilePanel::View::Grid);
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QVERIFY(list->viewport()->acceptDrops());
    QListWidgetItem *folderItem = itemByFolder(list, target);
    QVERIFY(folderItem);

    QMimeData mime;
    mime.setData(QByteArrayLiteral("application/x-velix-file-id"), QByteArrayLiteral("d1"));
    const QPoint dropPos = list->visualItemRect(folderItem).center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    QDragEnterEvent enter(QPointF(dropPos), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
#else
    QDragEnterEvent enter(dropPos, Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
#endif
    QCoreApplication::sendEvent(list->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(QPointF(dropPos), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &drop);
    QTRY_COMPARE(store.at(0).folder, target);

    panel.setView(FilePanel::View::List);
    QVERIFY(list->viewport()->acceptDrops());
    panel.setView(FilePanel::View::Grid);
    QVERIFY(list->viewport()->acceptDrops());
}

// 文件标签同时在方格和列表视图里写入 kTagsRole 并绘制成小方块
void TestFilePanel::displaysTagsInListAndGrid()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QSettings().remove("files/view");
    const auto cleanup = qScopeGuard([] { QSettings().remove("files/view"); });

    QTemporaryDir dir;
    const QString binPath = dir.filePath(QStringLiteral("app.bin"));
    QFile f(binPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("firmware");
    f.close();

    FileStore store;
    FileEntry tagged;
    tagged.id = QStringLiteral("t1");
    tagged.name = QStringLiteral("app.bin");
    tagged.path = binPath;
    tagged.tags = {QStringLiteral("0x1234"), QStringLiteral("Flash"), QStringLiteral("CRC-A1B2C3")};
    store.add(tagged);

    FileEntry plain;
    plain.id = QStringLiteral("t2");
    plain.name = QStringLiteral("plain.bin");
    plain.path = binPath;
    store.add(plain);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    QListWidgetItem *tItem = itemById(list, QStringLiteral("t1"));
    QListWidgetItem *pItem = itemById(list, QStringLiteral("t2"));
    QVERIFY(tItem && pItem);
    QCOMPARE(tItem->data(FileBrowserDelegate::kTagsRole).toStringList(), tagged.tags);
    QVERIFY(pItem->data(FileBrowserDelegate::kTagsRole).toStringList().isEmpty());

    // 方格与列表视图下实际绘制(包含窄宽度下 +N 折叠分支)
    const QPixmap gridShot = panel.grab();
    QVERIFY(!gridShot.isNull());
    panel.setView(FilePanel::View::List);
    QCoreApplication::processEvents();
    QCOMPARE(list->visualItemRect(tItem).height(), list->visualItemRect(pItem).height());
    const QPixmap listShot = panel.grab();
    QVERIFY(!listShot.isNull());
    if (qEnvironmentVariableIsSet("VELIX_SCREENSHOT")) {
        const QString out = qEnvironmentVariable("VELIX_SCREENSHOT");
        gridShot.save(out + QStringLiteral("/filepanel_tags_grid.png"));
        listShot.save(out + QStringLiteral("/filepanel_tags_list.png"));
    }
    const QPersistentModelIndex originalRow(list->model()->index(list->row(tItem), 0));
    QSignalSpy rowsRemoved(list->model(), &QAbstractItemModel::rowsRemoved);
    list->setCurrentItem(tItem);
    const QStringList newTags{QStringLiteral("NewTag")};
    store.setTags(store.indexOf(tagged.id), newTags);
    QCoreApplication::processEvents();
    QVERIFY(originalRow.isValid());
    QCOMPARE(rowsRemoved.size(), 0);
    QCOMPARE(list->currentItem(), tItem);
    QCOMPARE(tItem->data(FileBrowserDelegate::kTagsRole).toStringList(), newTags);
    QVERIFY(tItem->toolTip().contains(QStringLiteral("NewTag")));
    QVERIFY(!tItem->toolTip().contains(QStringLiteral("CRC-A1B2C3")));
}

// 删除普通文件夹时，连同子文件夹和其中的文件条目一起从文件区移除，不放回未分类；电脑原文件不动，在线缓存清理
void TestFilePanel::removesFolderWithNestedFilesAndCaches()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));

    QTemporaryDir dir;
    const QString localPath = dir.filePath(QStringLiteral("fw.bin"));
    QFile localFile(localPath);
    QVERIFY(localFile.open(QIODevice::WriteOnly));
    localFile.write("fw");
    localFile.close();

    const RemoteRef ref{QStringLiteral("c9"), QStringLiteral("/pkg/online.bin")};
    const QString cachePath = RemoteConnectionStore::cachePath(ref);
    QVERIFY(QDir().mkpath(QFileInfo(cachePath).absolutePath()));
    QFile cacheFile(cachePath);
    QVERIFY(cacheFile.open(QIODevice::WriteOnly));
    cacheFile.write("cached");
    cacheFile.close();

    FileStore store;
    const QString top = store.addFolder(QStringLiteral("固件包"));
    const QString sub = store.addFolder(QStringLiteral("子目录"), top);

    FileEntry inTop;
    inTop.id = QStringLiteral("f1");
    inTop.name = QStringLiteral("fw.bin");
    inTop.path = localPath;
    inTop.folder = top;
    store.add(inTop);

    FileEntry inSub;
    inSub.id = QStringLiteral("f2");
    inSub.name = QStringLiteral("online.bin");
    inSub.path = cachePath;
    inSub.remote = ref.toString();
    inSub.folder = sub;
    store.add(inSub);

    FileEntry outside;
    outside.id = QStringLiteral("keep");
    outside.name = QStringLiteral("keep.bin");
    outside.path = localPath;
    store.add(outside);

    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.openFolder(sub);
    panel.setView(FilePanel::View::List);
    panel.openFolder(top);

    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    QVERIFY(more && more->isVisible() && more->menu());
    emit more->menu()->aboutToShow();
    auto *removeAction = more->menu()->findChild<QAction *>(QStringLiteral("removeFolder"));
    QVERIFY(removeAction);

    QTimer::singleShot(0, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        QVERIFY(box);
        for (QAbstractButton *b : box->buttons())
            if (b->text() == QStringLiteral("删除"))
                b->click();
    });
    removeAction->trigger();

    QVERIFY(!store.folders().contains(top));
    QVERIFY(!store.folders().contains(sub));
    store.addFolder("固件包");
    store.addFolder("子目录", top);
    panel.openFolder(sub);
    QCOMPARE(panel.view(), FilePanel::View::Grid);
    QCOMPARE(store.count(), 1);
    QCOMPARE(store.at(0).id, QStringLiteral("keep"));
    QVERIFY(QFileInfo::exists(localPath));    // 电脑原文件不动
    QVERIFY(!QFileInfo::exists(cachePath));   // 无引用的在线缓存副本已清理
}

// 关联本机目录(#14)：扫描子目录、跳过临时文件；增量同步保留标签和显示名；改名带着关联；断开只移除文件区条目
void TestFilePanel::linksLocalDirectory()
{
    QTemporaryDir dir;
    auto write = [&](const QString &rel) {
        QVERIFY(QDir().mkpath(QFileInfo(dir.filePath(rel)).absolutePath()));
        QFile f(dir.filePath(rel));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(rel.toUtf8());  // 内容各不相同(大小不同，同步时不会被当成改名)
    };
    write(QStringLiteral("a.bin"));
    write(QStringLiteral("sub/b.hex"));
    write(QStringLiteral("sub/deep/c.bin"));
    write(QStringLiteral(".DS_Store"));
    write(QStringLiteral("Thumbs.db"));
    write(QStringLiteral("d.part"));
    write(QStringLiteral("e.tmp"));

    FileStore store;
    const QString root = store.addFolder(QStringLiteral("固件"));
    store.setFolderLocalPath(root, dir.path());
    QVERIFY(store.isLinkedFolder(root));
    QVERIFY(!store.syncLinkedFolder(QStringLiteral("没有")).error.isEmpty());

    FileStore::LocalSyncResult r = store.syncLinkedFolder(root);
    QVERIFY(r.error.isEmpty());
    QCOMPARE(r.added, 3);
    QVERIFY(store.folders().contains(QStringLiteral("固件/sub")));
    QVERIFY(store.folders().contains(QStringLiteral("固件/sub/deep")));
    QCOMPARE(store.linkedRoot(QStringLiteral("固件/sub/deep")), root);
    const int b = store.find(QStringLiteral("b.hex"));
    QVERIFY(b >= 0);
    QCOMPARE(store.at(b).folder, QStringLiteral("固件/sub"));

    // 打标签、改显示名后再同步：保留
    FileEntry entry = store.at(b);
    entry.name = QStringLiteral("主控固件");
    entry.tags = {QStringLiteral("CRC:1234")};
    store.update(b, entry);
    r = store.syncLinkedFolder(QStringLiteral("固件/sub"));
    QCOMPARE(r.added, 0);
    QCOMPARE(r.removed, 0);
    QCOMPARE(store.at(store.indexOf(entry.id)).tags, QStringList{QStringLiteral("CRC:1234")});
    QCOMPARE(store.at(store.indexOf(entry.id)).name, QStringLiteral("主控固件"));

    // 删文件、删子目录、加文件
    QVERIFY(QFile::remove(dir.filePath(QStringLiteral("a.bin"))));
    QVERIFY(QDir(dir.filePath(QStringLiteral("sub/deep"))).removeRecursively());
    write(QStringLiteral("sub/new.bin"));
    r = store.syncLinkedFolder(root);
    QCOMPARE(r.added, 1);
    QCOMPARE(r.removed, 2);
    QVERIFY(!store.folders().contains(QStringLiteral("固件/sub/deep")));
    QCOMPARE(store.count(), 2);

    // 存取、改名带着关联
    FileStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.folderLocalPath(root), QDir::cleanPath(dir.path()));
    QVERIFY(copy.renameFolder(root, QStringLiteral("主控")));
    QCOMPARE(copy.folderLocalPath(QStringLiteral("主控")), QDir::cleanPath(dir.path()));
    QVERIFY(copy.isLinkedFolder(QStringLiteral("主控/sub")));

    // 目录不在了：报错，不动条目
    QTemporaryDir gone;
    const QString gonePath = gone.path();
    gone.remove();
    copy.setFolderLocalPath(QStringLiteral("主控"), gonePath);
    r = copy.syncLinkedFolder(QStringLiteral("主控"));
    QVERIFY(!r.error.isEmpty());
    QCOMPARE(copy.count(), 2);

    // 断开：条目和文件夹都移除，磁盘文件不动
    store.unlinkFolder(root);
    QCOMPARE(store.count(), 0);
    QVERIFY(!store.folders().contains(root));
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("sub/b.hex"))));
}

// 关联本机目录的界面(#14)：关联后带链接角标和真实路径提示，右键只有刷新 / 打开 / 断开；目录变化自动同步
void TestFilePanel::linkedFolderUiAndWatcher()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));

    QTemporaryDir dir;
    auto write = [&](const QString &rel) {
        QVERIFY(QDir().mkpath(QFileInfo(dir.filePath(rel)).absolutePath()));
        QFile f(dir.filePath(rel));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("x");
    };
    write(QStringLiteral("a.bin"));
    write(QStringLiteral("sub/b.bin"));

    FileStore store;
    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));

    const QString folder = panel.linkDirectory(dir.path());
    QVERIFY(!folder.isEmpty());
    QCOMPARE(store.count(), 2);
    QTRY_VERIFY(itemByFolder(list, folder));
    QListWidgetItem *item = itemByFolder(list, folder);
    QVERIFY(item->data(FileBrowserDelegate::kLinkedFolderRole).toBool());
    QVERIFY(item->toolTip().contains(QDir::toNativeSeparators(QDir::cleanPath(dir.path()))));
    // 同一个目录不能关联两次
    QVERIFY(panel.linkDirectory(dir.path()).isEmpty());

    // 关联文件夹里不能再放东西：拖放、挪动都拒绝
    FileEntry outside;
    outside.id = QStringLiteral("out");
    outside.name = QStringLiteral("外部");
    outside.path = QStringLiteral("/nonexistent/x.bin");
    store.add(outside);
    store.moveToFolder(QStringLiteral("out"), folder);
    QVERIFY(store.at(store.indexOf(QStringLiteral("out"))).folder.isEmpty());
    QVERIFY(!store.renameFolder(folder + QStringLiteral("/sub"), QStringLiteral("改名")));

    // 右键菜单
    panel.openFolder(folder);
    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    QVERIFY(more && more->menu());
    emit more->menu()->aboutToShow();
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("refreshLinkedFolder")));
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("unlinkLocalFolder")));
    QVERIFY(!more->menu()->findChild<QAction *>(QStringLiteral("removeFolder")));

    // 磁盘上新加文件：监视到后自动同步
    write(QStringLiteral("c.bin"));
    QTRY_COMPARE_WITH_TIMEOUT(store.count(), 4, 5000);
    QVERIFY(QFile::remove(dir.filePath(QStringLiteral("a.bin"))));
    QTRY_COMPARE_WITH_TIMEOUT(store.count(), 3, 5000);

    // 断开关联
    QTimer::singleShot(0, [] {
        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            box->button(QMessageBox::Yes)->click();
    });
    more->menu()->findChild<QAction *>(QStringLiteral("unlinkLocalFolder"))->trigger();
    QVERIFY(!store.folders().contains(folder));
    QCOMPARE(store.count(), 1);
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("c.bin"))));
}

// 菜单里的动作名(右键菜单弹出来后收集，再关掉)
static QStringList popupActions(QListWidget *list, const QPoint &viewportPos)
{
    QStringList names;
    QTimer::singleShot(0, [&names] {
        if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
            for (QAction *action : menu->actions())
                if (!action->objectName().isEmpty())
                    names.append(action->objectName());
            menu->close();
        }
    });
    emit list->customContextMenuRequested(list->viewport()->mapTo(list, viewportPos));
    return names;
}

static QStringList popupActions(QListWidget *list, QListWidgetItem *item)
{
    return popupActions(list, list->visualItemRect(item).center());
}

// 关联文件夹里的新建、拖入、删除都改电脑上的真实文件
void TestFilePanel::linkedFolderEditsRealFiles()
{
    // CI 的没有交互式桌面，右键菜单 / 修改窗口可能拿不到焦点而一直等
    if (qEnvironmentVariableIsSet("CI"))
        QSKIP("CI 没有稳定窗口焦点，跳过真实文件重命名交互");
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    QStringList trashed;
    FileAreaOps::setTrashForTesting([&](const QString &path) {
        trashed.append(QFileInfo(path).fileName());
        return QFile::remove(path);
    });
    const auto cleanup = qScopeGuard([] { FileAreaOps::setTrashForTesting(nullptr); });

    QTemporaryDir dir;
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("sub"))));
    for (const QString &rel : {QStringLiteral("a.bin"), QStringLiteral("sub/b.bin")}) {
        QFile f(dir.filePath(rel));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("x");
    }
    FileStore store;
    FilePanel panel(&store);
    panel.resize(320, 420);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto *list = panel.findChild<QListWidget *>(QStringLiteral("fileBrowserList"));
    const QString folder = panel.linkDirectory(dir.path());
    QVERIFY(!folder.isEmpty());
    // 跟已关联的目录重叠的不能再关联(同一个文件会出现两次)
    QVERIFY(panel.linkDirectory(dir.filePath(QStringLiteral("sub"))).isEmpty());

    // 子文件夹菜单：能新建、删除
    panel.openFolder(folder + QStringLiteral("/sub"));
    auto *more = panel.findChild<QToolButton *>(QStringLiteral("folderMoreButton"));
    emit more->menu()->aboutToShow();
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("newSourceFolder")));
    QVERIFY(more->menu()->findChild<QAction *>(QStringLiteral("removeFolder")));

    // 文件菜单：重命名、删除(不是「从文件区移除」)
    panel.openFolder(folder);
    QTRY_VERIFY(list->count() >= 2);
    QListWidgetItem *fileItem = nullptr;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->text().contains(QStringLiteral("a.bin")))
            fileItem = list->item(i);
    QVERIFY(fileItem);
    const QStringList actions = popupActions(list, fileItem);
    QVERIFY2(actions.contains(QStringLiteral("renameSourceFile")), qPrintable(actions.join(',')));
    QVERIFY(actions.contains(QStringLiteral("deleteSourceFile")));

    // 「修改…」窗口里改名称：电脑上的文件一并改名，标签留着
    {
        const QString aId = fileItem->data(FileBrowserDelegate::kIdRole).toString();
        QVERIFY(!aId.isEmpty());
        QTimer::singleShot(0, [] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QAction *edit = menu ? menu->findChild<QAction *>(QStringLiteral("editFile")) : nullptr;
            if (!edit)
                return;
            menu->close();
            QTimer::singleShot(0, [] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                const auto edits = dialog->findChildren<QLineEdit *>();
                edits.at(0)->setText(QStringLiteral("renamed.bin"));  // 第一个是文件名
                for (QLineEdit *edit : edits)
                    if (edit->placeholderText().contains(QStringLiteral("0x1234")))
                        edit->setText(QStringLiteral("T9"));  // 标签
                dialog->accept();
            });
            edit->trigger();
        });
        emit list->customContextMenuRequested(list->viewport()->mapTo(list, list->visualItemRect(fileItem).center()));
        QTRY_VERIFY(QFile::exists(dir.filePath(QStringLiteral("renamed.bin"))));
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("a.bin"))));
        if (!aId.isEmpty()) {
            QCOMPARE(store.at(store.indexOf(aId)).tags, QStringList{QStringLiteral("T9")});
            QCOMPARE(store.at(store.indexOf(aId)).name, QStringLiteral("renamed.bin"));
        }
        QVERIFY(QFile::rename(dir.filePath(QStringLiteral("renamed.bin")), dir.filePath(QStringLiteral("a.bin"))));
        panel.refreshLinkedFolder(folder, false);
        QTRY_VERIFY(list->count() >= 2);
        fileItem = nullptr;
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text().contains(QStringLiteral("a.bin")))
                fileItem = list->item(i);
        QVERIFY(fileItem);
    }

    // 关联文件夹里不能再关联别的目录、添加在线位置(三种文件不混放)
    const QPoint blank(list->viewport()->width() - 5, list->viewport()->height() - 5);
    const QStringList blankActions = popupActions(list, blank);
    QVERIFY(!blankActions.contains(QStringLiteral("linkLocalFolderHere")));
    QVERIFY(!blankActions.contains(QStringLiteral("addFromRemote")));
    auto *addButton = panel.findChild<QToolButton *>(QStringLiteral("addFiles"));
    emit addButton->menu()->aboutToShow();
    QVERIFY(!addButton->menu()->findChild<QAction *>(QStringLiteral("linkLocalFolder"))->isVisible());
    panel.openFolder(QString());
    emit addButton->menu()->aboutToShow();
    QVERIFY(addButton->menu()->findChild<QAction *>(QStringLiteral("linkLocalFolder"))->isVisible());
    QVERIFY(popupActions(list, blank).contains(QStringLiteral("linkLocalFolderHere")));
    panel.openFolder(folder);
    QTRY_VERIFY(list->count() >= 2);

    // 从电脑上拖文件进来：复制进目录
    QTemporaryDir outside;
    {
        QFile f(outside.filePath(QStringLiteral("new.bin")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("n");
    }
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(outside.filePath(QStringLiteral("new.bin")))});
    const QPoint emptyPos(list->viewport()->width() - 5, list->viewport()->height() - 5);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    QDragEnterEvent enter(QPointF(emptyPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
#else
    QDragEnterEvent enter(emptyPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
#endif
    QCoreApplication::sendEvent(list->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(QPointF(emptyPos), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &drop);
    QTRY_VERIFY(QFile::exists(dir.filePath(QStringLiteral("new.bin"))));
    QTRY_COMPARE(store.count(), 3);
    QVERIFY(QFile::exists(outside.filePath(QStringLiteral("new.bin"))));

    // 删除：确认后移到回收站
    QString aId;
    for (int i = 0; i < store.count(); ++i)
        if (QFileInfo(store.at(i).path).fileName() == QStringLiteral("a.bin"))
            aId = store.at(i).id;
    // 通过文件菜单的「删除…」触发
    QTimer::singleShot(0, [] {
        if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
            for (QAction *action : menu->actions())
                if (action->objectName() == QStringLiteral("deleteSourceFile")) {
                    menu->close();
                    QTimer::singleShot(0, [] {
                        if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                            for (QAbstractButton *b : box->buttons())
                                if (b->text() == QStringLiteral("删除"))
                                    b->click();
                    });
                    action->trigger();
                    return;
                }
        }
    });
    QListWidgetItem *aItem = nullptr;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->data(FileBrowserDelegate::kIdRole).toString() == aId)
            aItem = list->item(i);
    QVERIFY(aItem);
    emit list->customContextMenuRequested(list->viewport()->mapTo(list, list->visualItemRect(aItem).center()));
    QTRY_VERIFY(!QFile::exists(dir.filePath(QStringLiteral("a.bin"))));
    QCOMPARE(store.indexOf(aId), -1);
    QCOMPARE(trashed, QStringList{QStringLiteral("a.bin")});
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("VELIX_SCREENSHOT"))
        Theme::apply(app);
    TestFilePanel test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_filepanel.moc"
