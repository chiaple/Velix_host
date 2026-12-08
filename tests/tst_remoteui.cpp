// 文件区的「在线位置」窗口(#10)：连上一个假的 WebDAV 服务器，列出文件、进文件夹、添加到文件区、再添加一次不重复。
// VELIX_SCREENSHOT=路径 时把窗口截图存下来
#include <QApplication>
#include <QMap>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>

#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "ui/remotebrowserdialog.h"
#include "ui/theme.h"

namespace {

// 匿名的 WebDAV：根目录有文件夹「固件」和文件 boot.bin；「固件」里有 app.bin
class FakeDav : public QObject
{
public:
    QTcpServer server;
    QMap<QString, QByteArray> uploaded;  // PUT 上来的：路径 → 内容
    FakeDav()
    {
        server.listen(QHostAddress::LocalHost);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = server.nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            connect(s, &QTcpSocket::readyRead, s, [this, s, buffer] {
                buffer->append(s->readAll());
                const int end = buffer->indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                const QByteArray head = buffer->left(end);
                const int lenAt = head.toLower().indexOf("content-length:");
                const int bodyLen = lenAt < 0 ? 0 : head.mid(lenAt + 15, head.indexOf('\r', lenAt) - lenAt - 15).trimmed().toInt();
                if (buffer->size() < end + 4 + bodyLen)
                    return;
                const QList<QByteArray> first = head.left(head.indexOf('\r')).split(' ');
                const QString path = QUrl::fromPercentEncoding(first.value(1));
                QByteArray status = "404 Not Found", body;
                auto response = [](const QByteArray &href, bool dir) {
                    return "<d:response><d:href>" + href + "</d:href><d:propstat><d:prop><d:resourcetype>"
                           + (dir ? QByteArray("<d:collection/>") : QByteArray()) + "</d:resourcetype>"
                           + (dir ? QByteArray() : QByteArray("<d:getcontentlength>4</d:getcontentlength>"))
                           + "</d:prop></d:propstat></d:response>";
                };
                if (first.value(0) == "PROPFIND" && path == QStringLiteral("/")) {
                    status = "207 Multi-Status";
                    body = "<d:multistatus xmlns:d=\"DAV:\">" + response("/", true)
                           + response("/%E5%9B%BA%E4%BB%B6/", true) + response("/boot.bin", false);
                    for (const QString &up : uploaded.keys())
                        body += response(QUrl::toPercentEncoding(up, "/"), false);
                    body += "</d:multistatus>";
                } else if (first.value(0) == "PROPFIND" && path == QStringLiteral("/固件/")) {
                    status = "207 Multi-Status";
                    body = "<d:multistatus xmlns:d=\"DAV:\">" + response("/%E5%9B%BA%E4%BB%B6/", true)
                           + response("/%E5%9B%BA%E4%BB%B6/app.bin", false) + "</d:multistatus>";
                } else if (first.value(0) == "PUT") {
                    uploaded.insert(path, buffer->mid(end + 4, bodyLen));
                    status = "201 Created";
                } else if (first.value(0) == "GET" && (path == QStringLiteral("/boot.bin") || path == QStringLiteral("/固件/app.bin"))) {
                    status = "200 OK";
                    body = "DATA";
                }
                s->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size())
                         + "\r\nConnection: close\r\n\r\n" + body);
                s->disconnectFromHost();
            });
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        });
    }
};

QListWidgetItem *itemNamed(QListWidget *list, const QString &name)
{
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->text() == name)
            return list->item(i);
    return nullptr;
}

}  // namespace

class TestRemoteUi : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void browseAndAdd();
    void kindPickerOffersAllKinds();
    void ftpFormFillsScheme();
    void cloudFormNeedsLogin();
    void uploadFiles();
};

void TestRemoteUi::browseAndAdd()
{
    FakeDav dav;
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    connections.save({QString(), "webdav", "测试服务器",
                      QStringLiteral("http://127.0.0.1:%1/").arg(dav.server.serverPort()), QString(), QString()},
                     QString());
    FileStore files;
    RemoteBrowserDialog dialog(&connections, &files, QStringLiteral("主控"));
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto *items = dialog.findChild<QListWidget *>("remoteItems");
    QTRY_COMPARE(items->count(), 2);
    QCOMPARE(items->item(0)->text(), QStringLiteral("固件"));  // 文件夹在前

    // 进文件夹
    emit items->itemDoubleClicked(items->item(0));
    QTRY_VERIFY(itemNamed(items, "app.bin"));
    if (const QByteArray shot = qgetenv("VELIX_SCREENSHOT"); !shot.isEmpty()) {
        items->item(0)->setSelected(true);
        QTest::qWait(100);
        dialog.grab().save(QString::fromLocal8Bit(shot));
    }
    items->clearSelection();
    itemNamed(items, "app.bin")->setSelected(true);
    QPushButton *add = nullptr;
    for (QPushButton *b : dialog.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("添加到文件区"))
            add = b;
    QVERIFY(add);
    QVERIFY(add->isEnabled());
    add->click();
    QTRY_COMPARE(files.count(), 1);
    QCOMPARE(files.at(0).name, QStringLiteral("app"));
    QCOMPARE(files.at(0).folder, QStringLiteral("主控"));
    QVERIFY(files.at(0).remote.isEmpty());  // 加到本机文件夹：普通本机文件，不记在线来源
    QByteArray data;
    QString error;
    QVERIFY2(files.at(0).read(&data, &error), qPrintable(error));
    QCOMPARE(data, QByteArray("DATA"));

    // 再添加一次：只更新缓存，不重复
    QTRY_VERIFY(add->isEnabled());
    add->click();
    QTRY_VERIFY(add->isEnabled());
    QCOMPARE(files.count(), 1);
}

void TestRemoteUi::ftpFormFillsScheme()
{
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    RemoteConnectionDialog dialog(&connections, RemoteConnection{});
    dialog.findChild<QPushButton *>("remoteKind_ftp")->click();
    dialog.findChild<QLineEdit *>("remoteUrl")->setText("192.168.1.10/pub");
    for (QPushButton *b : dialog.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("保存"))
            b->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    const RemoteConnection saved = *connections.find(dialog.savedId());
    QCOMPARE(saved.kind, QStringLiteral("ftp"));
    QCOMPARE(saved.url, QStringLiteral("ftp://192.168.1.10/pub"));
    QCOMPARE(saved.name, QStringLiteral("192.168.1.10"));
}

void TestRemoteUi::kindPickerOffersAllKinds()
{
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    RemoteConnectionDialog dialog(&connections, RemoteConnection{});
    for (const char *kind : {"dropbox", "googledrive", "box", "onedrive", "webdav", "ftp", "sftp", "smb", "sharepoint"}) {
        auto *button = dialog.findChild<QPushButton *>(QStringLiteral("remoteKind_") + QLatin1String(kind));
        QVERIFY2(button, kind);
        QCOMPARE(button->isEnabled(), RemoteConnection::supportedKinds().contains(QLatin1String(kind)));
    }
}

void TestRemoteUi::uploadFiles()
{
    FakeDav dav;
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    connections.save({QString(), "webdav", "测试服务器",
                      QStringLiteral("http://127.0.0.1:%1/").arg(dav.server.serverPort()), QString(), QString()},
                     QString());
    FileStore files;
    const QString onlineFolder = files.addFolder(QStringLiteral("服务器"));
    files.setFolderRemote(onlineFolder, QStringLiteral("x:/"));
    RemoteBrowserDialog dialog(&connections, &files, onlineFolder);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *items = dialog.findChild<QListWidget *>("remoteItems");
    auto *upload = dialog.findChild<QPushButton *>("remoteUpload");
    QTRY_COMPARE(items->count(), 2);
    QVERIFY(upload->isEnabled());

    QFile local(dir.filePath("录制 1.csv"));
    QVERIFY(local.open(QIODevice::WriteOnly));
    local.write("t,v\n0,1\n");
    local.close();
    dialog.uploadFiles({local.fileName()});
    QTRY_COMPARE(dav.uploaded.value(QStringLiteral("/录制 1.csv")), QByteArray("t,v\n0,1\n"));
    // 传完刷新：新文件出现在列表里
    QTRY_VERIFY(itemNamed(items, QStringLiteral("录制 1.csv")));
    QTRY_VERIFY(upload->isEnabled());

    // 添加为在线文件：不下载，文件区里记下来源；不算「本机不存在」的文件
    items->clearSelection();
    itemNamed(items, QStringLiteral("boot.bin"))->setSelected(true);
    auto *addOnline = dialog.findChild<QPushButton *>("remoteAddOnline");
    QVERIFY(addOnline->isEnabled());
    addOnline->click();
    addOnline->click();  // 再点一次不重复
    QCOMPARE(files.count(), 1);
    QVERIFY(!files.at(0).remote.isEmpty());
    QVERIFY(!QFile::exists(files.at(0).path));
    QCOMPARE(files.missingCount(), 0);
}

void TestRemoteUi::cloudFormNeedsLogin()
{
    QTemporaryDir dir;
    RemoteConnectionStore connections(dir.filePath("s.ini"));
    RemoteConnectionDialog dialog(&connections, RemoteConnection{});
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    dialog.findChild<QPushButton *>("remoteKind_onedrive")->click();
    // 云存储：不填地址、账号，填应用 ID 然后登录
    QVERIFY(!dialog.findChild<QLineEdit *>("remoteUrl")->isVisible());
    QVERIFY(!dialog.findChild<QLineEdit *>("remoteUser")->isVisible());
    QVERIFY(!dialog.findChild<QLineEdit *>("remotePassword")->isVisible());
    QVERIFY(dialog.findChild<QLineEdit *>("remoteClientId")->isVisible());
    QVERIFY(dialog.findChild<QPushButton *>("remoteLogin")->isVisible());
    dialog.findChild<QLineEdit *>("remoteClientId")->setText("abc");
    if (const QByteArray shot = qgetenv("VELIX_SCREENSHOT_CLOUD"); !shot.isEmpty())
        dialog.grab().save(QString::fromLocal8Bit(shot));
    // 没登录不能保存
    for (QPushButton *button : dialog.findChildren<QPushButton *>())
        if (button->text() == QStringLiteral("保存"))
            button->click();
    QVERIFY(dialog.isVisible());
    QVERIFY(connections.connections().isEmpty());

    // SharePoint 要站点地址
    RemoteConnectionDialog sp(&connections, RemoteConnection{});
    sp.show();
    QVERIFY(QTest::qWaitForWindowExposed(&sp));
    sp.findChild<QPushButton *>("remoteKind_sharepoint")->click();
    QVERIFY(sp.findChild<QLineEdit *>("remoteUrl")->isVisible());
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    Theme::apply(app);
    TestRemoteUi test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_remoteui.moc"
