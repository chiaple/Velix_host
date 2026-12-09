// 文件区的在线位置(#10)：连接的保存、WebDAV 列目录 / 下载(用一个假的 WebDAV 服务器)、缓存路径
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTimeZone>
#include <QTimer>

#include "comm/ftpremote.h"
#include "comm/remotefs.h"
#include "comm/smbremote.h"
#include "data/remotefileops.h"
#include "data/fileareaops.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "data/remotefoldersync.h"
#include "automation/flowrunner.h"

namespace {

// 最简单的 WebDAV 服务器：/dav/ 下有一个文件夹「固件」和文件「说明 1.txt」；要求 Basic 认证 user:pass
class FakeDav : public QObject
{
public:
    QTcpServer server;
    QByteArray lastMethod;
    QByteArray lastPath;
    QByteArray lastBody;
    QByteArray lastDestination;

    FakeDav()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = server.nextPendingConnection();
            auto *buf = new QByteArray;
            QObject::connect(s, &QTcpSocket::readyRead, s, [this, s, buf] {
                buf->append(s->readAll());
                const int end = buf->indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                const QByteArray head = buf->left(end);
                const int lenAt = head.toLower().indexOf("content-length:");
                const int bodyLen = lenAt < 0 ? 0 : head.mid(lenAt + 15, head.indexOf('\r', lenAt) - lenAt - 15).trimmed().toInt();
                if (buf->size() < end + 4 + bodyLen)
                    return;
                const QList<QByteArray> first = head.left(head.indexOf('\r')).split(' ');
                lastMethod = first.value(0);
                lastPath = first.value(1);
                const bool authed = head.contains("Authorization: Basic " + QByteArray("user:pass").toBase64());
                QByteArray status, body;
                if (!authed) {
                    status = "401 Unauthorized";
                } else if (lastMethod == "PROPFIND") {
                    status = "207 Multi-Status";
                    body = "<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\">"
                           "<d:response><d:href>/dav/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
                           "<d:response><d:href>/dav/%E8%AF%B4%E6%98%8E%201.txt</d:href><d:propstat><d:prop><d:resourcetype/>"
                           "<d:getcontentlength>11</d:getcontentlength><d:getlastmodified>Wed, 02 Dec 2026 08:00:00 GMT</d:getlastmodified></d:prop></d:propstat></d:response>"
                           "<d:response><d:href>http://127.0.0.1/dav/%E5%9B%BA%E4%BB%B6/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
                           "</d:multistatus>";
                } else if (lastMethod == "PUT") {
                    lastBody = buf->mid(end + 4, bodyLen);
                    status = QUrl::fromPercentEncoding(lastPath).startsWith(QStringLiteral("/dav/没有/")) ? "409 Conflict"
                                                                                                         : "201 Created";
                } else if (lastMethod == "MKCOL") {
                    status = QUrl::fromPercentEncoding(lastPath).contains(QStringLiteral("已有")) ? "405 Method Not Allowed"
                                                                                                   : "201 Created";
                } else if (lastMethod == "DELETE") {
                    status = "204 No Content";
                } else if (lastMethod == "MOVE") {
                    const int at = head.indexOf("Destination: ");
                    lastDestination = head.mid(at + 13, head.indexOf('\r', at) - at - 13);
                    status = QUrl::fromPercentEncoding(lastDestination).contains(QStringLiteral("冲突")) ? "412 Precondition Failed"
                                                                                                         : "201 Created";
                } else if (lastMethod == "GET" && QUrl::fromPercentEncoding(lastPath) == QStringLiteral("/dav/说明 1.txt")) {
                    status = "200 OK";
                    body = "hello world";
                } else {
                    status = "404 Not Found";
                }
                s->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
                buf->clear();
            });
            QObject::connect(s, &QTcpSocket::disconnected, s, [s, buf] { delete buf; s->deleteLater(); });
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/dav/").arg(server.serverPort()); }
};

}  // namespace

// 内存里的在线位置：按路径给出文件夹内容，异步返回(跟真的一样)
class FakeTree : public RemoteFs
{
public:
    QMap<QString, QList<RemoteItem>> tree;
    QStringList listedPaths;
    void list(const QString &path) override
    {
        listedPaths.append(path);
        QTimer::singleShot(0, this, [this, path] {
            if (!tree.contains(path))
                emit listed(path, {}, QStringLiteral("not found"));
            else
                emit listed(path, tree.value(path), QString());
        });
    }
    void download(const QString &, const QString &) override {}
    void upload(const QString &, const QString &) override {}
    void readRange(const QString &, qint64, qint64, quint64) override {}
    // 记下改动(「mkdir /a」「rm /a」「mv /a /b」)，异步回成功
    QStringList changes;
    void makeDir(const QString &path) override { change(QStringLiteral("mkdir ") + path, path); }
    void remove(const QString &path, bool) override { change(QStringLiteral("rm ") + path, path); }
    void rename(const QString &path, const QString &to, bool) override { change(QStringLiteral("mv %1 %2").arg(path, to), path); }

private:
    void change(const QString &what, const QString &path)
    {
        changes.append(what);
        QTimer::singleShot(0, this, [this, path] { emit changed(path, QString()); });
    }
};

static RemoteItem fakeItem(const QString &path, bool dir)
{
    RemoteItem item;
    item.path = path;
    item.name = path.section(QLatin1Char('/'), -1);
    item.isDir = dir;
    return item;
}

class TestRemoteFs : public QObject
{
    Q_OBJECT
private slots:
    void parseMultiStatus();
    void refAndCachePath();
    void storeKeepsConnectionsAndPasswords();
    void webDavListAndDownload();
    void webDavWrongPassword();
    void webDavChanges();
    void localDirChanges();
    void fileEntryKeepsRemote();
    void ftpParsers();
    void joinPaths();
    void smbHelpers();
    void localDirRemote();
    void syncModifiedCopyBack();
    void flowRefreshesAndDownloads();
    void remoteFolderScanAndApply();
    void remoteFolderLiveRefresh();
    void folderRemoteFollowsFolder();
    void onlineFilesStayInOnlineFolders();
    void progressText();
    void listTimesOut();
    void applyLiveEmitsChangedOnRestoreAndDetach();
    void unsavedMoveRejectedWithoutStrayFolder();
    void disconnectedFolderNotResurrected();
    void areaOpsLinked();
    void areaOpsOnline();
    void renamesKeepRecords();
    // 连真的服务器：设了环境变量才跑(容器里手动验证用)，
    // 例如 VELIX_TEST_REMOTE="ftp|ftp://127.0.0.1:2121/|user|pass"，服务器根目录要有文件 hello.txt(内容 hello)
    void realServer();
};

void TestRemoteFs::parseMultiStatus()
{
    // 坚果云这类：href 是路径；Nextcloud 这类：href 带完整地址
    const QByteArray xml =
        "<d:multistatus xmlns:d=\"DAV:\">"
        "<d:response><d:href>/dav/fw/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
        "<d:response><d:href>https://x.com/dav/fw/b.bin</d:href><d:propstat><d:prop><d:resourcetype/><d:getcontentlength>42</d:getcontentlength></d:prop></d:propstat></d:response>"
        "<d:response><d:href>/dav/fw/a%20%E7%9B%AE%E5%BD%95/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
        "</d:multistatus>";
    QString error;
    const QList<RemoteItem> items = WebDavFs::parseMultiStatus(xml, QStringLiteral("/dav"), QStringLiteral("/fw"), &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(items.size(), 2);  // 文件夹自己不算
    QCOMPARE(items.at(0).name, QStringLiteral("a 目录"));  // 文件夹排前面
    QVERIFY(items.at(0).isDir);
    QCOMPARE(items.at(0).path, QStringLiteral("/fw/a 目录"));
    QCOMPARE(items.at(1).path, QStringLiteral("/fw/b.bin"));
    QCOMPARE(items.at(1).size, 42);

    WebDavFs::parseMultiStatus("<d:multistatus xmlns:d=\"DAV:\"><d:response>", QString(), QStringLiteral("/"), &error);
    QVERIFY(!error.isEmpty());
}

void TestRemoteFs::refAndCachePath()
{
    const RemoteRef ref = RemoteRef::parse(QStringLiteral("abc:/fw/app.bin"));
    QVERIFY(ref.isValid());
    QCOMPARE(ref.connectionId, QStringLiteral("abc"));
    QCOMPARE(ref.toString(), QStringLiteral("abc:/fw/app.bin"));
    QVERIFY(!RemoteRef::parse(QStringLiteral("nothing")).isValid());
    // 服务器给的路径里有 ".."：不能写到缓存目录外面
    const QString cached = RemoteConnectionStore::cachePath(RemoteRef{"abc", "/../../etc/x"}, QStringLiteral("/cache"));
    QCOMPARE(QDir::cleanPath(cached), QStringLiteral("/cache/abc/etc/x"));
}

void TestRemoteFs::storeKeepsConnectionsAndPasswords()
{
    QTemporaryDir dir;
    const QString ini = dir.filePath("s.ini");
    QString id;
    {
        RemoteConnectionStore store(ini);
        QSignalSpy changed(&store, &RemoteConnectionStore::changed);
        id = store.save({QString(), "webdav", "坚果云", "https://dav.jianguoyun.com/dav/", "me", QString()}, "secret");
        QCOMPARE(changed.size(), 1);
        QVERIFY(!id.isEmpty());
    }
    RemoteConnectionStore store(ini);
    QCOMPARE(store.connections().size(), 1);
    QCOMPARE(store.find(id)->name, QStringLiteral("坚果云"));
    QCOMPARE(store.password(id), QStringLiteral("secret"));
    QVERIFY(store.find(id)->isSupported());

    RemoteConnection edited = *store.find(id);
    edited.name = "我的网盘";
    store.save(edited, QString(), true);  // 不改密码
    QCOMPARE(store.password(id), QStringLiteral("secret"));
    QCOMPARE(store.find(id)->name, QStringLiteral("我的网盘"));

    store.remove(id);
    QVERIFY(store.connections().isEmpty());
    QVERIFY(store.password(id).isEmpty());
}

void TestRemoteFs::webDavListAndDownload()
{
    FakeDav dav;
    QTemporaryDir dir;
    WebDavFs fs(dav.url(), "user", "pass");

    QSignalSpy listed(&fs, &RemoteFs::listed);
    fs.list("/");
    QTRY_COMPARE(listed.size(), 1);
    QCOMPARE(dav.lastMethod, QByteArray("PROPFIND"));
    QCOMPARE(listed.at(0).at(2).toString(), QString());
    const auto items = listed.at(0).at(1).value<QList<RemoteItem>>();
    QCOMPARE(items.size(), 2);
    QCOMPARE(items.at(0).path, QStringLiteral("/固件"));
    QCOMPARE(items.at(1).path, QStringLiteral("/说明 1.txt"));
    QCOMPARE(items.at(1).size, 11);

    QSignalSpy downloaded(&fs, &RemoteFs::downloaded);
    const QString local = dir.filePath("sub/说明 1.txt");
    fs.download(items.at(1).path, local);
    QTRY_COMPARE(downloaded.size(), 1);
    QCOMPARE(downloaded.at(0).at(2).toString(), QString());
    QFile file(local);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("hello world"));
    QVERIFY(!QFile::exists(local + ".part"));

    // 不存在的文件：报错，不留下文件
    fs.download("/没有.bin", dir.filePath("none.bin"));
    QTRY_COMPARE(downloaded.size(), 2);
    QVERIFY(!downloaded.at(1).at(2).toString().isEmpty());
    QVERIFY(!QFile::exists(dir.filePath("none.bin")));
    QVERIFY(!QFile::exists(dir.filePath("none.bin.part")));

    // 上传
    QFile up(dir.filePath("up.bin"));
    QVERIFY(up.open(QIODevice::WriteOnly));
    up.write("UPLOAD");
    up.close();
    QSignalSpy uploaded(&fs, &RemoteFs::uploaded);
    fs.upload(up.fileName(), "/固件/新 文件.bin");
    QTRY_COMPARE(uploaded.size(), 1);
    QCOMPARE(uploaded.at(0).at(1).toString(), QString());
    QCOMPARE(dav.lastMethod, QByteArray("PUT"));
    QCOMPARE(QUrl::fromPercentEncoding(dav.lastPath), QStringLiteral("/dav/固件/新 文件.bin"));
    QCOMPARE(dav.lastBody, QByteArray("UPLOAD"));
    fs.upload(up.fileName(), "/没有/a.bin");
    QTRY_COMPARE(uploaded.size(), 2);
    QCOMPARE(uploaded.at(1).at(1).toString(), QStringLiteral("在线位置中不存在目标文件夹"));

    // 按段读：这个假服务器不认 Range、回整个文件，要自己截出来
    QSignalSpy ranges(&fs, &RemoteFs::rangeRead);
    fs.readRange("/说明 1.txt", 6, 3, 42);
    QTRY_COMPARE(ranges.size(), 1);
    QCOMPARE(ranges.at(0).at(0).toULongLong(), quint64(42));
    QCOMPARE(ranges.at(0).at(1).toByteArray(), QByteArray("wor"));
    QCOMPARE(ranges.at(0).at(2).toLongLong(), qint64(11));
    fs.readRange("/没有.bin", 0, 3, 43);
    QTRY_COMPARE(ranges.size(), 2);
    QVERIFY(!ranges.at(1).at(3).toString().isEmpty());
}

void TestRemoteFs::webDavWrongPassword()
{
    FakeDav dav;
    WebDavFs fs(dav.url(), "user", "wrong");
    QSignalSpy listed(&fs, &RemoteFs::listed);
    fs.list("/");
    QTRY_COMPARE(listed.size(), 1);
    QVERIFY(listed.at(0).at(2).toString().contains("401"));
}

// 在线文件夹里新建、删除、重命名：MKCOL / DELETE / MOVE
void TestRemoteFs::webDavChanges()
{
    FakeDav dav;
    WebDavFs fs(dav.url(), "user", "pass");
    QSignalSpy changed(&fs, &RemoteFs::changed);
    fs.makeDir(QStringLiteral("/固件/新"));
    QTRY_COMPARE(changed.size(), 1);
    QCOMPARE(changed.at(0).at(1).toString(), QString());
    QCOMPARE(dav.lastMethod, QByteArray("MKCOL"));
    QCOMPARE(QUrl::fromPercentEncoding(dav.lastPath), QStringLiteral("/dav/固件/新/"));
    fs.makeDir(QStringLiteral("/已有"));  // 已经有了也算成功
    QTRY_COMPARE(changed.size(), 2);
    QCOMPARE(changed.at(1).at(1).toString(), QString());
    fs.remove(QStringLiteral("/固件/a.bin"), false);
    QTRY_COMPARE(changed.size(), 3);
    QCOMPARE(dav.lastMethod, QByteArray("DELETE"));
    QCOMPARE(changed.at(2).at(1).toString(), QString());
    fs.rename(QStringLiteral("/固件/a.bin"), QStringLiteral("/固件/b 1.bin"), false);
    QTRY_COMPARE(changed.size(), 4);
    QCOMPARE(dav.lastMethod, QByteArray("MOVE"));
    QCOMPARE(QUrl::fromPercentEncoding(dav.lastDestination), dav.url() + QStringLiteral("固件/b 1.bin"));
    QCOMPARE(changed.at(3).at(1).toString(), QString());
    fs.rename(QStringLiteral("/固件/a.bin"), QStringLiteral("/冲突.bin"), false);
    QTRY_COMPARE(changed.size(), 5);
    QVERIFY(!changed.at(4).at(1).toString().isEmpty());
    fs.remove(QStringLiteral("/"), true);  // 根目录不删
    QTRY_COMPARE(changed.size(), 6);
    QVERIFY(!changed.at(5).at(1).toString().isEmpty());
}

void TestRemoteFs::localDirChanges()
{
    QTemporaryDir dir;
    LocalDirRemote remote(dir.path());
    QString error;
    QVERIFY(remote.makeDir(QStringLiteral("/a"), &error));
    QVERIFY(remote.makeDir(QStringLiteral("/a"), &error));  // 已有
    QVERIFY(!remote.makeDir(QStringLiteral("/x/y"), &error));  // 上一级没有
    QVERIFY(QFileInfo(dir.filePath("a")).isDir());
    QFile f(dir.filePath("a/1.txt"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("1");
    f.close();
    QVERIFY(remote.rename(QStringLiteral("/a/1.txt"), QStringLiteral("/a/2.txt"), &error));
    QVERIFY(QFile::exists(dir.filePath("a/2.txt")));
    QVERIFY(remote.makeDir(QStringLiteral("/b"), &error));
    QVERIFY(!remote.rename(QStringLiteral("/a"), QStringLiteral("/b"), &error));  // 目标已存在
    QVERIFY(remote.rename(QStringLiteral("/a"), QStringLiteral("/b/a"), &error));  // 移进别的文件夹
    QVERIFY(QFile::exists(dir.filePath("b/a/2.txt")));
    QVERIFY(remote.remove(QStringLiteral("/b"), true, &error));
    QVERIFY(!QFileInfo::exists(dir.filePath("b")));
    QVERIFY(remote.remove(QStringLiteral("/b"), true, &error));  // 已经没有了也算成功
    QVERIFY(!remote.remove(QStringLiteral("/"), true, &error));
    QVERIFY(QFileInfo(dir.path()).isDir());
}

void TestRemoteFs::fileEntryKeepsRemote()
{
    // 在线文件只放在在线文件夹里(外面的读进来会清掉)
    FileStore store;
    store.setFolderRemote(QStringLiteral("固件库"), QStringLiteral("abc:/fw"));
    FileEntry entry;
    entry.name = "固件";
    entry.path = "/cache/abc/fw/app.bin";
    entry.remote = "abc:/fw/app.bin";
    entry.folder = QStringLiteral("固件库");
    store.add(entry);
    FileStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.count(), 1);
    QCOMPARE(copy.at(0).remote, QStringLiteral("abc:/fw/app.bin"));
}

void TestRemoteFs::ftpParsers()
{
    RemoteItem item;
    QVERIFY(FtpRemote::parseMlsdLine("type=file;size=42;modify=20261202080000; app v1.bin", &item));
    QCOMPARE(item.name, QStringLiteral("app v1.bin"));
    QCOMPARE(item.size, 42);
    QVERIFY(!item.isDir);
    QCOMPARE(item.modified.toUTC(), QDateTime(QDate(2026, 12, 2), QTime(8, 0), QTimeZone::UTC));
    QVERIFY(FtpRemote::parseMlsdLine("Type=dir;Modify=20261202080000; 固件", &item));
    QVERIFY(item.isDir);
    QCOMPARE(item.name, QStringLiteral("固件"));
    QVERIFY(!FtpRemote::parseMlsdLine("type=cdir; /pub", &item));
    QVERIFY(!FtpRemote::parseMlsdLine("type=pdir; ..", &item));

    QVERIFY(FtpRemote::parseListLine("-rw-r--r--    1 1000     1000        11 Dec  2  2025 hello world.txt", &item));
    QCOMPARE(item.name, QStringLiteral("hello world.txt"));
    QCOMPARE(item.size, 11);
    QCOMPARE(item.modified.date(), QDate(2025, 12, 2));
    QVERIFY(FtpRemote::parseListLine("drwxr-xr-x 2 pi pi 4096 Jan 5 09:30 docs", &item));
    QVERIFY(item.isDir);
    QCOMPARE(item.modified.time(), QTime(9, 30));
    QVERIFY(FtpRemote::parseListLine("lrwxrwxrwx 1 root root 7 Jan 5 2024 bin -> usr/bin", &item));
    QCOMPARE(item.name, QStringLiteral("bin"));
    QVERIFY(FtpRemote::parseListLine("12-02-26  08:05PM       <DIR>          Firmware", &item));
    QVERIFY(item.isDir);
    QCOMPARE(item.modified, QDateTime(QDate(2026, 12, 2), QTime(20, 5)));
    QVERIFY(FtpRemote::parseListLine("12-02-26  12:00AM                 1024 boot.bin", &item));
    QCOMPARE(item.size, 1024);
    QCOMPARE(item.modified.time(), QTime(0, 0));
    QVERIFY(!FtpRemote::parseListLine("total 12", &item));

    QHostAddress host;
    QCOMPARE(FtpRemote::parsePasvPort("227 Entering Passive Mode (192,168,1,2,19,137).", &host), 19 * 256 + 137);
    QCOMPARE(host, QHostAddress("192.168.1.2"));
    QCOMPARE(FtpRemote::parseEpsvPort("229 Entering Extended Passive Mode (|||50001|)"), 50001);
    QCOMPARE(FtpRemote::parseEpsvPort("500 nope"), -1);
}

void TestRemoteFs::joinPaths()
{
    QCOMPARE(remoteJoinPath("/home/pi/", "/fw/a.bin"), QStringLiteral("/home/pi/fw/a.bin"));
    QCOMPARE(remoteJoinPath("", "/"), QStringLiteral("/"));
    QCOMPARE(remoteJoinPath("/srv", "/"), QStringLiteral("/srv"));
}

void TestRemoteFs::smbHelpers()
{
    QString host, share, path;
    QVERIFY(SmbRemote::parseUrl("smb://NAS.local/公共/固件/v1", &host, &share, &path));
    QCOMPARE(host, QStringLiteral("nas.local"));
    QCOMPARE(share, QStringLiteral("公共"));
    QCOMPARE(path, QStringLiteral("/固件/v1"));
    QVERIFY(SmbRemote::parseUrl("\\\\192.168.1.10\\share", &host, &share, &path));
    QCOMPARE(host, QStringLiteral("192.168.1.10"));
    QCOMPARE(share, QStringLiteral("share"));
    QCOMPARE(path, QStringLiteral("/"));
    QVERIFY(SmbRemote::parseUrl("192.168.1.10/share/a", &host, &share, &path));
    QVERIFY(!SmbRemote::parseUrl("smb://192.168.1.10", &host, &share, &path));
    QVERIFY(!SmbRemote::parseUrl("ftp://h/share", &host, &share, &path));

    QCOMPARE(SmbRemote::gvfsPath("/run/user/1000", "NAS", "Public"),
             QStringLiteral("/run/user/1000/gvfs/smb-share:server=nas,share=public"));
    QVERIFY(SmbRemote::deviceMatches("//pi@nas.local/Public", "NAS.local", "public"));
    QVERIFY(SmbRemote::deviceMatches("//GUEST:@192.168.1.10/%E5%85%AC%E5%85%B1", "192.168.1.10", "公共"));
    // 挂载失败：-128 换成看得懂的原因；地址里多写了电脑名时提示正确写法
    const QString text = SmbRemote::mountErrorText("192.168.3.222", "Chiaple", "/22电子中期答辩",
                                                   "0:88: execution error: 用户已取消。 (-128)");
    QVERIFY(text.contains("共享「Chiaple」不存在或无权访问"));
    QVERIFY(text.contains("smb://192.168.3.222/22电子中期答辩"));
    QVERIFY(!SmbRemote::mountErrorText("h", "share", "/", "x").contains("\n"));
    QVERIFY(SmbRemote::deviceMatches("//nas/share", "nas", "share"));
    QVERIFY(!SmbRemote::deviceMatches("//nas/other", "nas", "share"));
    QVERIFY(!SmbRemote::deviceMatches("/dev/disk1s1", "nas", "share"));
    QCOMPARE(SmbRemote::appleScriptQuote("a\"b\\c"), QStringLiteral("\"a\\\"b\\\\c\""));
}

void TestRemoteFs::localDirRemote()
{
    QTemporaryDir dir;
    QDir(dir.path()).mkpath("固件");
    QFile f(dir.filePath("app.bin"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("12345");
    f.close();
    LocalDirRemote remote(dir.path());
    QList<RemoteItem> items;
    QString error;
    QVERIFY2(remote.list("/", &items, &error), qPrintable(error));
    remoteSortItems(&items);
    QCOMPARE(items.size(), 2);
    QCOMPARE(items.at(0).path, QStringLiteral("/固件"));
    QCOMPARE(items.at(1).size, 5);
    QBuffer out;
    out.open(QIODevice::WriteOnly);
    QVERIFY2(remote.download("/app.bin", &out, nullptr, &error), qPrintable(error));
    QCOMPARE(out.data(), QByteArray("12345"));
    // ".." 不能跑到文件夹外面
    QVERIFY(!remote.download("/../app.bin/../../etc/passwd", &out, nullptr, &error));
    QVERIFY(!remote.list("/没有", &items, &error));

    // 上传：覆盖原文件，不留 .part；目标文件夹不存在报错
    QBuffer in;
    in.setData("NEW");
    in.open(QIODevice::ReadOnly);
    QVERIFY2(remote.upload("/固件/app.bin", &in, 3, nullptr, &error), qPrintable(error));
    in.seek(0);
    QVERIFY2(remote.upload("/固件/app.bin", &in, 3, nullptr, &error), qPrintable(error));
    QFile written(dir.filePath("固件/app.bin"));
    QVERIFY(written.open(QIODevice::ReadOnly));
    QCOMPARE(written.readAll(), QByteArray("NEW"));
    QVERIFY(!QFile::exists(dir.filePath("固件/app.bin.part")));
    in.seek(0);
    QVERIFY(!remote.upload("/没有/app.bin", &in, 3, nullptr, &error));
    QCOMPARE(error, QStringLiteral("在线位置中不存在目标文件夹"));

    QByteArray data;
    qint64 total = -1;
    QVERIFY2(remote.read("/固件/app.bin", 1, 10, &data, &total, &error), qPrintable(error));
    QCOMPARE(data, QByteArray("EW"));
    QCOMPARE(total, qint64(3));
}

// #10：在线文件的本机副本改过 → 上传覆盖在线文件，之后不再算「本机已修改」；下载、上传任意文件也走同一套
void TestRemoteFs::syncModifiedCopyBack()
{
    FakeDav dav;
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    const QString cid = connections.save({QString(), "webdav", "测试", dav.url(), "user", QString()}, "pass");

    QFile copy(dir.filePath("说明 1.txt"));
    QVERIFY(copy.open(QIODevice::WriteOnly));
    copy.write("hello world");
    copy.close();
    FileStore files;
    FileEntry entry;
    entry.name = "说明";
    entry.path = copy.fileName();
    entry.remote = RemoteRef{cid, "/说明 1.txt"}.toString();
    entry.markSaved();
    const QString id = files.add(entry);
    QVERIFY(!files.at(0).localCopyModified());

    // 改本机副本(修改时间往后挪，免得同一毫秒里看不出来)
    QVERIFY(copy.open(QIODevice::WriteOnly));
    copy.write("changed!");
    copy.flush();
    QVERIFY(copy.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime));
    copy.close();
    QVERIFY(files.at(0).localCopyModified());

    RemoteFileOps ops(&files, &connections);
    QString result = "pending";
    ops.upload(id, [&](const QString &error) { result = error; });
    QVERIFY(ops.busy(id));
    QTRY_VERIFY(result != "pending");
    QVERIFY2(result.isEmpty(), qPrintable(result));
    QCOMPARE(dav.lastMethod, QByteArray("PUT"));
    QCOMPARE(dav.lastBody, QByteArray("changed!"));
    QVERIFY(!files.at(0).localCopyModified());
    QVERIFY(!ops.busy(id));

    // 上传任意文件到在线文件夹；目标文件夹不存在时报错
    result = "pending";
    ops.uploadFile(copy.fileName(), RemoteRef{cid, "/"}.toString(), [&](const QString &error) { result = error; });
    QTRY_VERIFY(result != "pending");
    QVERIFY2(result.isEmpty(), qPrintable(result));
    QCOMPARE(QUrl::fromPercentEncoding(dav.lastPath), QStringLiteral("/dav/说明 1.txt"));
    result = "pending";
    ops.uploadFile(copy.fileName(), RemoteRef{cid, "/没有"}.toString(), [&](const QString &error) { result = error; });
    QTRY_VERIFY(result != "pending");
    QVERIFY(!result.isEmpty());

    // 不是在线文件、连接删了：直接报错
    FileEntry plain;
    plain.name = "本机";
    plain.path = copy.fileName();
    const QString plainId = files.add(plain);
    ops.upload(plainId, [&](const QString &error) { result = error; });
    QVERIFY(!result.isEmpty());
}

// #13：流程用到在线文件夹里的文件——先刷新在线文件夹，再把没有本机副本的文件下载下来，然后计算校验
void TestRemoteFs::flowRefreshesAndDownloads()
{
    QStandardPaths::setTestModeEnabled(true);
    FakeDav dav;
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    const QString cid = connections.save({QString(), "webdav", "测试", dav.url(), "user", QString()}, "pass");
    QFile::remove(RemoteConnectionStore::cachePath(RemoteRef{cid, "/说明 1.txt"}));

    FileStore files;
    const QString folder = files.addFolder("在线");
    files.setFolderRemote(folder, RemoteRef{cid, "/"}.toString());
    RemoteFileOps ops(&files, &connections);

    QString error;
    Automation::Flow flow;
    QJsonObject json{{"id", "F"}, {"steps", QJsonArray{
        QJsonObject{{"type", "checksum"}, {"file", "说明*"}, {"folder", "在线"}, {"refresh", true}, {"model", "CRC-32"},
                    {"saveAs", "C"}},
        QJsonObject{{"type", "log"}, {"message", "crc=${C}"}}}}};
    QVERIFY2(Automation::Flow::fromJson(json, flow, &error), qPrintable(error));
    Automation::FlowRunner runner;
    runner.setFileStore(&files);
    runner.setRemoteOps(&ops);
    runner.setFlows({flow});
    QStringList log;
    QObject::connect(&runner, &Automation::FlowRunner::logMessage, &runner, [&](const QString &text) { log.append(text); });
    QSignalSpy finished(&runner, &Automation::FlowRunner::finished);
    QVERIFY(runner.start("F"));
    QVERIFY(finished.wait(10000));
    QVERIFY2(finished.at(0).at(0).value<Automation::FlowRunner::Result>() == Automation::FlowRunner::Result::Success,
             qPrintable(log.join('|')));
    QVERIFY2(log.contains("crc=0D4A1185"), qPrintable(log.join('|')));
    QCOMPARE(files.count(), 1);
    QVERIFY(QFileInfo(files.at(0).path).isFile());  // 已下载到本机

    // 关掉自动下载：本机没有副本就按失败处理
    QFile::remove(files.at(0).path);
    json["steps"] = QJsonArray{QJsonObject{{"type", "checksum"}, {"file", "说明*"}, {"folder", "在线"}, {"download", false},
                                           {"model", "CRC-32"}}};
    QVERIFY(Automation::Flow::fromJson(json, flow, &error));
    runner.setFlows({flow});
    finished.clear();
    QVERIFY(runner.start("F"));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(finished.at(0).at(0).value<Automation::FlowRunner::Result>() == Automation::FlowRunner::Result::Failed);
}

void TestRemoteFs::realServer()
{
    const QStringList spec = qEnvironmentVariable("VELIX_TEST_REMOTE").split('|');
    if (spec.size() < 4)
        QSKIP("未设置 VELIX_TEST_REMOTE");
    std::unique_ptr<RemoteFs> fs(RemoteFs::create({"t", spec[0], "t", spec[1], spec[2], QString()}, spec[3]));
    QVERIFY(fs);
    QSignalSpy listed(fs.get(), &RemoteFs::listed);
    fs->list("/");
    QTRY_COMPARE_WITH_TIMEOUT(listed.size(), 1, 20000);
    QVERIFY2(listed.at(0).at(2).toString().isEmpty(), qPrintable(listed.at(0).at(2).toString()));
    const auto items = listed.at(0).at(1).value<QList<RemoteItem>>();
    QStringList names;
    for (const RemoteItem &item : items)
        names << (item.isDir ? item.name + "/" : item.name);
    qInfo() << names;
    QVERIFY(names.contains("hello.txt"));

    QTemporaryDir dir;
    QSignalSpy downloaded(fs.get(), &RemoteFs::downloaded);
    fs->download("/hello.txt", dir.filePath("h.txt"));
    QTRY_COMPARE_WITH_TIMEOUT(downloaded.size(), 1, 20000);
    QVERIFY2(downloaded.at(0).at(2).toString().isEmpty(), qPrintable(downloaded.at(0).at(2).toString()));
    QFile file(dir.filePath("h.txt"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll().trimmed(), QByteArray("hello"));

    fs->download("/none.bin", dir.filePath("n.bin"));
    QTRY_COMPARE_WITH_TIMEOUT(downloaded.size(), 2, 20000);
    QVERIFY(!downloaded.at(1).at(2).toString().isEmpty());
    qInfo() << downloaded.at(1).at(2).toString();
    QVERIFY(!QFile::exists(dir.filePath("n.bin")));

    fs->list("/没有这个文件夹");
    QTRY_COMPARE_WITH_TIMEOUT(listed.size(), 2, 20000);
    qInfo() << listed.at(1).at(2).toString();
    QVERIFY(!listed.at(1).at(2).toString().isEmpty());

    // 按段读：接着往后读、往回跳、读过末尾
    QSignalSpy ranges(fs.get(), &RemoteFs::rangeRead);
    const QList<QPair<qint64, qint64>> reads{{0, 2}, {2, 2}, {1, 3}, {4, 100}, {50, 10}};
    for (int i = 0; i < reads.size(); ++i) {
        fs->readRange("/hello.txt", reads[i].first, reads[i].second, quint64(i));
        QTRY_COMPARE_WITH_TIMEOUT(ranges.size(), i + 1, 20000);
        QVERIFY2(ranges.last().at(3).toString().isEmpty(), qPrintable(ranges.last().at(3).toString()));
        QCOMPARE(ranges.last().at(2).toLongLong(), qint64(6));  // "hello\n"
    }
    QCOMPARE(ranges.at(0).at(1).toByteArray(), QByteArray("he"));
    QCOMPARE(ranges.at(1).at(1).toByteArray(), QByteArray("ll"));
    QCOMPARE(ranges.at(2).at(1).toByteArray(), QByteArray("ell"));
    QCOMPARE(ranges.at(3).at(1).toByteArray(), QByteArray("o\n"));
    QCOMPARE(ranges.at(4).at(1).toByteArray(), QByteArray());
    // 读完再读一次(FTP：上一次读到末尾收了 226，控制连接还能用)
    fs->readRange("/hello.txt", 0, 5, 9);
    QTRY_COMPARE_WITH_TIMEOUT(ranges.size(), reads.size() + 1, 20000);
    QCOMPARE(ranges.last().at(1).toByteArray(), QByteArray("hello"));

    // 上传再下载回来对比(传两次：第二次是覆盖)
    QFile up(dir.filePath("up.txt"));
    QVERIFY(up.open(QIODevice::WriteOnly));
    up.write(QByteArray(300000, 'x') + "end");
    up.close();
    QSignalSpy uploaded(fs.get(), &RemoteFs::uploaded);
    for (int round = 0; round < 2; ++round) {
        fs->upload(up.fileName(), "/上传测试.txt");
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), round + 1, 20000);
        QVERIFY2(uploaded.last().at(1).toString().isEmpty(), qPrintable(uploaded.last().at(1).toString()));
    }
    fs->download("/上传测试.txt", dir.filePath("back.txt"));
    QTRY_COMPARE_WITH_TIMEOUT(downloaded.size(), 3, 20000);
    QVERIFY2(downloaded.at(2).at(2).toString().isEmpty(), qPrintable(downloaded.at(2).at(2).toString()));
    QFile back(dir.filePath("back.txt"));
    QVERIFY(back.open(QIODevice::ReadOnly));
    QCOMPARE(back.size(), qint64(300003));
    fs->upload(up.fileName(), "/没有这个文件夹/a.txt");
    QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 3, 20000);
    qInfo() << uploaded.last().at(1).toString();
    QVERIFY(!uploaded.last().at(1).toString().isEmpty());
}

// 在线文件夹：一层层列出(跳过 .DS_Store、._xxx)，子文件夹对应文件区的子文件夹，再同步不重复
void TestRemoteFs::remoteFolderScanAndApply()
{
    FakeTree fs;
    fs.tree.insert(QStringLiteral("/Data/视频"), {fakeItem(QStringLiteral("/Data/视频/a.mp4"), false),
                                               fakeItem(QStringLiteral("/Data/视频/.DS_Store"), false),
                                               fakeItem(QStringLiteral("/Data/视频/2024"), true),
                                               fakeItem(QStringLiteral("/Data/视频/.隐藏"), true)});
    fs.tree.insert(QStringLiteral("/Data/视频/2024"), {fakeItem(QStringLiteral("/Data/视频/2024/b.mov"), false),
                                                    fakeItem(QStringLiteral("/Data/视频/2024/._b.mov"), false)});
    RemoteFolderSync sync(&fs, QStringLiteral("/Data/视频/"));
    QSignalSpy finished(&sync, &RemoteFolderSync::finished);
    sync.start();
    QVERIFY(finished.wait(2000));
    QVERIFY(!fs.listedPaths.contains(QStringLiteral("/Data/视频/.隐藏")));
    const auto files = finished.first().at(0).value<QList<RemoteItem>>();
    QCOMPARE(files.size(), 2);
    QVERIFY(finished.first().at(1).toString().isEmpty());

    FileStore store;
    QSignalSpy changed(&store, &FileStore::changed);
    QCOMPARE(RemoteFolderSync::apply(&store, QStringLiteral("时间胶囊/视频"), QStringLiteral("c1"),
                                     QStringLiteral("/Data/视频"), files), 2);
    QCOMPARE(changed.size(), 1);  // 几千个文件也只刷新一次
    QCOMPARE(store.count(), 2);
    QCOMPARE(store.at(0).folder, QStringLiteral("时间胶囊/视频"));
    QCOMPARE(store.at(0).name, QStringLiteral("a"));
    QCOMPARE(store.at(0).remote, QStringLiteral("c1:/Data/视频/a.mp4"));
    QCOMPARE(store.at(1).folder, QStringLiteral("时间胶囊/视频/2024"));
    QVERIFY(store.folders().contains(QStringLiteral("时间胶囊/视频/2024")));
    // 再同步：已有的不重复；新增的补上
    QList<RemoteItem> more = files;
    more.append(fakeItem(QStringLiteral("/Data/视频/c.mp4"), false));
    QCOMPARE(RemoteFolderSync::apply(&store, QStringLiteral("时间胶囊/视频"), QStringLiteral("c1"),
                                     QStringLiteral("/Data/视频"), more), 1);
    QCOMPARE(store.count(), 3);

    // 列某个文件夹失败：报错，已列出的照样给
    fs.tree.remove(QStringLiteral("/Data/视频/2024"));
    sync.start();
    QVERIFY(finished.wait(2000));
    QVERIFY(!finished.last().at(1).toString().isEmpty());
    QCOMPARE(finished.last().at(0).value<QList<RemoteItem>>().size(), 1);
}

// 实时模式：只列这一层；文件区这一层跟在线一致(新增补上、删掉的去掉)，子文件夹关联自己的在线文件夹
void TestRemoteFs::remoteFolderLiveRefresh()
{
    FakeTree fs;
    fs.tree.insert(QStringLiteral("/Data"), {fakeItem(QStringLiteral("/Data/a.mp4"), false),
                                          fakeItem(QStringLiteral("/Data/b.mp4"), false),
                                          fakeItem(QStringLiteral("/Data/2024"), true)});
    fs.tree.insert(QStringLiteral("/Data/2024"), {fakeItem(QStringLiteral("/Data/2024/c.mov"), false)});
    RemoteFolderSync sync(&fs, QStringLiteral("/Data"));
    sync.setRecursive(false);
    QSignalSpy finished(&sync, &RemoteFolderSync::finished);
    sync.start();
    QVERIFY(finished.wait(2000));
    QCOMPARE(fs.listedPaths, QStringList{QStringLiteral("/Data")});  // 子文件夹不读
    auto items = finished.first().at(0).value<QList<RemoteItem>>();
    QCOMPARE(items.size(), 3);

    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("盘"));
    store.setFolderRemote(folder, QStringLiteral("c1:/Data"));
    FileEntry local;  // 用户自己放进来的本机文件：不动
    local.path = QStringLiteral("/tmp/x.bin");
    local.name = QStringLiteral("x");
    local.folder = folder;
    store.add(local);
    QSignalSpy changed(&store, &FileStore::changed);
    auto result = RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"), items);
    QCOMPARE(result.added, 2);
    QCOMPARE(result.removed, 0);
    QCOMPARE(changed.size(), 1);  // 建文件夹、加文件只刷新一次
    QVERIFY(store.folders().contains(QStringLiteral("盘/2024")));
    QCOMPARE(store.folderRemote(QStringLiteral("盘/2024")), QStringLiteral("c1:/Data/2024"));
    QCOMPARE(store.count(), 3);

    // 子文件夹展开时读它自己那一层
    const QList<RemoteItem> sub{fakeItem(QStringLiteral("/Data/2024/c.mov"), false)};
    QCOMPARE(RemoteFolderSync::applyLive(&store, QStringLiteral("盘/2024"), QStringLiteral("c1"),
                                         QStringLiteral("/Data/2024"), sub).added, 1);
    QCOMPARE(store.count(), 4);

    // 在线删了 b.mp4 和 2024 文件夹、新增 d.mp4：文件区跟着变，本机文件留着
    items = {fakeItem(QStringLiteral("/Data/a.mp4"), false), fakeItem(QStringLiteral("/Data/d.mp4"), false)};
    result = RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"), items);
    QCOMPARE(result.added, 1);
    QCOMPARE(result.removed, 2);  // b.mp4、2024/c.mov
    QVERIFY(!store.folders().contains(QStringLiteral("盘/2024")));
    QStringList names;
    for (int i = 0; i < store.count(); ++i)
        names << store.at(i).name;
    names.sort();
    QCOMPARE(names, (QStringList{QStringLiteral("a"), QStringLiteral("d"), QStringLiteral("x")}));

    // 跟云端走：a.mp4 保存到本机后在线删了，条目和本机副本一起删；
    // d.mp4 保存后本机改过，在线删了：留下，标「云端已删除」，在线来源保留(以后可以传回去)
    QStandardPaths::setTestModeEnabled(true);
    auto saveLocally = [&store](const QString &name, bool modify) {
        for (int i = 0; i < store.count(); ++i) {
            if (store.at(i).name != name)
                continue;
            FileEntry saved = store.at(i);
            const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(saved.remote));
            QDir().mkpath(QFileInfo(cache).absolutePath());
            QFile file(cache);
            if (!file.open(QIODevice::WriteOnly))
                return QString();
            file.write("x");
            file.close();
            saved.path = cache;
            saved.markSaved();
            if (modify)
                saved.savedAt -= 60000;  // 相当于下载之后又改过
            store.update(i, saved);
            return cache;
        }
        return QString();
    };
    const QString cacheA = saveLocally(QStringLiteral("a"), false);
    const QString cacheD = saveLocally(QStringLiteral("d"), true);
    QVERIFY(QFileInfo::exists(cacheA) && QFileInfo::exists(cacheD));
    // 再放一个在线子文件夹 2025，里面的文件本机改过
    store.addFolder(QStringLiteral("2025"), folder);
    store.setFolderRemote(QStringLiteral("盘/2025"), QStringLiteral("c1:/Data/2025"));
    RemoteFolderSync::applyLive(&store, QStringLiteral("盘/2025"), QStringLiteral("c1"), QStringLiteral("/Data/2025"),
                                {fakeItem(QStringLiteral("/Data/2025/e.mov"), false)});
    const QString cacheE = saveLocally(QStringLiteral("e"), true);

    items = {};
    result = RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"), items);
    QCOMPARE(result.removed, 1);  // a
    QCOMPARE(result.kept, 2);     // d、2025/e
    QVERIFY(!QFileInfo::exists(cacheA));
    QVERIFY(QFileInfo::exists(cacheD));
    QVERIFY(QFileInfo::exists(cacheE));
    auto entryNamed = [&store](const QString &name) -> const FileEntry * {
        for (int i = 0; i < store.count(); ++i)
            if (store.at(i).name == name)
                return &store.at(i);
        return nullptr;
    };
    QVERIFY(!entryNamed(QStringLiteral("a")));
    QVERIFY(entryNamed(QStringLiteral("d")) && entryNamed(QStringLiteral("d"))->remoteGone);
    QCOMPARE(entryNamed(QStringLiteral("d"))->remote, QStringLiteral("c1:/Data/d.mp4"));
    QVERIFY(entryNamed(QStringLiteral("x")));  // 用户自己的本机文件不动
    // 子文件夹云端删了，但里面有留下的文件：文件夹留着、不再关联云端，文件不挪位置
    QVERIFY(store.folders().contains(QStringLiteral("盘/2025")));
    QVERIFY(store.folderRemote(QStringLiteral("盘/2025")).isEmpty());
    QCOMPARE(entryNamed(QStringLiteral("e"))->folder, QStringLiteral("盘/2025"));

    // 再读一次：还在等用户决定，不重复处理
    result = RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"), items);
    QCOMPARE(result.removed, 0);
    QVERIFY(entryNamed(QStringLiteral("d"))->remoteGone);
    // 云端又有了 d.mp4：不再算「云端已删除」
    items = {fakeItem(QStringLiteral("/Data/d.mp4"), false)};
    RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"), items);
    QVERIFY(!entryNamed(QStringLiteral("d"))->remoteGone);
    QFile::remove(cacheD);
    QFile::remove(cacheE);

    // savedAt、remoteGone 存进布局，重开还在
    FileStore reloaded;
    reloaded.loadJson(store.toJson());
    for (int i = 0; i < reloaded.count(); ++i)
        if (reloaded.at(i).name == QLatin1String("e"))
            QVERIFY(reloaded.at(i).remoteGone && reloaded.at(i).savedAt > 0);
}

// 在线文件只放在在线文件夹里：老版本删在线文件夹时挪到「未分类」的，重开时保存了的变本机文件、没保存的去掉；
// 没保存的在线文件不能挪进本机文件夹
void TestRemoteFs::onlineFilesStayInOnlineFolders()
{
    QTemporaryDir dir;
    const QString saved = dir.filePath(QStringLiteral("saved.mp4"));
    QFile file(saved);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    FileStore old;
    const QString nas = old.addFolder(QStringLiteral("NAS"));
    old.setFolderRemote(nas, QStringLiteral("c1:/"));
    FileEntry inside;
    inside.name = QStringLiteral("inside");
    inside.path = dir.filePath(QStringLiteral("none1"));
    inside.remote = QStringLiteral("c1:/inside.mp4");
    inside.folder = nas;
    old.add(inside);
    FileEntry orphan = inside;
    orphan.id.clear();
    orphan.name = QStringLiteral("orphan");
    orphan.remote = QStringLiteral("c1:/gone/orphan.mp4");
    orphan.folder.clear();
    old.add(orphan);
    FileEntry kept = orphan;
    kept.name = QStringLiteral("kept");
    kept.path = saved;
    kept.remote = QStringLiteral("c1:/gone/kept.mp4");
    old.add(kept);

    FileStore store;
    store.loadJson(old.toJson());
    QCOMPARE(store.count(), 2);
    QCOMPARE(store.at(0).name, QStringLiteral("inside"));
    QCOMPARE(store.at(0).remote, QStringLiteral("c1:/inside.mp4"));
    QCOMPARE(store.at(1).name, QStringLiteral("kept"));
    QVERIFY(store.at(1).remote.isEmpty());  // 本机有副本：变成普通本机文件

    // 在线文件是在线位置上的真实文件：不能挪进本机文件夹，也不能在文件区里挪到别的在线文件夹(位置跟着在线位置走)
    const QString local = store.addFolder(QStringLiteral("flash"));
    store.moveToFolder(store.at(0).id, local);
    QCOMPARE(store.at(0).folder, nas);
    const QString sub = store.addFolder(QStringLiteral("子"), nas);
    store.moveToFolder(store.at(0).id, sub);
    QCOMPARE(store.at(0).folder, nas);
    QVERIFY(store.isOnlineFolder(sub));
    QVERIFY(!store.isOnlineFolder(local));

    // 导入的文件不能挪进在线文件夹、关联文件夹；在线文件夹里老版本留下的本机文件可以挪出来
    FileEntry loose;
    loose.name = QStringLiteral("loose");
    loose.path = saved;
    loose.id = store.add(loose);
    store.moveToFolder(loose.id, nas);
    QVERIFY(store.at(store.indexOf(loose.id)).folder.isEmpty());
    store.moveToFolder(loose.id, local);
    QCOMPARE(store.at(store.indexOf(loose.id)).folder, local);
    FileEntry legacy = loose;
    legacy.id.clear();
    legacy.folder = nas;
    legacy.id = store.add(legacy);
    store.moveToFolder(legacy.id, local);
    QCOMPARE(store.at(store.indexOf(legacy.id)).folder, local);
    // 文件夹也不能挪进在线文件夹；在线文件夹的子文件夹不能挪出来
    QVERIFY(!store.moveFolder(local, nas));
    QVERIFY(!store.moveFolder(sub, QString()));
    QVERIFY(!store.renameFolder(sub, QStringLiteral("改名")));
}

// 保存到本机的进度文字：百分比 · 已下 / 总大小 · 速度；还没收到数据是「正在连接…」；进度只在内存里
void TestRemoteFs::progressText()
{
    FileStore store;
    QSignalSpy spy(&store, &FileStore::progressChanged);
    store.setProgress(QStringLiteral("a"), {});
    QCOMPARE(store.progressText(QStringLiteral("a")), QStringLiteral("正在连接…"));
    store.setProgress(QStringLiteral("a"), {15 * 1024 * 1024, 352 * 1024 * 1024, 2.5 * 1024 * 1024});
    const QString text = store.progressText(QStringLiteral("a"));
    QVERIFY2(text.startsWith(QStringLiteral("4% · ")), qPrintable(text));
    QVERIFY2(text.endsWith(QStringLiteral("/s")), qPrintable(text));
    QVERIFY(!text.contains(QStringLiteral("正在保存")));
    store.setProgress(QStringLiteral("b"), {3 * 1024 * 1024, -1, 0});  // 不知道总大小、速度还没算出来
    QVERIFY(!store.progressText(QStringLiteral("b")).contains(QLatin1Char('%')));
    QVERIFY(!store.progressText(QStringLiteral("b")).contains(QStringLiteral("/s")));
    store.clearProgress(QStringLiteral("a"));
    QVERIFY(!store.hasProgress(QStringLiteral("a")));
    QCOMPARE(spy.count(), 4);
    QVERIFY(!QJsonDocument(store.toJson()).toJson().contains("received"));  // 不存进布局
}

// 在线位置关了(列文件夹一直没回音)：超时报错结束，文件区什么都不删(读失败时不知道哪些真没了)
void TestRemoteFs::listTimesOut()
{
    class Silent : public FakeTree
    {
    public:
        void list(const QString &path) override { listedPaths.append(path); }
    } silent;
    RemoteFolderSync sync(&silent, QStringLiteral("/Data"));
    sync.setRecursive(false);
    sync.setListTimeout(200);
    QSignalSpy finished(&sync, &RemoteFolderSync::finished);
    sync.start();
    QVERIFY(finished.wait(3000));
    QVERIFY(finished.first().at(1).toString().contains(QStringLiteral("连接超时")));
}

void TestRemoteFs::folderRemoteFollowsFolder()
{
    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("视频"));
    store.addFolder(QStringLiteral("2024"), folder);
    store.setFolderRemote(folder, QStringLiteral("c1:/Data/视频"));
    store.setFolderRemote(QStringLiteral("视频/2024"), QStringLiteral("c1:/Data/视频/2024"));
    // 存进布局再读出来还在
    FileStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.folderRemote(QStringLiteral("视频")), QStringLiteral("c1:/Data/视频"));
    // 改名、挪动跟着走
    QVERIFY(store.renameFolder(folder, QStringLiteral("录像")));
    QCOMPARE(store.folderRemote(QStringLiteral("录像")), QStringLiteral("c1:/Data/视频"));
    QCOMPARE(store.folderRemote(QStringLiteral("录像/2024")), QStringLiteral("c1:/Data/视频/2024"));
    QVERIFY(store.folderRemote(QStringLiteral("视频")).isEmpty());
    store.addFolder(QStringLiteral("设备"));
    QVERIFY(store.moveFolder(QStringLiteral("录像"), QStringLiteral("设备")));
    QCOMPARE(store.folderRemote(QStringLiteral("设备/录像")), QStringLiteral("c1:/Data/视频"));
    // 删除文件夹：它自己的关联去掉，子文件夹挪上去，关联跟着走
    store.removeFolder(QStringLiteral("设备/录像"));
    QVERIFY(store.folderRemote(QStringLiteral("设备/录像")).isEmpty());
    QCOMPARE(store.folderRemote(QStringLiteral("设备/2024")), QStringLiteral("c1:/Data/视频/2024"));
}

// 仅有 remoteGone 恢复、或仅有空/含本机文件子目录解绑时，applyLive 也必须发 changed()
void TestRemoteFs::applyLiveEmitsChangedOnRestoreAndDetach()
{
    FileStore store;
    const QString folder = store.addFolder(QStringLiteral("盘"));
    store.setFolderRemote(folder, QStringLiteral("c1:/Data"));
    FileEntry restored;
    restored.name = QStringLiteral("d");
    restored.path = QStringLiteral("/tmp/d.mp4");
    restored.remote = QStringLiteral("c1:/Data/d.mp4");
    restored.remoteGone = true;
    restored.folder = folder;
    store.add(restored);

    QSignalSpy changed(&store, &FileStore::changed);
    RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"),
                                {fakeItem(QStringLiteral("/Data/d.mp4"), false)});
    QVERIFY(!store.at(0).remoteGone);
    QCOMPARE(changed.size(), 1);

    // 远端删除了子文件夹，但里面留着本机文件(解绑而不是删文件夹)：也应发 changed()
    const QString sub = store.addFolder(QStringLiteral("旧"), folder);
    store.setFolderRemote(sub, QStringLiteral("c1:/Data/旧"));
    FileEntry local;
    local.name = QStringLiteral("mine");
    local.path = QStringLiteral("/tmp/mine.bin");
    local.folder = sub;
    store.add(local);
    changed.clear();
    RemoteFolderSync::applyLive(&store, folder, QStringLiteral("c1"), QStringLiteral("/Data"),
                                {fakeItem(QStringLiteral("/Data/d.mp4"), false)});
    QVERIFY(store.folders().contains(sub));
    QVERIFY(store.folderRemote(sub).isEmpty());
    QCOMPARE(changed.size(), 1);
}

// FileStore::update 拒绝把未保存的在线文件挪进本机目录时，不能顺便建出一个空本机文件夹
void TestRemoteFs::unsavedMoveRejectedWithoutStrayFolder()
{
    FileStore store;
    const QString nas = store.addFolder(QStringLiteral("NAS"));
    store.setFolderRemote(nas, QStringLiteral("c1:/"));
    FileEntry online;
    online.name = QStringLiteral("a");
    online.path = QStringLiteral("/nonexistent/a.bin");
    online.remote = QStringLiteral("c1:/a.bin");
    online.folder = nas;
    store.add(online);

    FileEntry attempt = store.at(0);
    attempt.folder = QStringLiteral("不应新建");
    store.update(0, attempt);
    QCOMPARE(store.at(0).folder, nas);
    QVERIFY(!store.folders().contains(QStringLiteral("不应新建")));
}

// 在线文件夹同步还在路上时断开/解绑，之后异步返回不能把文件夹复活
void TestRemoteFs::disconnectedFolderNotResurrected()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QPointer<QTcpSocket> pendingSocket;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        QTcpSocket *s = server.nextPendingConnection();
        auto *buf = new QByteArray;
        QObject::connect(s, &QTcpSocket::readyRead, s, [s, buf, &pendingSocket] {
            buf->append(s->readAll());
            if (buf->contains("\r\n\r\n"))
                pendingSocket = s;
        });
        QObject::connect(s, &QTcpSocket::disconnected, s, [s, buf] {
            delete buf;
            s->deleteLater();
        });
    });

    QTemporaryDir dir;
    RemoteConnectionStore conns(dir.filePath(QStringLiteral("s.ini")));
    const QString cid = conns.save(
        {QString(), QStringLiteral("webdav"), QStringLiteral("DAV"),
         QStringLiteral("http://127.0.0.1:%1/dav/").arg(server.serverPort()), QStringLiteral("u"), QString()},
        QStringLiteral("p"));

    FileStore store;
    const QString nas = store.addFolder(QStringLiteral("NAS"));
    store.setFolderRemote(nas, cid + QStringLiteral(":/"));

    QString error;
    RemoteFolderSync *sync =
        RemoteFolderSync::create(&conns, RemoteRef{cid, QStringLiteral("/")}, &store, nas, &store, &error, true);
    QVERIFY2(sync, qPrintable(error));
    QSignalSpy done(sync, &RemoteFolderSync::done);
    sync->start();
    QTRY_VERIFY(pendingSocket != nullptr);

    // 断开在线文件夹后再放行服务器响应
    store.setFolderRemote(nas, QString());
    store.removeFolder(nas);
    QVERIFY(!store.folders().contains(nas));

    const QByteArray body =
        "<?xml version=\"1.0\"?><d:multistatus xmlns:d=\"DAV:\">"
        "<d:response><d:href>/dav/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
        "<d:response><d:href>/dav/app.bin</d:href><d:propstat><d:prop><d:resourcetype/><d:getcontentlength>4</d:getcontentlength></d:prop></d:propstat></d:response>"
        "<d:response><d:href>/dav/%E5%AD%90/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype></d:prop></d:propstat></d:response>"
        "</d:multistatus>";
    pendingSocket->write("HTTP/1.1 207 Multi-Status\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
    pendingSocket->disconnectFromHost();

    QVERIFY(done.wait(3000));
    QCOMPARE(done.first().at(0).toInt(), 0);
    QCOMPARE(store.count(), 0);
    QVERIFY(!store.folders().contains(nas));
}

namespace {

// 等 FileAreaOps 的回调
QString waitFor(const std::function<void(FileAreaOps::Done)> &start)
{
    QString result = QStringLiteral("timeout");
    bool finished = false;
    start([&](const QString &error) {
        result = error;
        finished = true;
    });
    QDeadlineTimer deadline(5000);
    while (!finished && !deadline.hasExpired())
        QTest::qWait(10);
    return result;
}

void writeText(const QString &path, const QByteArray &text)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly))
        f.write(text);
}

int findByFile(const FileStore &store, const QString &fileName)
{
    for (int i = 0; i < store.count(); ++i)
        if (QFileInfo(store.at(i).path).fileName() == fileName
            || RemoteRef::parse(store.at(i).remote).path.section(QLatin1Char('/'), -1) == fileName)
            return i;
    return -1;
}

}  // namespace

// 关联本机目录里的新建、重命名、添加、删除都改电脑上的真实文件
void TestRemoteFs::areaOpsLinked()
{
    QStringList trashed;
    FileAreaOps::setTrashForTesting([&](const QString &path) {
        trashed.append(QFileInfo(path).fileName());
        return QFileInfo(path).isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
    });
    QTemporaryDir dir;
    writeText(dir.filePath("a.txt"), "a");
    writeText(dir.filePath("sub/b.txt"), "b");
    FileStore store;
    store.addFolder(QStringLiteral("L"));
    store.setFolderLocalPath(QStringLiteral("L"), dir.path());
    store.syncLinkedFolder(QStringLiteral("L"));
    QCOMPARE(store.count(), 2);
    FileAreaOps ops(&store, nullptr);
    QVERIFY(ops.isSourceRoot(QStringLiteral("L")));
    QVERIFY(!ops.isSourceRoot(QStringLiteral("L/sub")));
    QCOMPARE(ops.folderKind(QStringLiteral("L/sub")), FileAreaOps::Kind::Linked);

    QCOMPARE(waitFor([&](auto d) { ops.makeFolder(QStringLiteral("L"), QStringLiteral("新"), d); }), QString());
    QVERIFY(QFileInfo(dir.filePath("新")).isDir());
    QVERIFY(store.folders().contains(QStringLiteral("L/新")));

    // 改文件名：标签、编号留着
    const int a = findByFile(store, "a.txt");
    FileEntry tagged = store.at(a);
    tagged.tags = {QStringLiteral("T1")};
    store.update(a, tagged);
    QCOMPARE(waitFor([&](auto d) { ops.renameFile(tagged.id, QStringLiteral("c.txt"), d); }), QString());
    QVERIFY(QFile::exists(dir.filePath("c.txt")));
    QVERIFY(!QFile::exists(dir.filePath("a.txt")));
    QCOMPARE(store.at(store.indexOf(tagged.id)).tags, QStringList{QStringLiteral("T1")});
    QCOMPARE(store.at(store.indexOf(tagged.id)).name, QStringLiteral("c.txt"));

    // 改子文件夹名：里面的文件编号不变、路径跟着换
    const QString bId = store.at(findByFile(store, "b.txt")).id;
    QCOMPARE(waitFor([&](auto d) { ops.renameFolder(QStringLiteral("L/sub"), QStringLiteral("sub2"), d); }), QString());
    QVERIFY(QFile::exists(dir.filePath("sub2/b.txt")));
    QCOMPARE(store.at(store.indexOf(bId)).folder, QStringLiteral("L/sub2"));
    QCOMPARE(QDir::cleanPath(store.at(store.indexOf(bId)).path), QDir::cleanPath(dir.filePath("sub2/b.txt")));
    QVERIFY(!store.folders().contains(QStringLiteral("L/sub")));

    // 添加：复制进目录；同名的跳过
    QTemporaryDir outside;
    writeText(outside.filePath("x.bin"), "x");
    writeText(outside.filePath("pack/y.bin"), "y");
    writeText(outside.filePath("b.txt"), "other");
    QStringList skipped;
    bool added = false;
    ops.addPaths({outside.filePath("x.bin"), outside.filePath("pack"), outside.filePath("b.txt")}, QStringLiteral("L/sub2"),
                 [&](const QString &error, const QStringList &s) {
        QCOMPARE(error, QString());
        skipped = s;
        added = true;
    });
    QVERIFY(added);
    QCOMPARE(skipped, QStringList{QStringLiteral("b.txt")});
    QVERIFY(QFile::exists(dir.filePath("sub2/x.bin")));
    QVERIFY(QFile::exists(dir.filePath("sub2/pack/y.bin")));
    QVERIFY(findByFile(store, "y.bin") >= 0);
    QVERIFY(QFile::exists(outside.filePath("x.bin")));  // 原文件还在

    // 删除：移到回收站，文件区跟着去掉
    QCOMPARE(waitFor([&](auto d) { ops.removeFiles({tagged.id}, d); }), QString());
    QVERIFY(!QFile::exists(dir.filePath("c.txt")));
    QCOMPARE(store.indexOf(tagged.id), -1);
    QCOMPARE(waitFor([&](auto d) { ops.removeFolder(QStringLiteral("L/sub2"), d); }), QString());
    QVERIFY(!QFileInfo::exists(dir.filePath("sub2")));
    QVERIFY(!store.folders().contains(QStringLiteral("L/sub2")));
    QCOMPARE(store.indexOf(bId), -1);
    QCOMPARE(trashed, (QStringList{QStringLiteral("c.txt"), QStringLiteral("sub2")}));

    // 根只改文件区里的名字，不动电脑上的目录
    QVERIFY(!waitFor([&](auto d) { ops.removeFolder(QStringLiteral("L"), d); }).isEmpty());
    QCOMPARE(waitFor([&](auto d) { ops.renameFolder(QStringLiteral("L"), QStringLiteral("LL"), d); }), QString());
    QVERIFY(QFileInfo(dir.path()).isDir());
    QCOMPARE(store.folderLocalPath(QStringLiteral("LL")), QDir::cleanPath(dir.path()));
    FileAreaOps::setTrashForTesting(nullptr);
}

// 在线文件夹里的新建、重命名、添加(上传)、删除都在在线位置上做
// 在软件外改了名：关联目录、在线文件夹都认出来，原来的记录(编号、标签)留着；删一个加一个的不认
void TestRemoteFs::renamesKeepRecords()
{
    // 关联目录
    QTemporaryDir dir;
    writeText(dir.filePath("a.bin"), "aaaa");
    writeText(dir.filePath("old.bin"), "123");
    FileStore store;
    store.addFolder(QStringLiteral("L"));
    store.setFolderLocalPath(QStringLiteral("L"), dir.path());
    store.syncLinkedFolder(QStringLiteral("L"));
    int a = findByFile(store, "a.bin");
    FileEntry tagged = store.at(a);
    tagged.tags = {QStringLiteral("CRC:1")};
    tagged.favorite = true;
    store.update(a, tagged);
    const int old = findByFile(store, "old.bin");
    FileEntry oldTagged = store.at(old);
    oldTagged.tags = {QStringLiteral("CRC:2")};
    store.update(old, oldTagged);
    QDir().mkpath(dir.filePath("sub"));
    QVERIFY(QFile::rename(dir.filePath("a.bin"), dir.filePath("sub/b.bin")));  // 改名并挪进子目录
    QVERIFY(QFile::remove(dir.filePath("old.bin")));                            // 删一个、加一个(内容不同)
    writeText(dir.filePath("new.bin"), "45678");
    const FileStore::LocalSyncResult r = store.syncLinkedFolder(QStringLiteral("L"));
    QCOMPARE(r.renamed, 1);
    QCOMPARE(r.removed, 1);
    QCOMPARE(r.added, 1);
    const int at = store.indexOf(tagged.id);
    QVERIFY(at >= 0);
    QCOMPARE(store.at(at).tags, QStringList{QStringLiteral("CRC:1")});
    QVERIFY(store.at(at).favorite);
    QCOMPARE(store.at(at).name, QStringLiteral("b.bin"));
    QCOMPARE(store.at(at).folder, QStringLiteral("L/sub"));
    QCOMPARE(QDir::cleanPath(store.at(at).path), QDir::cleanPath(dir.filePath("sub/b.bin")));
    QCOMPARE(store.indexOf(oldTagged.id), -1);
    QVERIFY(store.at(findByFile(store, "new.bin")).tags.isEmpty());  // 标签不会挪到别的文件上

    // 在线文件夹
    FileStore online;
    const QString folder = online.addFolder(QStringLiteral("盘"));
    online.setFolderRemote(folder, QStringLiteral("c1:/D"));
    const auto item = [](const QString &path, qint64 size, qint64 mtime) {
        RemoteItem i = fakeItem(path, false);
        i.size = size;
        i.modified = QDateTime::fromMSecsSinceEpoch(mtime);
        return i;
    };
    RemoteFolderSync::applyLive(&online, folder, QStringLiteral("c1"), QStringLiteral("/D"),
                                {item("/D/fw.bin", 10, 1000), item("/D/x.bin", 20, 2000)});
    QCOMPARE(online.count(), 2);
    int fw = -1;
    for (int i = 0; i < online.count(); ++i)
        if (online.at(i).remote == QStringLiteral("c1:/D/fw.bin"))
            fw = i;
    QVERIFY(fw >= 0);
    FileEntry onlineTagged = online.at(fw);
    onlineTagged.tags = {QStringLiteral("V1")};
    online.update(fw, onlineTagged);
    // fw.bin 改名为 fw2.bin；x.bin 删了、来了个大小不同的 y.bin
    const auto res = RemoteFolderSync::applyLive(&online, folder, QStringLiteral("c1"), QStringLiteral("/D"),
                                                 {item("/D/fw2.bin", 10, 1000), item("/D/y.bin", 21, 3000)});
    QCOMPARE(res.renamed, 1);
    QCOMPARE(res.added, 1);
    QCOMPARE(res.removed, 1);
    const int moved = online.indexOf(onlineTagged.id);
    QVERIFY(moved >= 0);
    QCOMPARE(online.at(moved).remote, QStringLiteral("c1:/D/fw2.bin"));
    QCOMPARE(online.at(moved).tags, QStringList{QStringLiteral("V1")});
    QCOMPARE(online.at(moved).name, QStringLiteral("fw2"));
}

void TestRemoteFs::areaOpsOnline()
{
    QTemporaryDir remoteRoot;
    QTemporaryDir cacheHome;
    qputenv("XDG_CACHE_HOME", cacheHome.path().toUtf8());
    QStandardPaths::setTestModeEnabled(true);
    writeText(remoteRoot.filePath("fw/app.bin"), "app");
    FileStore store;
    store.addFolder(QStringLiteral("云"));
    store.setFolderRemote(QStringLiteral("云"), QStringLiteral("x:/"));
    store.addFolder(QStringLiteral("fw"), QStringLiteral("云"));
    store.setFolderRemote(QStringLiteral("云/fw"), QStringLiteral("x:/fw"));
    FileEntry app;
    app.name = QStringLiteral("app");
    app.folder = QStringLiteral("云/fw");
    app.remote = QStringLiteral("x:/fw/app.bin");
    app.path = RemoteConnectionStore::cachePath(RemoteRef::parse(app.remote));
    writeText(app.path, "app");  // 已保存到本机
    app.id = store.add(app);

    RemoteFileOps remote(&store, nullptr);
    const QString root = remoteRoot.path();
    remote.setFsFactoryForTesting([root](const QString &, QObject *parent) -> RemoteFs * {
        return new ThreadedRemoteFs([root] { return std::unique_ptr<BlockingRemote>(new LocalDirRemote(root)); }, parent);
    });
    FileAreaOps ops(&store, &remote);
    QVERIFY(ops.isSourceRoot(QStringLiteral("云")));
    QCOMPARE(ops.folderKind(QStringLiteral("云/fw")), FileAreaOps::Kind::Online);
    QCOMPARE(ops.fileKind(app.id), FileAreaOps::Kind::Online);
    QCOMPARE(store.onlineFolderRef(QStringLiteral("云/fw")), QStringLiteral("x:/fw"));

    QCOMPARE(waitFor([&](auto d) { ops.makeFolder(QStringLiteral("云/fw"), QStringLiteral("新"), d); }), QString());
    QVERIFY(QFileInfo(remoteRoot.filePath("fw/新")).isDir());
    QCOMPARE(store.folderRemote(QStringLiteral("云/fw/新")), QStringLiteral("x:/fw/新"));

    QCOMPARE(waitFor([&](auto d) { ops.renameFile(app.id, QStringLiteral("app2.bin"), d); }), QString());
    QVERIFY(QFile::exists(remoteRoot.filePath("fw/app2.bin")));
    QCOMPARE(store.at(store.indexOf(app.id)).remote, QStringLiteral("x:/fw/app2.bin"));
    QCOMPARE(store.at(store.indexOf(app.id)).name, QStringLiteral("app2"));
    const QString movedCache = RemoteConnectionStore::cachePath(RemoteRef::parse(QStringLiteral("x:/fw/app2.bin")));
    QCOMPARE(store.at(store.indexOf(app.id)).path, movedCache);  // 本机副本跟着改名
    QVERIFY(QFile::exists(movedCache));

    QCOMPARE(waitFor([&](auto d) { ops.renameFolder(QStringLiteral("云/fw"), QStringLiteral("fw2"), d); }), QString());
    QVERIFY(QFile::exists(remoteRoot.filePath("fw2/app2.bin")));
    QCOMPARE(store.at(store.indexOf(app.id)).remote, QStringLiteral("x:/fw2/app2.bin"));
    QCOMPARE(store.at(store.indexOf(app.id)).folder, QStringLiteral("云/fw2"));
    QCOMPARE(store.folderRemote(QStringLiteral("云/fw2")), QStringLiteral("x:/fw2"));
    QCOMPARE(store.folderRemote(QStringLiteral("云/fw2/新")), QStringLiteral("x:/fw2/新"));
    QVERIFY(QFile::exists(store.at(store.indexOf(app.id)).path));

    // 添加 = 上传(文件夹连里面的一起)；已有同名的跳过
    QTemporaryDir outside;
    writeText(outside.filePath("x.bin"), "x");
    writeText(outside.filePath("pack/inner/y.bin"), "y");
    writeText(outside.filePath("app2.bin"), "other");
    QSignalSpy changed(&ops, &FileAreaOps::onlineFolderChanged);
    QStringList skipped;
    QString addError = QStringLiteral("timeout");
    ops.addPaths({outside.filePath("x.bin"), outside.filePath("pack"), outside.filePath("app2.bin")}, QStringLiteral("云/fw2"),
                 [&](const QString &error, const QStringList &s) {
        addError = error;
        skipped = s;
    });
    QTRY_COMPARE_WITH_TIMEOUT(addError, QString(), 5000);
    QCOMPARE(skipped, QStringList{QStringLiteral("app2.bin")});
    QCOMPARE(changed.size(), 1);
    QCOMPARE(changed.at(0).at(0).toString(), QStringLiteral("云/fw2"));
    QVERIFY(QFile::exists(remoteRoot.filePath("fw2/x.bin")));
    QVERIFY(QFile::exists(remoteRoot.filePath("fw2/pack/inner/y.bin")));
    QCOMPARE(QFile(remoteRoot.filePath("fw2/app2.bin")).size(), 3);  // 没被覆盖

    // 在线文件夹里的本机文件：上传后换成在线文件
    FileEntry loose;
    loose.name = QStringLiteral("x2");
    loose.folder = QStringLiteral("云");
    loose.path = outside.filePath("x2.bin");
    writeText(loose.path, "x2");
    loose.id = store.add(loose);
    QCOMPARE(ops.fileKind(loose.id), FileAreaOps::Kind::Loose);
    QCOMPARE(waitFor([&](auto d) { ops.uploadLoose(loose.id, d); }), QString());
    QVERIFY(QFile::exists(remoteRoot.filePath("x2.bin")));
    QCOMPARE(store.indexOf(loose.id), -1);

    // 删除在在线位置上做，本机副本一起删
    QCOMPARE(waitFor([&](auto d) { ops.removeFiles({app.id}, d); }), QString());
    QVERIFY(!QFile::exists(remoteRoot.filePath("fw2/app2.bin")));
    QVERIFY(!QFile::exists(movedCache));
    QCOMPARE(store.indexOf(app.id), -1);
    QCOMPARE(waitFor([&](auto d) { ops.removeFolder(QStringLiteral("云/fw2"), d); }), QString());
    QVERIFY(!QFileInfo::exists(remoteRoot.filePath("fw2")));
    QVERIFY(!store.folders().contains(QStringLiteral("云/fw2")));
    QVERIFY(!store.folders().contains(QStringLiteral("云/fw2/新")));
    QVERIFY(QFileInfo(remoteRoot.path()).isDir());
}

QTEST_MAIN(TestRemoteFs)
#include "tst_remotefs.moc"
