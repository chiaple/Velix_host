// 插件：从文件夹加载例子插件(LED)，接口版本对得上；做成控件、读通道、存取设置、发命令都通；
// 不是插件的文件只记原因、不影响别的
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <QToolButton>

#include <QJSEngine>

#include "comm/pluginprotocol.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "data/pluginregistry.h"
#include "ui/pluginmanager.h"
#include "ui/plugintile.h"
#include "ui/nativeclip.h"
#include "ui/tile.h"

#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include "velix/velixplugin.h"

class TestPlugins : public QObject
{
    Q_OBJECT

private slots:
    void init() { PluginRegistry::clear(); }  // 登记表是全局的：每个测试从头加载
    void loadExampleAndUse();
    void protocolAndProcessorPlugins();
    void badFilesAreReported();
    void nativeChromeKeepsAncestorsAlien();
    void nativeChromeFades();  // 网页控件的名称、✕：原生视图也淡入淡出(平台做不到时直接出现 / 消失)
};

namespace {
class NativeChromeTile : public Tile
{
public:
    NativeChromeTile() : Tile(QStringLiteral("网页")) {}
    QString typeName() const override { return QStringLiteral("test"); }
    QSize defaultGridSize() const override { return {40, 20}; }
    void makeNative() { makeChromeNative(); }
    void putContent(QWidget *content) { setContent(content); }
    // 平台能不能设原生视图的透明度(网页控件交给网页容器)。记下每次设的值
    bool canFade = true;
    QHash<QWidget *, double> opacity;
    bool setNativeChromeOpacity(QWidget *widget, double value) override
    {
        if (!canFade)
            return false;
        opacity[widget] = value;
        return true;
    }
};
} // namespace

void TestPlugins::nativeChromeFades()
{
    NativeChromeTile tile;
    tile.putContent(new QWidget);
    tile.makeNative();
    tile.resize(300, 200);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *close = tile.findChild<QToolButton *>(QStringLiteral("closeButton"));
    QVERIFY(close);
    QVERIFY(!close->graphicsEffect());  // 原生视图不套 Qt 的透明度效果

    QEnterEvent enter(QPointF(10, 10), QPointF(10, 10), QPointF(10, 10));
    QApplication::sendEvent(&tile, &enter);
    QVERIFY(close->isVisible());
    QTRY_COMPARE(tile.opacity.value(close), 1.0);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&tile, &leave);
    QVERIFY(close->isVisible());  // 淡出中
    QTRY_VERIFY(!close->isVisible());
    QCOMPARE(tile.opacity.value(close), 0.0);

    // 平台做不到：直接出现 / 消失
    tile.canFade = false;
    QApplication::sendEvent(&tile, &enter);
    QVERIFY(close->isVisible());
    QCOMPARE(tile.chromeOpacity(), 1.0);
    QApplication::sendEvent(&tile, &leave);
    QVERIFY(!close->isVisible());
}

// 网页类控件把名字、按钮变成原生视图时，外层(控件本身、滚动区、工作台)不能跟着变成原生视图：
// 变了以后 macOS 上整个工作台每帧都走子视图的慢速复制，示波器帧率减半
void TestPlugins::nativeChromeKeepsAncestorsAlien()
{
    // main() 里设的：原生视图的同级部件不跟着变成原生视图(否则同级部件又把外层带成原生视图)
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto restore = qScopeGuard([] { QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings, false); });
    QWidget window;
    window.resize(400, 300);
    auto *scroll = new QScrollArea(&window);
    scroll->setGeometry(window.rect());
    auto *canvas = new QWidget;
    canvas->resize(380, 280);
    scroll->setWidget(canvas);
    auto *tile = new NativeChromeTile;
    tile->setParent(canvas);
    tile->setGeometry(10, 10, 200, 150);
    auto *content = new QWidget;  // 控件内容(网页)：跟名字、按钮同级
    tile->putContent(content);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    tile->makeNative();
    QCoreApplication::processEvents();
    QVERIFY(tile->resizeGrip()->internalWinId());
    QVERIFY(!tile->internalWinId());
    QVERIFY(!content->internalWinId());
    QVERIFY(!canvas->internalWinId());
    QVERIFY(!scroll->viewport()->internalWinId());
    QVERIFY(!scroll->internalWinId());

    // 原生视图不受外层裁剪：按外层的可见范围算出还能看见的部分，滚动时跟着变
    QRect last;
    int calls = 0;
    new NativeClipWatcher(content, [&](const QRect &visible) { last = visible; ++calls; });
    QCOMPARE(last, content->rect());
    canvas->resize(380, 900);
    tile->setGeometry(10, 200, 200, 150);
    QCoreApplication::processEvents();
    const QRect viewport(content->mapFrom(scroll->viewport(), QPoint(0, 0)), scroll->viewport()->size());
    QCOMPARE(last, content->rect() & viewport);
    QVERIFY(last != content->rect());
    scroll->verticalScrollBar()->setValue(150);
    QCoreApplication::processEvents();
    QCOMPARE(last, content->rect());  // 滚到完整显示
    scroll->verticalScrollBar()->setValue(600);
    QCoreApplication::processEvents();
    QVERIFY(last.isEmpty());          // 滚出去了
    QVERIFY(calls >= 4);
}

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
    QCOMPARE(manager.tilePlugins().size(), 1);  // 同一个文件夹出现两次：三个例子插件第二次都报重复
    QCOMPARE(manager.errors().size(), 4);
    QVERIFY(manager.errors().at(0).contains(name));
}

// 协议插件进解码器、信号处理插件在 function 脚本里用(plugins.create)
void TestPlugins::protocolAndProcessorPlugins()
{
    PluginManager manager;
    manager.load({QStringLiteral(VELIX_TEST_PLUGIN_DIR)});
    QVERIFY2(manager.errors().isEmpty(), qPrintable(manager.errors().join('\n')));
    QCOMPARE(manager.loaded().size(), 3);
    const VelixProtocolPlugin *protocol = PluginRegistry::protocol(QStringLiteral("example-frame"));
    QVERIFY(protocol);
    QVERIFY(PluginRegistry::processor(QStringLiteral("example-kalman")));

    // A5 02 E8 03 FE FF + 异或；中间一行 # 文字；前面一个乱码字节
    QByteArray frame = QByteArray::fromHex("A502E803FEFF");
    quint8 check = 0;
    for (const char c : frame)
        check ^= quint8(c);
    frame.append(char(check));
    StreamDecoder decoder;
    auto parser = std::make_unique<PluginProtocolParser>(protocol);
    QCOMPARE(parser->channels().size(), 2);
    QCOMPARE(parser->channels().at(0).unit, QStringLiteral("mV"));
    decoder.setCustomParser(std::move(parser));
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    decoder.feed(QByteArray("\x11", 1) + frame + "#hello\n" + frame.left(3));  // 最后半帧：等着
    decoder.feed(frame.mid(3));
    QList<QList<float>> all;
    for (const QList<QVariant> &signal : frames)
        all += signal.first().value<QList<QList<float>>>();
    QCOMPARE(all, (QList<QList<float>>{{1000.0f, -2.0f}, {1000.0f, -2.0f}}));
    QCOMPARE(texts.size(), 1);
    QCOMPARE(texts.first().first().toString(), QStringLiteral("hello"));

    // 信号处理：卡尔曼滤波，第一下等于输入，后面往新的测量值慢慢靠
    QJSEngine engine;
    PluginRegistry::installScriptBridge(&engine);
    const QJSValue result = engine.evaluate(QStringLiteral(
        "const kf = plugins.create('example-kalman', {q: 0.001, r: 1});"
        "const a = kf.process([10])[0];"
        "const b = kf.process([20])[0];"
        "[a, b, plugins.list().length]"));
    QVERIFY2(!result.isError(), qPrintable(result.toString()));
    QCOMPARE(result.property(0).toNumber(), 10.0);
    const double b = result.property(1).toNumber();
    QVERIFY(b > 10.0 && b < 20.0);
    QCOMPARE(result.property(2).toInt(), 1);
    // 没装的插件：抛错，说清楚
    const QJSValue missing = engine.evaluate(QStringLiteral("plugins.create('nope')"));
    QVERIFY(missing.isError());
    QVERIFY(missing.toString().contains(QStringLiteral("nope")));
}

QTEST_MAIN(TestPlugins)
#include "tst_plugins.moc"
