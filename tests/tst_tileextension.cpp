#include <QtTest>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "ai/agenttools.h"
#include "data/channelstore.h"
#include "data/tileextension.h"

#include <cmath>
#include <limits>

class TestTileExtension : public QObject
{
    Q_OBJECT

private slots:
    void manifestAndSecurityValidation()
    {
        QVERIFY(TileExtension::isValidId(QStringLiteral("ab")));
        QVERIFY(TileExtension::isValidId(QStringLiteral("motor-gauge")));
        QVERIFY(TileExtension::isValidId(QStringLiteral("01_panel")));
        QVERIFY(!TileExtension::isValidId(QStringLiteral("a")));
        QVERIFY(!TileExtension::isValidId(QStringLiteral("MotorGauge")));
        QVERIFY(!TileExtension::isValidId(QStringLiteral("-leading")));
        QVERIFY(!TileExtension::isValidId(QStringLiteral("bad/id")));

        QVERIFY(TileExtension::isValidRelativePath(QStringLiteral("index.html")));
        QVERIFY(TileExtension::isValidRelativePath(QStringLiteral("assets/logo.png")));
        QVERIFY(!TileExtension::isValidRelativePath(QString()));
        QVERIFY(!TileExtension::isValidRelativePath(QStringLiteral("/etc/passwd")));
        QVERIFY(!TileExtension::isValidRelativePath(QStringLiteral("../escape.html")));
        QVERIFY(!TileExtension::isValidRelativePath(QStringLiteral("dir/../escape.html")));
        QVERIFY(!TileExtension::isValidRelativePath(QStringLiteral("win\\path.js")));
        QVERIFY(!TileExtension::isValidRelativePath(QStringLiteral("C:/temp/a.html")));

        QVERIFY(TileExtension::isDangerousPermission(QStringLiteral("device:send")));
        QVERIFY(TileExtension::isDangerousPermission(QStringLiteral("automation")));
        QVERIFY(TileExtension::isDangerousPermission(QStringLiteral("network")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("channels:read")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("terminal:read")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("frames:read")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("timewindow:control")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("theme:read")));
        QVERIFY(!TileExtension::isDangerousPermission(QStringLiteral("storage")));
        for (const QString &perm : {QStringLiteral("terminal:read"), QStringLiteral("frames:read"), QStringLiteral("timewindow:control")})
            QVERIFY(!TileExtension::permissionLabel(perm).isEmpty());

        const auto futureApi = TileExtension::fromManifestJson(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("future-tile")},
            {QStringLiteral("name"), QStringLiteral("Future")},
            {QStringLiteral("minApiVersion"), 99},
        });
        QVERIFY(futureApi.has_value());
        QCOMPARE(futureApi->minApiVersion, 99);
        QVERIFY(!futureApi->isApiCompatible());
        QCOMPARE(futureApi->toManifestJson().value(QStringLiteral("minApiVersion")).toInt(), 99);

        const auto v2Api = TileExtension::fromManifestJson(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("v2-tile")},
            {QStringLiteral("name"), QStringLiteral("V2")},
            {QStringLiteral("minApiVersion"), 2},
            {QStringLiteral("permissions"), QJsonArray{QStringLiteral("terminal:read"), QStringLiteral("frames:read"), QStringLiteral("timewindow:control")}},
        });
        QVERIFY(v2Api.has_value());
        QVERIFY(v2Api->isApiCompatible());
        QCOMPARE(v2Api->permissions.size(), 3);

        QString error;
        const auto bad = TileExtension::fromManifestJson(
            QJsonObject{{QStringLiteral("id"), QStringLiteral("ok-id")},
                        {QStringLiteral("name"), QStringLiteral("Test")},
                        {QStringLiteral("entry"), QStringLiteral("../evil.html")}},
            &error);
        QVERIFY(!bad.has_value());
        QVERIFY(!error.isEmpty());

        const auto good = TileExtension::fromManifestJson(QJsonObject{
            {QStringLiteral("id"), QStringLiteral("ok-id")},
            {QStringLiteral("name"), QStringLiteral("测试控件")},
            {QStringLiteral("permissions"), QJsonArray{QStringLiteral("channels:read"),
                                                       QStringLiteral("unknown-perm"),
                                                       QStringLiteral("automation")}},
            {QStringLiteral("defaultSize"), QJsonArray{72, 42}},
        });
        QVERIFY(good.has_value());
        QCOMPARE(good->defaultSize, QSize(72, 42));
        QCOMPARE(good->permissions, QStringList({QStringLiteral("channels:read"), QStringLiteral("automation")}));
    }

    void starterTemplates()
    {
        for (const QString &kind : {QStringLiteral("gauge"), QStringLiteral("dashboard"), QStringLiteral("blank")}) {
            const TileExtension tpl = TileExtensionStore::createStarterTemplate(
                QStringLiteral("tpl-") + kind, QStringLiteral("模板 ") + kind, kind);
            QVERIFY(TileExtension::isValidId(tpl.id));
            QVERIFY(!tpl.html.isEmpty());
            QVERIFY(tpl.html.contains(QStringLiteral("velix")));
        }
    }

    void packageExportParseAndManagedIsolation()
    {
        QTemporaryDir srcRoot;
        QTemporaryDir dstRoot;
        QTemporaryDir pkgDir;
        QVERIFY(srcRoot.isValid() && dstRoot.isValid() && pkgDir.isValid());

        TileExtensionStore writer(srcRoot.path());
        TileExtension ext = TileExtensionStore::createStarterTemplate(
            QStringLiteral("my-meter"), QStringLiteral("功率计"), QStringLiteral("blank"));
        ext.html = QStringLiteral("<!doctype html><html><body>power-v1</body></html>");
        const QByteArray binAsset("\x89PNG\r\n\x1a\n\x00\x01\x02", 11);
        QString err;
        QVERIFY2(writer.installOrUpdate(ext, {{QStringLiteral("assets/icon.bin"), binAsset}}, &err),
                 qPrintable(err));

        const QString pkgPath = pkgDir.filePath(QStringLiteral("my-meter.velixtile"));
        QVERIFY2(writer.exportPackage(ext.id, pkgPath, &err), qPrintable(err));
        QVERIFY(QFile::exists(pkgPath));

        TileExtensionStore reader(dstRoot.path());
        QString importedId;
        QVERIFY2(reader.importPackage(pkgPath, &importedId, &err), qPrintable(err));
        QCOMPARE(importedId, QStringLiteral("my-meter"));

        // 删掉原 .velixtile 文件及原扩展目录，导入到软件托管的控件完全不受影响
        QVERIFY(QFile::remove(pkgPath));
        QVERIFY(writer.remove(ext.id));

        TileExtensionStore reloadedReader(dstRoot.path());
        reloadedReader.reload();
        const auto found = reloadedReader.find(QStringLiteral("my-meter"));
        QVERIFY(found.has_value());
        QVERIFY(!found->isDevLinked());
        QCOMPARE(found->html, ext.html);
        QFile copiedBin(QDir(found->dirPath).filePath(QStringLiteral("assets/icon.bin")));
        QVERIFY(copiedBin.open(QIODevice::ReadOnly));
        QCOMPARE(copiedBin.readAll(), binAsset);
    }

    void externalDevHotWatchAndAdoptIsolation()
    {
        QTemporaryDir storeDir;
        QTemporaryDir externalParent;
        QVERIFY(storeDir.isValid() && externalParent.isValid());

        const QString extDir = externalParent.filePath(QStringLiteral("osc-panel"));
        TileExtensionStore store(storeDir.path());
        const TileExtension tpl = TileExtensionStore::createStarterTemplate(
            QStringLiteral("osc-panel"), QStringLiteral("外部热监听面板"), QStringLiteral("blank"));
        QString err;
        QVERIFY2(store.createExternalDevProject(extDir, tpl, &err), qPrintable(err));
        QVERIFY(QFile::exists(QDir(extDir).filePath(QStringLiteral("velix.d.ts"))));
        const QString dtsContent = TileExtensionStore::sdkTypeDefinitions();
        QVERIFY(dtsContent.contains(QStringLiteral("interface VelixSdk")));
        QVERIFY(dtsContent.contains(QStringLiteral("range(nameOrIndex?: number | string, opts?: VelixChannelRangeOptions)")));

        // 打包导出应自动忽略开发辅助文件 velix.d.ts
        const QJsonObject exportedPkg = store.exportPackageToJson(QStringLiteral("osc-panel"), &err);
        QVERIFY(!exportedPkg.isEmpty());
        QVERIFY(!exportedPkg.value(QStringLiteral("files")).toObject().contains(QStringLiteral("velix.d.ts")));

        auto cur = store.find(QStringLiteral("osc-panel"));
        QVERIFY(cur.has_value());
        QVERIFY(cur->isDevLinked());
        QCOMPARE(cur->sourceDir, QDir(extDir).absolutePath());

        // 模拟外部编辑器保存修改 index.html -> 触发热监听自动重载
        QSignalSpy upsertedSpy(&store, &TileExtensionStore::extensionUpserted);
        const QString entryPath = QDir(extDir).filePath(QStringLiteral("index.html"));
        {
            QFile f(entryPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("<html><body>hot-reloaded-v2</body></html>");
        }
        QTRY_VERIFY_WITH_TIMEOUT(upsertedSpy.count() >= 1, 3000);
        cur = store.find(QStringLiteral("osc-panel"));
        QVERIFY(cur.has_value());
        QCOMPARE(cur->html, QStringLiteral("<html><body>hot-reloaded-v2</body></html>"));

        // 模拟 VS Code 原子写入（写临时文件再替换原文件）
        upsertedSpy.clear();
        const QString tmpPath = QDir(extDir).filePath(QStringLiteral("index.html.tmp"));
        {
            QFile f(tmpPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("<html><body>atomic-save-v3</body></html>");
        }
        QVERIFY(QFile::remove(entryPath));
        QVERIFY(QFile::rename(tmpPath, entryPath));
        QTRY_VERIFY_WITH_TIMEOUT(upsertedSpy.count() >= 1, 3000);
        cur = store.find(QStringLiteral("osc-panel"));
        QVERIFY(cur.has_value());
        QCOMPARE(cur->html, QStringLiteral("<html><body>atomic-save-v3</body></html>"));

        // 转为软件独立托管 -> 修改并删光原外部目录后，软件内控件彻底不受影响
        QVERIFY2(store.adoptDevFolder(QStringLiteral("osc-panel"), &err), qPrintable(err));
        cur = store.find(QStringLiteral("osc-panel"));
        QVERIFY(cur.has_value());
        QVERIFY(!cur->isDevLinked());

        {
            QFile f(entryPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("<html><body>external-mutated-after-adopt</body></html>");
        }
        QDir(extDir).removeRecursively();
        QTest::qWait(250);

        cur = store.find(QStringLiteral("osc-panel"));
        QVERIFY(cur.has_value());
        QCOMPARE(cur->html, QStringLiteral("<html><body>atomic-save-v3</body></html>"));

        // 再验证 importFromFolder 直接以托管方式导入另一个外部文件夹
        const QString folder2 = externalParent.filePath(QStringLiteral("folder-import"));
        QVERIFY(QDir().mkpath(folder2));
        {
            QFile mf(QDir(folder2).filePath(QStringLiteral("manifest.json")));
            QVERIFY(mf.open(QIODevice::WriteOnly));
            mf.write(R"({"id":"imported-direct","name":"直接导入","entry":"index.html"})");
            QFile hf(QDir(folder2).filePath(QStringLiteral("index.html")));
            QVERIFY(hf.open(QIODevice::WriteOnly));
            hf.write("<html><body>copied-once</body></html>");
        }
        QString importedId;
        QVERIFY2(store.importFromFolder(folder2, &importedId, &err), qPrintable(err));
        QCOMPARE(importedId, QStringLiteral("imported-direct"));
        QDir(folder2).removeRecursively();
        store.reload();
        const auto direct = store.find(QStringLiteral("imported-direct"));
        QVERIFY(direct.has_value());
        QVERIFY(!direct->isDevLinked());
        QCOMPARE(direct->html, QStringLiteral("<html><body>copied-once</body></html>"));
    }

    void workspaceLinkedBundleRoundTrip()
    {
        QTemporaryDir srcRoot;
        QTemporaryDir dstRoot;
        QVERIFY(srcRoot.isValid() && dstRoot.isValid());

        TileExtensionStore srcStore(srcRoot.path());
        TileExtension custom = TileExtensionStore::createStarterTemplate(
            QStringLiteral("demo-meter"), QStringLiteral("示范仪表"), QStringLiteral("gauge"));
        QString err;
        QVERIFY2(srcStore.installOrUpdate(custom, {}, &err), qPrintable(err));

        const QJsonObject wsLayout{
            {QStringLiteral("pages"), QJsonArray{
                QJsonObject{{QStringLiteral("name"), QStringLiteral("主页面")},
                            {QStringLiteral("tiles"), QJsonArray{
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("waveform")}},
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("custom:demo-meter")}},
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("custom:demo-meter")}},
                            }}},
            }},
        };

        const QStringList refs = TileExtensionStore::referencedCustomTileIds(wsLayout);
        QCOMPARE(refs, QStringList({QStringLiteral("demo-meter")}));

        QJsonArray bundled;
        for (const QString &id : refs) {
            const QJsonObject pkg = srcStore.exportPackageToJson(id, &err);
            QVERIFY2(!pkg.isEmpty(), qPrintable(err));
            bundled.append(pkg);
        }
        QCOMPARE(bundled.size(), 1);

        TileExtensionStore dstStore(dstRoot.path());
        for (const QJsonValue &v : bundled) {
            QString installedId;
            QVERIFY2(dstStore.importPackageJson(v.toObject(), &installedId, &err), qPrintable(err));
            QCOMPARE(installedId, QStringLiteral("demo-meter"));
        }
        const auto restored = dstStore.find(QStringLiteral("demo-meter"));
        QVERIFY(restored.has_value());
        QCOMPARE(restored->name, QStringLiteral("示范仪表"));
    }

    void aiToolManageCustomTiles()
    {
        QTemporaryDir root;
        QTemporaryDir pkgDir;
        QVERIFY(root.isValid() && pkgDir.isValid());
        TileExtensionStore store(root.path());
        Ai::ToolHost host;
        host.customTiles = &store;

        const auto created = Ai::executeTool(
            {QStringLiteral("c1"), QStringLiteral("manage_custom_tiles"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("upsert")},
                {QStringLiteral("id"), QStringLiteral("ai-card")},
                {QStringLiteral("name"), QStringLiteral("AI 卡片")},
                {QStringLiteral("html"), QStringLiteral("<html><body>AI Tile</body></html>")},
                {QStringLiteral("permissions"), QJsonArray{QStringLiteral("channels:read"), QStringLiteral("storage")}},
                {QStringLiteral("w"), 70},
                {QStringLiteral("h"), 40},
            }},
            host);
        QVERIFY2(created.ok, qPrintable(created.output));
        QVERIFY(created.output.contains(QStringLiteral("custom:ai-card")));

        const auto listed = Ai::executeTool(
            {QStringLiteral("c2"), QStringLiteral("manage_custom_tiles"), QJsonObject{{QStringLiteral("action"), QStringLiteral("list")}}},
            host);
        QVERIFY(listed.ok && listed.output.contains(QStringLiteral("ai-card")));

        const auto got = Ai::executeTool(
            {QStringLiteral("c3"), QStringLiteral("manage_custom_tiles"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("get")},
                {QStringLiteral("id"), QStringLiteral("ai-card")},
            }},
            host);
        QVERIFY(got.ok && got.output.contains(QStringLiteral("AI Tile")));

        const QString pkgPath = pkgDir.filePath(QStringLiteral("ai-card.velixtile"));
        const auto exported = Ai::executeTool(
            {QStringLiteral("c4"), QStringLiteral("manage_custom_tiles"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("export")},
                {QStringLiteral("id"), QStringLiteral("ai-card")},
                {QStringLiteral("path"), pkgPath},
            }},
            host);
        QVERIFY(exported.ok && QFile::exists(pkgPath));

        const auto removed = Ai::executeTool(
            {QStringLiteral("c5"), QStringLiteral("manage_custom_tiles"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("remove")},
                {QStringLiteral("id"), QStringLiteral("ai-card")},
            }},
            host);
        QVERIFY(removed.ok && !store.contains(QStringLiteral("ai-card")));

        const auto imported = Ai::executeTool(
            {QStringLiteral("c6"), QStringLiteral("manage_custom_tiles"), QJsonObject{
                {QStringLiteral("action"), QStringLiteral("import")},
                {QStringLiteral("path"), pkgPath},
            }},
            host);
        QVERIFY(imported.ok && store.contains(QStringLiteral("ai-card")));
    }

    void channelRangeExactAndDecimation()
    {
        ChannelStore store(20000);
        store.applyMeta({{QStringLiteral("voltage"), QStringLiteral("V")}});

        QList<QList<float>> frames;
        frames.reserve(10000);
        for (int i = 0; i < 10000; ++i) {
            float v = float(std::sin(double(i) * 0.05) * 10.0);
            if (i == 2345)
                v = 999.5f;
            else if (i == 6789)
                v = -888.25f;
            else if (i == 9995)
                v = std::numeric_limits<float>::quiet_NaN();
            frames.append(QList<float>{v});
        }
        store.appendFrames(frames);

        // 1. 精确区间查询（点数量 <= targetPoints）
        const QJsonObject exact = TileExtension::queryChannelRange(
            &store, QStringLiteral("voltage"), 9990, 10, 50);
        QCOMPARE(exact.value(QStringLiteral("index")).toInt(), 0);
        QCOMPARE(exact.value(QStringLiteral("name")).toString(), QStringLiteral("voltage"));
        QCOMPARE(exact.value(QStringLiteral("unit")).toString(), QStringLiteral("V"));
        QCOMPARE(exact.value(QStringLiteral("decimated")).toBool(), false);
        QCOMPARE(exact.value(QStringLiteral("firstFrame")).toInteger(), qint64(9990));
        QCOMPARE(exact.value(QStringLiteral("lastFrame")).toInteger(), qint64(9999));
        QCOMPARE(exact.value(QStringLiteral("sampleCount")).toInteger(), qint64(10));
        const QJsonArray exactFrames = exact.value(QStringLiteral("frames")).toArray();
        const QJsonArray exactVals = exact.value(QStringLiteral("values")).toArray();
        QCOMPARE(exactFrames.size(), 10);
        QCOMPARE(exactVals.size(), 10);
        QCOMPARE(exactFrames.at(0).toInteger(), qint64(9990));
        QVERIFY(exactVals.at(5).isNull()); // frame 9995 为 NaN -> null

        // 2. 大数据 min-max 降采样保留极端尖峰且不越界
        const QJsonObject decimated = TileExtension::queryChannelRange(
            &store, 0, 0, 10000, 200);
        QCOMPARE(decimated.value(QStringLiteral("decimated")).toBool(), true);
        QCOMPARE(decimated.value(QStringLiteral("sampleCount")).toInteger(), qint64(10000));
        const QJsonArray decFrames = decimated.value(QStringLiteral("frames")).toArray();
        const QJsonArray decVals = decimated.value(QStringLiteral("values")).toArray();
        QVERIFY(!decVals.isEmpty());
        QVERIFY(decVals.size() <= 200);
        QCOMPARE(decFrames.size(), decVals.size());

        bool sawMaxSpike = false;
        bool sawMinSpike = false;
        qint64 prevFrame = -1;
        for (int i = 0; i < decVals.size(); ++i) {
            const qint64 f = decFrames.at(i).toInteger();
            QVERIFY(f >= prevFrame);
            prevFrame = f;
            if (!decVals.at(i).isNull()) {
                const double val = decVals.at(i).toDouble();
                if (std::abs(val - 999.5) < 0.01)
                    sawMaxSpike = true;
                if (std::abs(val - (-888.25)) < 0.01)
                    sawMinSpike = true;
            }
        }
        QVERIFY(sawMaxSpike);
        QVERIFY(sawMinSpike);

        // 3. fromFrame < 0 读取最近 N 帧 & 无效通道兜底
        const QJsonObject latest = TileExtension::queryChannelRange(&store, 0, -1, 50, 100);
        QCOMPARE(latest.value(QStringLiteral("firstFrame")).toInteger(), qint64(9950));
        QCOMPARE(latest.value(QStringLiteral("lastFrame")).toInteger(), qint64(9999));

        const QJsonObject missing = TileExtension::queryChannelRange(&store, QStringLiteral("no_such_ch"), -1, 50, 100);
        QCOMPARE(missing.value(QStringLiteral("index")).toInt(), -1);
        QVERIFY(missing.value(QStringLiteral("values")).toArray().isEmpty());
    }
};

QTEST_MAIN(TestTileExtension)
#include "tst_tileextension.moc"
