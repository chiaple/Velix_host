#include <QtTest>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QSettings>
#include <QTemporaryDir>

#include "data/appplugin.h"

class TestAppPlugins : public QObject
{
    Q_OBJECT

private slots:
    void builtInCuratedCatalogIntegrity()
    {
        const QList<AppPlugin> catalog = AppPluginStore::builtInCatalog();
        QVERIFY(catalog.size() >= 7);

        QStringList ids;
        for (const AppPlugin &p : catalog) {
            QVERIFY(AppPlugin::isValidId(p.id));
            QVERIFY(!p.name.isEmpty());
            QVERIFY(!ids.contains(p.id));
            ids.append(p.id);
            if (p.isWebApp()) {
                QVERIFY(QUrl(p.url).isValid());
                QVERIFY(p.permissions.contains(QStringLiteral("network")));
                // 第三方网页娱乐/社交插件严禁自带硬件通道或发送权限
                QVERIFY(!p.permissions.contains(QStringLiteral("channels:read")));
                QVERIFY(!p.permissions.contains(QStringLiteral("device:send")));
            } else {
                QVERIFY(!p.html.isEmpty());
            }
        }
        // 内置推荐只放调试相关的(2026-12：去掉了 QQ、网易云音乐、B 站、番茄钟)
        for (const QString &id : {QStringLiteral("lcsc-datasheet"), QStringLiteral("regex101"),
                                  QStringLiteral("cppreference-zh"), QStringLiteral("mini-browser"),
                                  QStringLiteral("checksum-calc"), QStringLiteral("dev-scratchpad"),
                                  QStringLiteral("channel-watch-app")})
            QVERIFY2(ids.contains(id), qPrintable(id));
        for (const QString &id : {QStringLiteral("qq-web"), QStringLiteral("netease-music"),
                                  QStringLiteral("bilibili-mini"), QStringLiteral("pomodoro-focus")})
            QVERIFY2(!ids.contains(id), qPrintable(id));
    }

    void installEnableDisableStateAndUninstall()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());

        AppPluginStore store(root.path());
        const QList<AppPlugin> catalog = AppPluginStore::builtInCatalog();
        AppPlugin web;
        for (const AppPlugin &p : catalog) {
            if (p.id == QLatin1String("mini-browser")) {
                web = p;
                break;
            }
        }
        QString err;
        QVERIFY2(store.installOrUpdate(web, {}, &err), qPrintable(err));
        QVERIFY(store.isInstalled(QStringLiteral("mini-browser")));

        QVERIFY(store.savePluginState(QStringLiteral("mini-browser"),
                                      QJsonObject{{QStringLiteral("volume"), 0.8}}));
        QCOMPARE(store.loadPluginState(QStringLiteral("mini-browser")).value(QStringLiteral("volume")).toDouble(), 0.8);

        QVERIFY2(store.setEnabled(QStringLiteral("mini-browser"), false, &err), qPrintable(err));

        AppPluginStore reloaded(root.path());
        reloaded.reload();
        const auto found = reloaded.findInstalled(QStringLiteral("mini-browser"));
        QVERIFY(found.has_value());
        QCOMPARE(found->enabled, false);

        QVERIFY2(reloaded.uninstall(QStringLiteral("mini-browser"), &err), qPrintable(err));
        QVERIFY(!reloaded.isInstalled(QStringLiteral("mini-browser")));
    }

    // 撤下的内置推荐：升级后卸掉已装的(只卸那几个，只做一次)
    void retiredBuiltInsRemovedOnce()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("appplugins-retired"));
        QSettings().clear();
        QTemporaryDir root;
        QVERIFY(root.isValid());
        AppPluginStore store(root.path());
        AppPlugin qq;
        qq.id = QStringLiteral("qq-web");
        qq.name = QStringLiteral("QQ");
        qq.url = QStringLiteral("https://im.qq.com/");
        qq.permissions = {QStringLiteral("network")};
        QString err;
        QVERIFY2(store.installOrUpdate(qq, {}, &err), qPrintable(err));
        AppPlugin keep = AppPluginStore::builtInCatalog().first();
        QVERIFY2(store.installOrUpdate(keep, {}, &err), qPrintable(err));
        store.reload();

        QCOMPARE(store.removeRetiredBuiltIns(), QStringList{QStringLiteral("QQ")});
        QVERIFY(!store.isInstalled(QStringLiteral("qq-web")));
        QVERIFY(store.isInstalled(keep.id));
        // 之后用户自己再装同名的：不再删
        QVERIFY2(store.installOrUpdate(qq, {}, &err), qPrintable(err));
        QVERIFY(store.removeRetiredBuiltIns().isEmpty());
        QVERIFY(store.isInstalled(QStringLiteral("qq-web")));
        QSettings().clear();
    }

    void vxextExportParseImportAndSecurity()
    {
        QTemporaryDir srcRoot;
        QTemporaryDir dstRoot;
        QTemporaryDir pkgDir;
        QVERIFY(srcRoot.isValid() && dstRoot.isValid() && pkgDir.isValid());

        AppPluginStore writer(srcRoot.path());
        AppPlugin local;
        local.id = QStringLiteral("my-app");
        local.name = QStringLiteral("我的侧边栏工具");
        local.kind = QStringLiteral("local_app");
        local.html = QStringLiteral("<html><body>app-v1</body></html>");
        local.permissions = {QStringLiteral("theme:read"), QStringLiteral("storage")};

        QString err;
        const QByteArray bin("\x89PNG\r\n\x00\xFF", 8);
        QVERIFY2(writer.installOrUpdate(local, {{QStringLiteral("assets/logo.png"), bin}}, &err),
                 qPrintable(err));

        const QString pkgPath = pkgDir.filePath(QStringLiteral("my-app.vxext"));
        QVERIFY2(writer.exportPackage(local.id, pkgPath, &err), qPrintable(err));

        AppPluginStore reader(dstRoot.path());
        QString importedId;
        QVERIFY2(reader.importPackage(pkgPath, &importedId, &err), qPrintable(err));
        QCOMPARE(importedId, QStringLiteral("my-app"));
        const auto restored = reader.findInstalled(QStringLiteral("my-app"));
        QVERIFY(restored.has_value());
        QCOMPARE(restored->html, local.html);

        // 路径穿越校验
        const QJsonObject badPkg{
            {QStringLiteral("velixAppPlugin"), 1},
            {QStringLiteral("manifest"), QJsonObject{
                {QStringLiteral("id"), QStringLiteral("evil")},
                {QStringLiteral("name"), QStringLiteral("Evil")},
                {QStringLiteral("kind"), QStringLiteral("local_app")},
            }},
            {QStringLiteral("files"), QJsonObject{
                {QStringLiteral("index.html"), QJsonObject{{QStringLiteral("data"), QStringLiteral("ok")}}},
                {QStringLiteral("../outside.txt"), QJsonObject{{QStringLiteral("data"), QStringLiteral("bad")}}},
            }},
        };
        QVERIFY(!AppPluginStore::parsePackageJson(badPkg, nullptr, nullptr, &err));
    }

    void domainWhitelistAndPermissions()
    {
        const QStringList allowed{QStringLiteral("music.163.com"), QStringLiteral("*.music.126.net")};
        QVERIFY(AppPlugin::isHostAllowed(QStringLiteral("music.163.com"), allowed));
        QVERIFY(AppPlugin::isHostAllowed(QStringLiteral("p1.music.126.net"), allowed));
        QVERIFY(AppPlugin::isHostAllowed(QStringLiteral("music.126.net"), allowed));
        QVERIFY(!AppPlugin::isHostAllowed(QStringLiteral("evil.com"), allowed));
        QVERIFY(AppPlugin::isHostAllowed(QStringLiteral("anything.example.org"), {}));

        QVERIFY(AppPlugin::isDangerousPermission(QStringLiteral("device:send")));
        QVERIFY(AppPlugin::isDangerousPermission(QStringLiteral("channels:read")));
        QVERIFY(AppPlugin::isDangerousPermission(QStringLiteral("network")));
        QVERIFY(!AppPlugin::isDangerousPermission(QStringLiteral("storage")));
    }

    void remoteRegistryFetchAndSha256Install()
    {
        QTemporaryDir buildDir;
        QTemporaryDir installDir;
        QVERIFY(buildDir.isValid() && installDir.isValid());

        AppPluginStore builder(buildDir.path());
        AppPlugin sample;
        sample.id = QStringLiteral("remote-timer");
        sample.name = QStringLiteral("远程计时插件");
        sample.kind = QStringLiteral("local_app");
        sample.html = QStringLiteral("<html><body>remote-ok</body></html>");
        sample.permissions = {QStringLiteral("storage")};
        QVERIFY(builder.installOrUpdate(sample));
        const QByteArray pkgBytes = QJsonDocument(builder.exportPackageToJson(sample.id)).toJson(QJsonDocument::Compact);
        const QString validSha = QString::fromLatin1(
            QCryptographicHash::hash(pkgBytes, QCryptographicHash::Sha256).toHex()).toLower();

        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const quint16 port = server.serverPort();

        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (QTcpSocket *sock = server.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, pkgBytes, validSha, port] {
                    const QByteArray req = sock->readAll();
                    if (req.startsWith("GET /registry.json ")) {
                        const QJsonObject feed{{
                            QStringLiteral("plugins"), QJsonArray{
                                QJsonObject{
                                    {QStringLiteral("id"), QStringLiteral("remote-timer")},
                                    {QStringLiteral("name"), QStringLiteral("远程计时插件")},
                                    {QStringLiteral("kind"), QStringLiteral("local_app")},
                                    {QStringLiteral("downloadUrl"),
                                     QStringLiteral("http://127.0.0.1:%1/remote-timer.vxext").arg(port)},
                                    {QStringLiteral("sha256"), validSha},
                                },
                                QJsonObject{
                                    {QStringLiteral("id"), QStringLiteral("bad-hash-plugin")},
                                    {QStringLiteral("name"), QStringLiteral("校验失败插件")},
                                    {QStringLiteral("kind"), QStringLiteral("local_app")},
                                    {QStringLiteral("downloadUrl"),
                                     QStringLiteral("http://127.0.0.1:%1/remote-timer.vxext").arg(port)},
                                    {QStringLiteral("sha256"), QStringLiteral("0000000000000000")},
                                },
                            },
                        }};
                        const QByteArray body = QJsonDocument(feed).toJson(QJsonDocument::Compact);
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                    + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    } else if (req.startsWith("GET /remote-timer.vxext ")) {
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: "
                                    + QByteArray::number(pkgBytes.size()) + "\r\nConnection: close\r\n\r\n" + pkgBytes);
                    } else {
                        sock->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    }
                    sock->disconnectFromHost();
                });
            }
        });

        AppPluginStore store(installDir.path());
        QList<AppPlugin> catalog;
        QString err;
        QVERIFY2(store.fetchRemoteCatalog(
                     QStringLiteral("http://127.0.0.1:%1/registry.json").arg(port), &catalog, &err),
                 qPrintable(err));
        QCOMPARE(catalog.size(), 2);

        // 正确 SHA-256 安装成功
        QVERIFY2(store.installFromRemote(catalog.at(0), &err), qPrintable(err));
        QVERIFY(store.isInstalled(QStringLiteral("remote-timer")));

        // 错误 SHA-256 必须拦截
        QVERIFY(!store.installFromRemote(catalog.at(1), &err));
        QVERIFY(err.contains(QStringLiteral("SHA-256")));
    }
};

QTEST_MAIN(TestAppPlugins)
#include "tst_appplugins.moc"
