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
#include "data/timewindow.h"
#include "ui/pluginmanager.h"
#include "ui/plugintile.h"
#include "ui/nativeclip.h"
#include "ui/tile.h"
#include "ui/theme.h"
#include <QMenu>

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
    void dataInterface();          // 第 2 版：读历史、示波器显示的那一段、Δt、连接状态
    void notificationsCoalesce();  // 第 2 版：新数据合并着通知；清空、通道、文字、字节、连接
    void version1GetsNoCalls();    // 第 1 版的插件没有通知函数：不调
    void appearanceInterface();    // 第 2 版：名称默认显示方式、最小尺寸、改名、长宽比、淡入淡出、主题、右键菜单
    void protocolAndProcessorPlugins();
    void badFilesAreReported();
    void nativeChromeKeepsAncestorsAlien();
    void nativeChromeFades();  // 网页控件的名称、✕：原生视图也淡入淡出(平台做不到时直接出现 / 消失)
};

namespace {
// 记下收到的每个通知
class RecordingWidget : public VelixTileWidget
{
public:
    using VelixTileWidget::VelixTileWidget;
    QList<VelixFrameRange> frames;
    int cleared = 0, channels = 0, windowChanges = 0;
    QList<bool> connections;
    QStringList lines;
    QByteArray bytes;
    void framesAppended(qint64 first, qint64 count) override { frames.append({first, count}); }
    void dataCleared() override { ++cleared; }
    void channelsChanged() override { ++channels; }
    void timeWindowChanged() override { ++windowChanges; }
    void connectionChanged(bool connected) override { connections.append(connected); }
    void textReceived(const QString &line) override { lines.append(line); }
    void bytesReceived(const QByteArray &data) override { bytes += data; }
    QList<double> opacities;
    QStringList titles;
    int themes = 0;
    void chromeOpacityChanged(double opacity) override { opacities.append(opacity); }
    void themeChanged() override { ++themes; }
    void titleChanged(const QString &title) override { titles.append(title); }
    void fillContextMenu(QMenu *menu) override { menu->addAction(QStringLiteral("清零")); }
};

class RecordingPlugin : public VelixTilePlugin
{
public:
    explicit RecordingPlugin(int version = VELIX_PLUGIN_API_VERSION) : m_version(version) {}
    int apiVersion() const override { return m_version; }
    QString type() const override { return QStringLiteral("recording"); }
    QString name() const override { return QStringLiteral("记录"); }
    VelixTileWidget *createWidget(VelixHost *host, QWidget *parent) override
    {
        this->host = host;
        return widget = new RecordingWidget(parent);
    }
    VelixHost *host = nullptr;
    RecordingWidget *widget = nullptr;
    QSize minimumGridSize() const override { return {30, 20}; }
    VelixTitleDisplay defaultTitleDisplay() const override { return VelixTitleDisplay::Never; }

private:
    int m_version;
};

class ExposedPluginTile : public PluginTile
{
public:
    using PluginTile::PluginTile;
    using PluginTile::chromeOpacityChanged;
    using PluginTile::fillContextMenu;
};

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

void TestPlugins::dataInterface()
{
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("温度"), QStringLiteral("°C")}, {QStringLiteral("压力"), QStringLiteral("kPa")}});
    TimeWindow window(&store);
    window.setSize(100);
    RecordingPlugin plugin;
    PluginTile tile(QStringLiteral("记录 1"), &plugin, &store, &window);
    VelixHost *host = plugin.host;
    QVERIFY(host);

    QList<QList<float>> frames;
    for (int i = 0; i < 1500; ++i)  // 超出缓冲区：最早的 500 帧挤掉
        frames.append({float(i), float(i * 2)});
    store.appendFrames(frames);
    QCOMPARE(host->totalFrames(), 1500);
    QCOMPARE(host->firstBufferedFrame(), 500);
    QCOMPARE(host->valueAt(1, 1499), 2998.0);
    QVERIFY(std::isnan(host->valueAt(0, 499)));  // 挤掉了
    QVERIFY(std::isnan(host->valueAt(5, 1000)));  // 没有这个通道

    // 读一段：跨过缓冲区两头，读不到的是 NaN
    std::vector<float> out(10);
    QCOMPARE(host->readSamples(0, 495, 10, out.data()), 5);
    QVERIFY(std::isnan(out[4]));
    QCOMPARE(out[5], 500.0f);
    QCOMPARE(out[9], 504.0f);
    QCOMPARE(host->readSamples(1, 1495, 10, out.data()), 5);
    QCOMPARE(out[4], 2998.0f);
    QVERIFY(std::isnan(out[5]));
    QCOMPARE(host->readSamples(-1, 600, 10, out.data()), 0);
    QVERIFY(std::isnan(out[0]));

    // 示波器显示的那一段：最近 100 帧；暂停跟着走
    const VelixFrameRange shown = host->visibleFrames();
    QCOMPARE(shown.count, 100);
    QCOMPARE(shown.first, 1400);
    QVERIFY(!host->isPaused());
    window.setPaused(true);
    QVERIFY(host->isPaused());

    // Δt：每帧 1 ms，第 1000 帧是第 1 秒
    QCOMPARE(host->frameIntervalUs(), 0.0);
    window.setFrameIntervalUs(1000.0);
    QCOMPARE(host->frameIntervalUs(), 1000.0);
    QCOMPARE(host->timeOfFrame(1000.0), 1.0);

    QVERIFY(!host->isConnected());
    tile.setConnectionState(QJsonObject{{"connected", true}, {"description", "COM3 · 115200"}});
    QVERIFY(host->isConnected());
    QCOMPARE(host->connectionDescription(), QStringLiteral("COM3 · 115200"));
}

void TestPlugins::notificationsCoalesce()
{
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("温度"), QString()}});
    store.appendFrames({{1.0f}, {2.0f}});  // 控件建出来之前的不算新来的
    TimeWindow window(&store);
    RecordingPlugin plugin;
    PluginTile tile(QStringLiteral("记录 1"), &plugin, &store, &window);
    RecordingWidget *widget = plugin.widget;
    QVERIFY(tile.receivesNotifications());

    tile.checkNewFrames();
    QVERIFY(widget->frames.isEmpty());
    // 三批合成一次
    store.appendFrames({{3.0f}});
    store.appendFrames({{4.0f}, {5.0f}});
    store.appendFrames({{6.0f}});
    tile.checkNewFrames();
    QCOMPARE(widget->frames.size(), 1);
    QCOMPARE(widget->frames[0].first, 2);
    QCOMPARE(widget->frames[0].count, 4);
    tile.checkNewFrames();
    QCOMPARE(widget->frames.size(), 1);  // 没有新的不通知

    // 一次来的比缓冲区还多：从还留着的那一帧算起
    QList<QList<float>> many;
    for (int i = 0; i < 2500; ++i)
        many.append(QList<float>{float(i)});
    store.appendFrames(many);
    tile.checkNewFrames();
    QCOMPARE(widget->frames.size(), 2);
    QCOMPARE(widget->frames[1].first, 6 + 2500 - 1000);
    QCOMPARE(widget->frames[1].count, 1000);

    // 定时器自己会发
    store.appendFrames({{7.0f}});
    QTRY_COMPARE(widget->frames.size(), 3);

    // 清空：通知，之后从 0 开始数
    store.clear();
    QCOMPARE(widget->cleared, 1);
    store.appendFrames({{8.0f}});
    tile.checkNewFrames();
    QCOMPARE(widget->frames.last().first, 0);
    QCOMPARE(widget->frames.last().count, 1);

    const int channels = widget->channels;
    store.applyMeta({{QStringLiteral("温度"), QString()}, {QStringLiteral("压力"), QString()}});
    QVERIFY(widget->channels > channels);
    const int windowChanges = widget->windowChanges;
    window.setSize(500);
    QVERIFY(widget->windowChanges > windowChanges);

    // 连接状态只在变了时通知
    tile.setConnectionState(QJsonObject{{"connected", true}});
    tile.setConnectionState(QJsonObject{{"connected", true}, {"description", "COM3"}});
    tile.setConnectionState(QJsonObject{{"connected", false}});
    QCOMPARE(widget->connections, (QList<bool>{true, false}));

    tile.deliverText(QStringLiteral("OK"));
    tile.deliverBytes(QByteArray("\x01\x02", 2));
    QCOMPARE(widget->lines, QStringList{QStringLiteral("OK")});
    QCOMPARE(widget->bytes, QByteArray("\x01\x02", 2));
}

void TestPlugins::version1GetsNoCalls()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("温度"), QString()}});
    TimeWindow window(&store);
    RecordingPlugin plugin(1);
    PluginTile tile(QStringLiteral("记录 1"), &plugin, &store, &window);
    QVERIFY(!tile.receivesNotifications());
    store.appendFrames({{1.0f}});
    tile.checkNewFrames();
    store.clear();
    tile.deliverText(QStringLiteral("OK"));
    tile.deliverBytes("x");
    tile.setConnectionState(QJsonObject{{"connected", true}});
    QVERIFY(plugin.widget->frames.isEmpty());
    QCOMPARE(plugin.widget->cleared, 0);
    QVERIFY(plugin.widget->lines.isEmpty());
    QVERIFY(plugin.widget->connections.isEmpty());
    QVERIFY(plugin.host->isConnected());  // 读状态的函数照样能用(第 1 版的插件不会调)
}

void TestPlugins::appearanceInterface()
{
    ChannelStore store;
    RecordingPlugin plugin;
    ExposedPluginTile tile(QStringLiteral("记录 1"), &plugin, &store);
    RecordingWidget *widget = plugin.widget;
    VelixHost *host = plugin.host;
    QCOMPARE(tile.titleMode(), Tile::ChromeMode::Never);
    QCOMPARE(tile.minimumGridSize(), QSize(30, 20));
    tile.setTitleMode(Tile::ChromeMode::Always);  // 用户改过的优先
    QCOMPARE(tile.titleMode(), Tile::ChromeMode::Always);

    QCOMPARE(host->title(), QStringLiteral("记录 1"));
    host->setTitle(QStringLiteral("温度记录"));
    QCOMPARE(tile.title(), QStringLiteral("温度记录"));
    tile.setTitle(QStringLiteral("温度记录"));  // 没变不通知
    tile.loadJson(QJsonObject{{"title", "压力记录"}});
    QCOMPARE(widget->titles, (QStringList{QStringLiteral("温度记录"), QStringLiteral("压力记录")}));

    QSignalSpy ratio(&tile, &Tile::aspectRatioRequested);
    host->setAspectRatio(16 / 9.0);
    QCOMPARE(tile.aspectLock(), 16 / 9.0);
    QCOMPARE(ratio.count(), 1);
    host->setAspectRatio(0);
    QCOMPARE(tile.aspectLock(), 0.0);
    QCOMPARE(ratio.count(), 1);

    QCOMPARE(host->chromeOpacity(), tile.chromeOpacity());
    tile.chromeOpacityChanged(0.5);
    QCOMPARE(widget->opacities.last(), 0.5);
    emit Theme::notifier()->changed();
    QCOMPARE(widget->themes, 1);
    QMenu menu;
    tile.fillContextMenu(&menu);
    QCOMPARE(menu.actions().size(), 1);
    QCOMPARE(menu.actions().first()->text(), QStringLiteral("清零"));

    // 第 1 版：外观照基类的默认值，不调插件
    RecordingPlugin old(1);
    ExposedPluginTile oldTile(QStringLiteral("记录 2"), &old, &store);
    QCOMPARE(oldTile.titleMode(), Tile::ChromeMode::Always);
    QCOMPARE(oldTile.minimumGridSize(), QSize(20, 10));
    QMenu oldMenu;
    oldTile.fillContextMenu(&oldMenu);
    oldTile.setTitle(QStringLiteral("改名"));
    QVERIFY(oldMenu.actions().isEmpty());
    QVERIFY(old.widget->titles.isEmpty());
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
