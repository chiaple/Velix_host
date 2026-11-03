// 导出 / 导入配置文件：打包、拆包，以及流程、文件区按方案合并
#include <QJsonArray>
#include <QTest>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>

#include "data/configbundle.h"
#include "data/safeconfigfile.h"

namespace {

QJsonObject profile(const QString &id, const QString &name, const QString &flowName, const QString &fileName)
{
    return {{"id", id},
            {"name", name},
            {"automation", QJsonObject{{"flows", QJsonArray{QJsonObject{{"name", flowName}}}}}},
            {"files", QJsonArray{QJsonObject{{"name", fileName}}}}};
}

QJsonObject find(const QJsonObject &profiles, const QString &id)
{
    for (const QJsonValue &value : profiles.value("list").toArray()) {
        if (value.toObject().value("id").toString() == id)
            return value.toObject();
    }
    return {};
}

QString flowName(const QJsonObject &profile)
{
    return profile.value("automation").toObject().value("flows").toArray().at(0).toObject().value("name").toString();
}

QString fileName(const QJsonObject &profile)
{
    return profile.value("files").toArray().at(0).toObject().value("name").toString();
}

} // namespace

class TestConfigBundle : public QObject
{
    Q_OBJECT

private slots:
    void fileRoundTrip();
    void rejectsOtherFiles();
    void splitProfiles();
    void mergeOnlyFlowsKeepsFiles();
    void mergeAddsNewProfiles();
    void mergeKeepsCurrentWhenFlowsNotImported();
    void safeConfigRecoversBackup();
    void backupFailureKeepsOriginal();
};

void TestConfigBundle::safeConfigRecoversBackup()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("layout.json");
    const QJsonObject first{{"version", 3}, {"pages", QJsonArray()}};
    const QJsonObject second{{"version", 3}, {"layoutLocked", true}};
    QString error;
    QVERIFY(SafeConfigFile::write(path, first, &error));
    QVERIFY(SafeConfigFile::write(path, second, &error));
    QCOMPARE(SafeConfigFile::read(path), second);
    QVERIFY(SafeConfigFile::write(path, second, &error)); // 重复保存不挤掉上一版
    QCOMPARE(SafeConfigFile::read(path + ".bak"), first);
    QFile damaged(path);
    QVERIFY(damaged.open(QIODevice::WriteOnly));
    damaged.write("{truncated");
    damaged.close();
    QCOMPARE(SafeConfigFile::read(path, &error), first);
    QVERIFY(error.contains(QStringLiteral("备份")));
    QVERIFY(SafeConfigFile::write(path, second, &error));
    QCOMPARE(SafeConfigFile::read(path + ".bak"), first); // 损坏主文件不污染备份
    QVERIFY(!SafeConfigFile::write(path, {}, &error));
    QCOMPARE(SafeConfigFile::read(path), second);
}

void TestConfigBundle::backupFailureKeepsOriginal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("layout.json");
    const QJsonObject first{{"version", 3}};
    QVERIFY(SafeConfigFile::write(path, first));
    // 用目录占住备份路径，可靠模拟写入失败（不受测试用户权限影响）。
    QVERIFY(QDir().mkdir(path + ".bak"));
    QString error;
    QVERIFY(!SafeConfigFile::write(path, QJsonObject{{"version", 4}}, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(SafeConfigFile::read(path), first);
}

void TestConfigBundle::fileRoundTrip()
{
    const QJsonObject parts{{"commands", QJsonArray{QJsonObject{{"name", "复位"}}}},
                            {"protocols", QJsonArray{QJsonObject{{"name", "示例协议"}}}}};
    QString error;
    QCOMPARE(ConfigBundle::parts(ConfigBundle::makeFile(parts), &error), parts);
    QVERIFY(error.isEmpty());
    QCOMPARE(ConfigBundle::allParts().size(), 7);
    QCOMPARE(ConfigBundle::key(ConfigBundle::Part::Protocols), QStringLiteral("protocols"));
    QVERIFY(ConfigBundle::label(ConfigBundle::Part::Protocols).contains(QStringLiteral("自定义协议")));
}

void TestConfigBundle::rejectsOtherFiles()
{
    QString error;
    QVERIFY(ConfigBundle::parts(QJsonObject{{"pages", QJsonArray()}}, &error).isEmpty());  // 布局文件不算
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(ConfigBundle::parts(QJsonObject{{"velixConfig", ConfigBundle::kVersion + 1}}, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestConfigBundle::splitProfiles()
{
    const QJsonObject profiles{{"current", "b"},
                               {"list", QJsonArray{profile("a", "调试", "握手", "fw.bin"), profile("b", "量产", "烧录", "app.bin")}}};
    const QJsonObject flows = ConfigBundle::flowsPart(profiles);
    QCOMPARE(flows.value("current").toString(), QString("b"));
    QCOMPARE(flowName(find(flows, "b")), QString("烧录"));
    QVERIFY(!find(flows, "b").contains("files"));  // 只导出流程时不带文件区

    const QJsonObject files = ConfigBundle::filesPart(profiles);
    QCOMPARE(fileName(find(files, "a")), QString("fw.bin"));
    QVERIFY(!find(files, "a").contains("automation"));
}

void TestConfigBundle::mergeOnlyFlowsKeepsFiles()
{
    const QJsonObject current{{"current", "a"}, {"list", QJsonArray{profile("a", "调试", "旧流程", "本机.bin")}}};
    const QJsonObject imported{{"current", "a"}, {"list", QJsonArray{profile("a", "调试(新)", "新流程", "别人.bin")}}};

    const QJsonObject merged = ConfigBundle::mergeProfiles(current, ConfigBundle::flowsPart(imported), {});
    const QJsonObject a = find(merged, "a");
    QCOMPARE(flowName(a), QString("新流程"));    // 流程换成文件里的
    QCOMPARE(fileName(a), QString("本机.bin"));  // 文件区没导入，保持原样
    QCOMPARE(a.value("name").toString(), QString("调试(新)"));
}

void TestConfigBundle::mergeAddsNewProfiles()
{
    const QJsonObject current{{"current", "a"}, {"list", QJsonArray{profile("a", "调试", "握手", "fw.bin")}}};
    const QJsonObject imported{{"current", "b"}, {"list", QJsonArray{profile("b", "量产", "烧录", "app.bin")}}};

    const QJsonObject merged =
        ConfigBundle::mergeProfiles(current, ConfigBundle::flowsPart(imported), ConfigBundle::filesPart(imported));
    QCOMPARE(merged.value("list").toArray().size(), 2);  // 现有的方案保留
    QCOMPARE(flowName(find(merged, "a")), QString("握手"));
    QCOMPARE(flowName(find(merged, "b")), QString("烧录"));
    QCOMPARE(fileName(find(merged, "b")), QString("app.bin"));
    QCOMPARE(merged.value("current").toString(), QString("b"));  // 导入了流程：当前方案跟着文件
}

void TestConfigBundle::mergeKeepsCurrentWhenFlowsNotImported()
{
    const QJsonObject current{{"current", "a"}, {"list", QJsonArray{profile("a", "调试", "握手", "fw.bin")}}};
    const QJsonObject imported{{"current", "b"}, {"list", QJsonArray{profile("b", "量产", "烧录", "app.bin")}}};

    const QJsonObject merged = ConfigBundle::mergeProfiles(current, {}, ConfigBundle::filesPart(imported));
    QCOMPARE(merged.value("current").toString(), QString("a"));
    const QJsonObject b = find(merged, "b");
    QCOMPARE(fileName(b), QString("app.bin"));
    QVERIFY(!b.contains("automation"));  // 新方案没导入流程：流程是空的
}

QTEST_GUILESS_MAIN(TestConfigBundle)
#include "tst_configbundle.moc"
