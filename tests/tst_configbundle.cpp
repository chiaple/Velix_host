// 导出 / 导入配置文件：打包、拆包，以及流程、文件区按方案合并
#include <QJsonArray>
#include <QTest>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>

#include "data/configbundle.h"
#include "data/filestore.h"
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
    void mergeFileAreas();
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
    QVERIFY(!find(flows, "b").contains("files"));  // 流程那部分不带文件区

    // 文件区：这台电脑共用的一份，原样包进去、取出来
    const QJsonArray area{QJsonObject{{"id", "f1"}, {"name", "fw"}, {"path", "/tmp/fw.bin"}}};
    QCOMPARE(ConfigBundle::filesFromPart(ConfigBundle::filesPart(area)), area);
    // 以前的版本按方案分开存：合成一份
    const QJsonObject old{{"list", QJsonArray{profile("a", "调试", "握手", "fw.bin"), profile("b", "量产", "烧录", "app.bin")}}};
    const QJsonArray merged = ConfigBundle::filesFromPart(old);
    QCOMPARE(merged.size(), 2);
    QCOMPARE(merged.at(1).toObject().value("name").toString(), QString("app.bin"));
}

void TestConfigBundle::mergeOnlyFlowsKeepsFiles()
{
    const QJsonObject current{{"current", "a"}, {"list", QJsonArray{profile("a", "调试", "旧流程", "本机.bin")}}};
    const QJsonObject imported{{"current", "a"}, {"list", QJsonArray{profile("a", "调试(新)", "新流程", "别人.bin")}}};

    const QJsonObject merged = ConfigBundle::mergeProfiles(current, ConfigBundle::flowsPart(imported));
    const QJsonObject a = find(merged, "a");
    QCOMPARE(flowName(a), QString("新流程"));    // 流程换成文件里的
    QCOMPARE(fileName(a), QString("本机.bin"));  // 别的东西不动
    QCOMPARE(a.value("name").toString(), QString("调试(新)"));
}

void TestConfigBundle::mergeAddsNewProfiles()
{
    const QJsonObject current{{"current", "a"}, {"list", QJsonArray{profile("a", "调试", "握手", "fw.bin")}}};
    const QJsonObject imported{{"current", "b"}, {"list", QJsonArray{profile("b", "量产", "烧录", "app.bin")}}};

    const QJsonObject merged = ConfigBundle::mergeProfiles(current, ConfigBundle::flowsPart(imported));
    QCOMPARE(merged.value("list").toArray().size(), 2);  // 现有的方案保留
    QCOMPARE(flowName(find(merged, "a")), QString("握手"));
    QCOMPARE(flowName(find(merged, "b")), QString("烧录"));
    QVERIFY(!find(merged, "b").contains("files"));
    QCOMPARE(merged.value("current").toString(), QString("b"));  // 当前方案跟着文件
}

// 几份文件区合成一份：同编号 / 同名同路径只留前面的，标签冲突时前面的留着
void TestConfigBundle::mergeFileAreas()
{
    const QJsonArray first{QJsonObject{{"type", "folder"}, {"name", "主控"}},
                           QJsonObject{{"id", "f1"}, {"name", "fw"}, {"path", "/a/fw.bin"}, {"tags", QJsonArray{"7583"}}}};
    const QJsonArray second{QJsonObject{{"type", "folder"}, {"name", "主控"}},
                            QJsonObject{{"id", "f1"}, {"name", "fw 改名"}, {"path", "/b/fw.bin"}},          // 同编号
                            QJsonObject{{"id", "f2"}, {"name", "fw"}, {"path", "/a/fw.bin"}},              // 同名同路径
                            QJsonObject{{"id", "f3"}, {"name", "ee"}, {"path", "/a/ee.bin"},
                                        {"tags", QJsonArray{"7583", "de14"}}}};                            // 标签冲突
    const QJsonArray merged = FileStore::mergeJson({first, second});
    QCOMPARE(merged.size(), 3);  // 一个文件夹 + f1 + f3
    QCOMPARE(merged.at(1).toObject().value("path").toString(), QString("/a/fw.bin"));
    QCOMPARE(merged.at(2).toObject().value("id").toString(), QString("f3"));
    QCOMPARE(merged.at(2).toObject().value("tags").toArray(), (QJsonArray{"de14"}));
}

QTEST_GUILESS_MAIN(TestConfigBundle)
#include "tst_configbundle.moc"
