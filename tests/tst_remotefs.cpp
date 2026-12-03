// 文件区的在线位置(#10)：连接的保存、WebDAV 列目录 / 下载(用一个假的 WebDAV 服务器)、缓存路径
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include "comm/remotefs.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"

namespace {

// 最简单的 WebDAV 服务器：/dav/ 下有一个文件夹「固件」和文件「说明 1.txt」；要求 Basic 认证 user:pass
class FakeDav : public QObject
{
public:
    QTcpServer server;
    QByteArray lastMethod;
    QByteArray lastPath;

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

class TestRemoteFs : public QObject
{
    Q_OBJECT
private slots:
    void parseMultiStatus();
    void refAndCachePath();
    void storeKeepsConnectionsAndPasswords();
    void webDavListAndDownload();
    void webDavWrongPassword();
    void fileEntryKeepsRemote();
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
        id = store.save({QString(), "webdav", "坚果云", "https://dav.jianguoyun.com/dav/", "me"}, "secret");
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

void TestRemoteFs::fileEntryKeepsRemote()
{
    FileStore store;
    FileEntry entry;
    entry.name = "固件";
    entry.path = "/cache/abc/fw/app.bin";
    entry.remote = "abc:/fw/app.bin";
    store.add(entry);
    FileStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.at(0).remote, QStringLiteral("abc:/fw/app.bin"));
}

QTEST_MAIN(TestRemoteFs)
#include "tst_remotefs.moc"
