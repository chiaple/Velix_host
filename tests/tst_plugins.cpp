// 插件：从文件夹加载例子插件(LED)，接口版本对得上；做成控件、读通道、存取设置、发命令都通；
// 不是插件的文件只记原因、不影响别的
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "data/channelstore.h"
#include "ui/pluginmanager.h"
#include "ui/plugintile.h"
#include "velix/velixplugin.h"

class TestPlugins : public QObject
{
    Q_OBJECT

private slots:
    void loadExampleAndUse();
    void badFilesAreReported();
};

void TestPlugins::loadExampleAndUse()
{
    PluginManager manager;
    manager.load({QStringLiteral(VELIX_TEST_PLUGIN_DIR)});
    QVERIFY2(manager.errors().isEmpty(), qPrintable(manager.errors().join('\n')));
    QCOMPARE(manager.tilePlugins().size(), 1);
    VelixTilePlugin *plugin = manager.tilePlugin(QStringLiteral("example-led"));
    QVERIFY(plugin);
    QCOMPARE(plugin->apiVersion(), VELIX_PLUGIN_API_VERSION);
    QCOMPARE(plugin->category(), QStringLiteral("插件"));
    QVERIFY(!manager.loaded().isEmpty());

    ChannelStore store;
    store.applyMeta({{QStringLiteral("温度"), QStringLiteral("°C")}});
    PluginTile tile(QStringLiteral("LED 1"), plugin, &store);
    QCOMPARE(tile.typeName(), QStringLiteral("plugin:example-led"));
    QCOMPARE(tile.defaultGridSize(), QSize(30, 30));
    QVERIFY(tile.pluginWidget());
    // 设置交给插件存：读回来一样
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"channel", "温度"}, {"threshold", 30.0}, {"command", "BEEP"}}}});
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("channel").toString(), QStringLiteral("温度"));
    QCOMPARE(saved.value("threshold").toDouble(), 30.0);
    // 插件发命令：走控件的 commandRequested(跟按钮控件一样)
    QSignalSpy commands(&tile, &Tile::commandRequested);
    tile.resize(200, 200);
    tile.show();
    QTest::mouseDClick(tile.pluginWidget(), Qt::LeftButton);
    QCOMPARE(commands.count(), 1);
    QCOMPARE(commands.at(0).at(0).toByteArray(), QByteArray("BEEP\r\n"));
    store.appendFrames({{35.0f}});
    tile.grab();  // 画一遍(读 host 的通道和主题颜色)不崩
}

void TestPlugins::badFilesAreReported()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
#if defined(Q_OS_WIN)
    const QString name = QStringLiteral("broken.dll");
#elif defined(Q_OS_MACOS)
    const QString name = QStringLiteral("libbroken.dylib");
#else
    const QString name = QStringLiteral("libbroken.so");
#endif
    QFile fake(QDir(dir.path()).filePath(name));
    QVERIFY(fake.open(QIODevice::WriteOnly));
    fake.write("not a plugin");
    fake.close();
    QFile readme(QDir(dir.path()).filePath(QStringLiteral("readme.txt")));  // 不是库：不看
    QVERIFY(readme.open(QIODevice::WriteOnly));
    readme.close();
    PluginManager manager;
    manager.load({dir.path(), QStringLiteral(VELIX_TEST_PLUGIN_DIR), QStringLiteral(VELIX_TEST_PLUGIN_DIR)});
    QCOMPARE(manager.tilePlugins().size(), 1);  // 同一个插件出现两次：第二次报重复
    QCOMPARE(manager.errors().size(), 2);
    QVERIFY(manager.errors().at(0).contains(name));
}

QTEST_MAIN(TestPlugins)
#include "tst_plugins.moc"
