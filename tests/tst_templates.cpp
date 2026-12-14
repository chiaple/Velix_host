// 示例页面模板(assets/templates/*.json)：都能读、控件类型都认识、摆的位置在页面里不重叠、
// 都登记进了 CMakeLists.txt 的资源；每种控件按模板里的设置读进来不出错
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRect>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include "data/pagetemplatestore.h"

class TestTemplates : public QObject
{
    Q_OBJECT
private slots:
    void templatesAreValid();
    void userTemplatesSaveListRemove();
    void exportAndImportTemplates();
};

static QString readText(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll());
}

void TestTemplates::templatesAreValid()
{
    const QString root = QStringLiteral(VELIX_SOURCE_DIR);
    // 工作台认识的控件类型：从 workspace.cpp 的 kTileKinds 里抠出来，跟「添加控件」菜单一致
    const QString workspace = readText(root + QStringLiteral("/src/ui/workspace.cpp"));
    const qsizetype begin = workspace.indexOf(QStringLiteral("const TileKind kTileKinds[]"));
    const qsizetype end = workspace.indexOf(QStringLiteral("};"), begin);
    QVERIFY(begin >= 0 && end > begin);
    QSet<QString> known;
    static const QRegularExpression kind(QStringLiteral(R"re(\{"(\w+)",)re"));
    auto it = kind.globalMatch(workspace.mid(begin, end - begin));
    while (it.hasNext())
        known.insert(it.next().captured(1));
    QVERIFY(known.contains(QStringLiteral("waveform")));

    const QString cmake = readText(root + QStringLiteral("/CMakeLists.txt"));
    const QDir dir(root + QStringLiteral("/assets/templates"));
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    QVERIFY(files.size() >= 5);
    QSet<QString> names;
    for (const QString &file : files) {
        QVERIFY2(cmake.contains(QStringLiteral("assets/templates/") + file), qPrintable(file + " 没登记进 CMakeLists.txt"));
        QJsonParseError error;
        const QJsonObject json = QJsonDocument::fromJson(readText(dir.filePath(file)).toUtf8(), &error).object();
        QVERIFY2(error.error == QJsonParseError::NoError, qPrintable(file + ": " + error.errorString()));
        const QString name = json.value("name").toString();
        QVERIFY2(!name.isEmpty() && !names.contains(name), qPrintable(file));
        names.insert(name);
        QVERIFY2(!json.value("description").toString().isEmpty(), qPrintable(file));

        QList<QRect> placed;
        const QJsonArray tiles = json.value("tiles").toArray();
        QVERIFY2(!tiles.isEmpty(), qPrintable(file));
        for (const QJsonValue &value : tiles) {
            const QJsonObject tile = value.toObject();
            const QString type = tile.value("type").toString();
            QVERIFY2(known.contains(type), qPrintable(file + ": 不认识的控件 " + type));
            const QRect rect(tile.value("x").toInt(), tile.value("y").toInt(), tile.value("w").toInt(),
                             tile.value("h").toInt());
            QVERIFY2(rect.width() > 0 && rect.height() > 0 && rect.left() >= 0 && rect.top() >= 0 && rect.right() < 240,
                     qPrintable(QStringLiteral("%1: %2 出了页面").arg(file, type)));
            for (const QRect &other : placed)
                QVERIFY2(!rect.intersects(other), qPrintable(QStringLiteral("%1: %2 跟别的控件重叠").arg(file, type)));
            placed.append(rect);
        }
    }
}

// 用户保存的模板：存、按名称排好列出、同名覆盖(不分大小写)、名字里有文件名不允许的字符也能存、删除
void TestTemplates::userTemplatesSaveListRemove()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString folder = dir.filePath(QStringLiteral("page-templates"));  // 还不存在：存的时候建
    const QJsonArray tiles{QJsonObject{{"type", "waveform"}, {"x", 0}, {"y", 0}, {"w", 120}, {"h", 60}}};
    QString error;
    QVERIFY(!PageTemplateStore::save(QJsonObject{{"name", "  "}, {"tiles", tiles}}, &error, folder));
    QVERIFY(!error.isEmpty());
    QVERIFY(!PageTemplateStore::save(QJsonObject{{"name", "空"}, {"tiles", QJsonArray()}}, &error, folder));

    QVERIFY2(PageTemplateStore::save(QJsonObject{{"name", "电机调参"}, {"description", "三环"}, {"tiles", tiles}}, &error, folder),
             qPrintable(error));
    QVERIFY(PageTemplateStore::save(QJsonObject{{"name", "A/B: <速度>?"}, {"tiles", tiles}}, &error, folder));
    QList<QJsonObject> all = PageTemplateStore::list(folder);
    QCOMPARE(all.size(), 2);
    QVERIFY(PageTemplateStore::contains(QStringLiteral("电机调参"), folder));
    QCOMPARE(all.at(0).value("name").toString(), QStringLiteral("A/B: <速度>?"));
    QVERIFY(QFile::exists(all.at(0).value("file").toString()));

    // 同名覆盖：还是两个文件，内容换成新的
    QJsonArray two = tiles;
    two.append(QJsonObject{{"type", "console"}, {"x", 122}, {"y", 0}, {"w", 118}, {"h", 60}});
    QVERIFY(PageTemplateStore::save(QJsonObject{{"name", "电机调参"}, {"tiles", two}}, &error, folder));
    all = PageTemplateStore::list(folder);
    QCOMPARE(all.size(), 2);
    QCOMPARE(all.at(1).value("tiles").toArray().size(), 2);
    QVERIFY(!all.at(1).contains("description"));

    QVERIFY(PageTemplateStore::remove(all.at(1).value("file").toString()));
    QCOMPARE(PageTemplateStore::list(folder).size(), 1);
    QVERIFY(!PageTemplateStore::contains(QStringLiteral("电机调参"), folder));
}

void TestTemplates::exportAndImportTemplates()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString folder = dir.filePath(QStringLiteral("src-templates"));
    const QJsonArray tiles{QJsonObject{{"type", "waveform"}, {"x", 0}, {"y", 0}, {"w", 120}, {"h", 60}}};
    QJsonArray two = tiles;
    two.append(QJsonObject{{"type", "console"}, {"x", 122}, {"y", 0}, {"w", 118}, {"h", 60}});
    QString error;
    QVERIFY(PageTemplateStore::save(QJsonObject{{"name", "A/B: <速度>?"}, {"tiles", tiles}}, &error, folder));

    // 导出与导入：导出不带本机 file 路径，导入按名称覆盖并保留本地其他模板
    const QJsonArray exported = PageTemplateStore::toJson(folder);
    QCOMPARE(exported.size(), 1);
    QVERIFY(!exported.at(0).toObject().contains("file"));

    const QString dest = dir.filePath(QStringLiteral("dest-templates"));
    QVERIFY(PageTemplateStore::save(QJsonObject{{"name", "本地保留"}, {"tiles", tiles}}, &error, dest));
    QVERIFY(PageTemplateStore::save(QJsonObject{{"name", "A/B: <速度>?"}, {"description", "旧版"}, {"tiles", two}},
                                    &error, dest));
    QStringList importErrors;
    QJsonArray incoming = exported;
    incoming.append(QStringLiteral("invalid-item"));
    QCOMPARE(PageTemplateStore::importJson(incoming, &importErrors, dest), 1);
    QCOMPARE(importErrors.size(), 1);
    const QList<QJsonObject> merged = PageTemplateStore::list(dest);
    QCOMPARE(merged.size(), 2);
    auto findByName = [&merged](const QString &name) {
        for (const QJsonObject &obj : merged) {
            if (obj.value("name").toString() == name)
                return obj;
        }
        return QJsonObject();
    };
    QCOMPARE(findByName(QStringLiteral("A/B: <速度>?")).value("tiles").toArray().size(), 1);
    QVERIFY(PageTemplateStore::contains(QStringLiteral("本地保留"), dest));
}

QTEST_GUILESS_MAIN(TestTemplates)
#include "tst_templates.moc"
