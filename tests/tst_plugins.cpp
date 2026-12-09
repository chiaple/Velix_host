// 插件：从文件夹加载例子插件(LED)，接口版本对得上；做成控件、读通道、存取设置、发命令都通；
// 不是插件的文件只记原因、不影响别的
#include <QDir>
#include <QMimeData>
#include <QLibrary>
#include <QProcess>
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
#include "data/filestore.h"
#include "data/commandstore.h"
#include "automation/automationstore.h"
#include "data/plugincrashguard.h"
#include "data/pluginpackage.h"
#include "data/functionscript.h"
#include "data/pluginregistry.h"
#include "data/timewindow.h"
#include "ui/channellistmodel.h"
#include "ui/pluginmanager.h"
#include "ui/unsupportedtile.h"
#include "ui/plugintile.h"
#include "ui/nativeclip.h"
#include "ui/tile.h"
#include "ui/theme.h"
#include "ui/settingsformdialog.h"
#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QTableView>
#include <QHBoxLayout>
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
    void appearanceInterface();
    void version3Interface();  // 第 3 版：刷新节拍、变量、指令、流程、文件区、提示和日志、通道拖放；第 2 版的不调
    void retiredWebTile();         // 布局里的网页控件(custom:…)换成占位控件，类型、名称、设置原样存回
    void missingPluginTile();      // 没装的插件控件(别人导出的布局)：占位显示需要哪个插件，类型、名称、设置原样存回
    void templatePlugin();         // SDK 的插件模板：能加载，拖来通道后显示它、名称换成通道名、存进设置
    void developerMode();          // 开发者模式：开着时先加载开发文件夹，跟装好的同类型时用开发的版本；关了不加载
    void channelDragFromList();    // 从通道列表真拖一个通道到插件控件上(xcb 平台才跑，见 docs/dev-notes.md)
    void settingsForm();           // 标准设置表单：按清单生成、取值合并、检查不过不关窗口
    void settingsFormFromPlugin(); // LED 例子列了设置项：右键「设置…」打开标准窗口，保存后交回插件    // 第 2 版：名称默认显示方式、最小尺寸、改名、长宽比、淡入淡出、主题、右键菜单
    void protocolAndProcessorPlugins();
    void badFilesAreReported();
    void packageInstall();  // .vxplugin：SDK 打包、合并、解析、安装 / 卸载(重启生效)、加载装好的插件
    void crashDetection();  // 加载时、建控件时在插件里崩溃：记下是哪个插件；崩在程序自己的代码里不记；停用的不加载
    void crashChild();      // crashDetection 起的子进程跑这个(有环境变量时才做事)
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
    // 第 3 版
    int frames3 = 0, commandChanges = 0, fileChanges = 0;
    QStringList variables, flowStates;
    QList<int> dropped;
    bool acceptDrop = true;
    void displayFrame() override { ++frames3; }
    void variableChanged(const QString &name, const QString &value) override { variables << name + "=" + value; }
    void flowStateChanged(const QString &running) override { flowStates << running; }
    void commandsChanged() override { ++commandChanges; }
    void filesChanged() override { ++fileChanges; }
    bool acceptsChannelDrop() const override { return acceptDrop; }
    void channelDropped(int channel) override { dropped << channel; }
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
    using PluginTile::dragEnterEvent;
    using PluginTile::dropEvent;
    void openSettingsNow() { openSettings(); }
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

void TestPlugins::retiredWebTile()
{
    QVERIFY(UnsupportedTile::isRetiredType(QStringLiteral("custom:motor-gauge")));
    QVERIFY(!UnsupportedTile::isRetiredType(QStringLiteral("plugin:my-value")));
    const QJsonObject saved{{"type", "custom:motor-gauge"},
                            {"title", "电机仪表"},
                            {"settings", QJsonObject{{"channel", "CH1"}, {"max", 3000}}}};
    UnsupportedTile tile(QStringLiteral("已停用的控件 1"), saved.value("type").toString());
    tile.loadJson(saved);
    QVERIFY(tile.findChild<QLabel *>(QStringLiteral("unsupportedTileNote")));
    const QJsonObject again = tile.toJson();
    QCOMPARE(again.value("type").toString(), QStringLiteral("custom:motor-gauge"));
    QCOMPARE(again.value("title").toString(), QStringLiteral("电机仪表"));
    QCOMPARE(again.value("settings").toObject(), saved.value("settings").toObject());
}

void TestPlugins::missingPluginTile()
{
    const QJsonObject saved{{"type", "plugin:motor-gauge"},
                            {"title", "电机仪表"},
                            {"settings", QJsonObject{{"channel", "CH2"}}}};
    UnsupportedTile tile(QStringLiteral("未安装的插件控件 1"), saved.value("type").toString(),
                         QStringLiteral("此控件需要插件「motor-gauge」"));
    tile.loadJson(saved);
    auto *note = tile.findChild<QLabel *>(QStringLiteral("unsupportedTileNote"));
    QVERIFY(note);
    QCOMPARE(note->text(), QStringLiteral("此控件需要插件「motor-gauge」"));
    const QJsonObject again = tile.toJson();
    QCOMPARE(again.value("type").toString(), QStringLiteral("plugin:motor-gauge"));
    QCOMPARE(again.value("title").toString(), QStringLiteral("电机仪表"));
    QCOMPARE(again.value("settings").toObject(), saved.value("settings").toObject());
}

void TestPlugins::templatePlugin()
{
    PluginManager manager;
    manager.load({QStringLiteral(VELIX_TEST_TEMPLATE_PLUGIN_DIR)});
    QVERIFY2(manager.errors().isEmpty(), qPrintable(manager.errors().join('\n')));
    VelixTilePlugin *plugin = manager.tilePlugin(QStringLiteral("my-value"));
    QVERIFY(plugin);
    QCOMPARE(plugin->apiVersion(), VELIX_PLUGIN_API_VERSION);

    ChannelStore store;
    store.appendFrames({{1.0f, 2.5f}});
    CommandStore commands;
    Automation::AutomationStore automation;
    FileStore files;
    QTemporaryDir folder;
    ExposedPluginTile tile(plugin->name(), plugin, &store);
    tile.setServices(&commands, &automation, &files, folder.path());
    QVERIFY(tile.acceptDrops());
    auto *mime = new QMimeData;
    mime->setData(ChannelListModel::channelMimeType(), store.channel(1).name.toUtf8());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    tile.dropEvent(&drop);
    delete mime;
    QTRY_COMPARE(tile.title(), store.channel(1).name);
    QCOMPARE(tile.pluginWidget()->saveSettings().value("channel").toString(), store.channel(1).name);
}

void TestPlugins::developerMode()
{
    // Windows 上没设组织名时 QSettings() 读写都失败(AccessError)；同时不碰真正的设置
    QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
    const bool wasOn = PluginManager::developerMode();
    const QStringList oldFolders = PluginManager::developerFolders();
    auto restore = qScopeGuard([&] {
        PluginManager::setDeveloperMode(wasOn);
        PluginManager::setDeveloperFolders(oldFolders);
    });
    const QString dev = QStringLiteral(VELIX_TEST_TEMPLATE_PLUGIN_DIR);
    PluginManager::setDeveloperFolders({dev});
    PluginManager::setDeveloperMode(false);
    QVERIFY(!PluginManager::loadFolders().contains(dev));
    PluginManager::setDeveloperMode(true);
    QCOMPARE(PluginManager::loadFolders().value(0), dev);
    QCOMPARE(PluginManager::loadFolders().mid(1), PluginManager::defaultFolders());

    // 「装好的」同一个插件放在另一个文件夹：开发文件夹先加载，装好的那份报类型名重复、不用
    QTemporaryDir installed;
    for (const QFileInfo &file : QDir(dev).entryInfoList(QDir::Files)) {
        if (QLibrary::isLibrary(file.fileName()))
            QVERIFY(QFile::copy(file.absoluteFilePath(), installed.filePath(file.fileName())));
    }
    PluginManager manager;
    manager.load({dev, installed.path()});
    QCOMPARE(manager.loaded().size(), 1);
    QVERIFY(manager.loaded().constFirst().contains(QDir::toNativeSeparators(dev)));
    QCOMPARE(manager.errors().size(), 1);
    QVERIFY(manager.errors().constFirst().contains(QStringLiteral("my-value")));
}

void TestPlugins::channelDragFromList()
{
    if (QGuiApplication::platformName() != QLatin1String("xcb"))
        QSKIP("真拖动要在 xcb 平台下跑：xvfb-run tst_plugins -platform xcb channelDragFromList");
    ChannelStore store;
    store.appendFrames({{1.0f, 2.0f}});
    QWidget window;
    auto *layout = new QHBoxLayout(&window);
    auto *table = new QTableView;
    auto *model = new ChannelListModel(&store, table);
    table->setModel(model);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setDragEnabled(true);
    table->setDragDropMode(QAbstractItemView::DragOnly);
    table->setDefaultDropAction(Qt::CopyAction);
    RecordingPlugin plugin;
    auto *tile = new PluginTile(QStringLiteral("记录 1"), &plugin, &store);
    CommandStore commands;
    Automation::AutomationStore automation;
    FileStore files;
    QTemporaryDir folder;
    tile->setServices(&commands, &automation, &files, folder.path());
    layout->addWidget(table);
    layout->addWidget(tile);
    window.resize(800, 400);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    // 拖第 2 个通道：按下、移动超过拖动距离后 QDrag::exec 开始自己的事件循环，后面的移动、松开用定时器在里面发
    const QRect rect = table->visualRect(model->index(1, ChannelListModel::NameColumn));
    QWidget *source = table->viewport();
    const QPoint start = rect.center();
    const QPoint target = tile->mapTo(&window, tile->rect().center());
    QTest::mousePress(source, Qt::LeftButton, {}, start);
    bool released = false;
    QTimer::singleShot(100, &window, [&] {
        for (int step = 1; step <= 5; ++step) {
            const QPoint pos = source->mapTo(&window, start) + (target - source->mapTo(&window, start)) * step / 5;
            QTest::mouseMove(&window, pos);
            QTest::qWait(20);
        }
        QTest::mouseRelease(&window, Qt::LeftButton, {}, target);
        released = true;
    });
    QTest::mouseMove(source, start + QPoint(QApplication::startDragDistance() + 5, 0));
    QTRY_VERIFY(released);
    QTRY_COMPARE(plugin.widget->dropped, QList<int>{1});
}

void TestPlugins::settingsForm()
{
    const QJsonArray form{
        VelixForm::section(QStringLiteral("数据")),
        VelixForm::channel(QStringLiteral("channel"), QStringLiteral("通道")),
        VelixForm::withHint(VelixForm::number(QStringLiteral("max"), QStringLiteral("最大值"), 0, 100, 1, QStringLiteral("°C")),
                            QStringLiteral("超过就报警")),
        VelixForm::integer(QStringLiteral("points"), QStringLiteral("点数"), 1, 1000),
        VelixForm::text(QStringLiteral("label"), QStringLiteral("标签"), QStringLiteral("可不填")),
        VelixForm::toggle(QStringLiteral("smooth"), QStringLiteral("平滑")),
        VelixForm::choice(QStringLiteral("mode"), QStringLiteral("模式"),
                          QJsonArray{QJsonObject{{"value", "fast"}, {"label", "快速"}}, QJsonObject{{"value", "exact"}, {"label", "精确"}}}),
        VelixForm::choice(QStringLiteral("unit"), QStringLiteral("单位"), QJsonArray{"mV", "V"}),
        QJsonObject{{"type", "color"}, {"key", "color"}, {"label", "颜色"}, {"default", "#ff0000"}},
        QJsonObject{{"type", "future-kind"}, {"key", "future"}, {"label", "以后的类型"}},  // 不认识：跳过
        QJsonObject{{"type", "text"}, {"label", "没有键"}},                                 // 没有键：跳过
    };
    const QJsonObject current{{"channel", "温度"}, {"max", 30.0}, {"points", 50}, {"mode", "exact"},
                              {"unit", "V"}, {"other", "插件自己的别的设置"}};
    SettingsFormDialog dialog(QStringLiteral("测试 设置"), form, current, {QStringLiteral("温度"), QStringLiteral("压力")});
    QVERIFY(!dialog.editor(QStringLiteral("future")));
    QCOMPARE(dialog.findChildren<QLabel *>().size() >= 2, true);

    // 没改：原样(加上没写过的项的默认值)，插件别的设置不丢
    QJsonObject values = dialog.values();
    QCOMPARE(values.value("channel").toString(), QStringLiteral("温度"));
    QCOMPARE(values.value("max").toDouble(), 30.0);
    QCOMPARE(values.value("points").toInt(), 50);
    QCOMPARE(values.value("label").toString(), QString());
    QCOMPARE(values.value("smooth").toBool(), false);
    QCOMPARE(values.value("mode").toString(), QStringLiteral("exact"));
    QCOMPARE(values.value("unit").toString(), QStringLiteral("V"));
    QCOMPARE(values.value("color").toString(), QStringLiteral("#ff0000"));
    QCOMPARE(values.value("other").toString(), QStringLiteral("插件自己的别的设置"));

    // 改几项；数字超出范围截到范围内
    qobject_cast<QComboBox *>(dialog.editor("channel"))->setCurrentText(QStringLiteral("压力"));
    qobject_cast<QDoubleSpinBox *>(dialog.editor("max"))->setValue(500);
    qobject_cast<QCheckBox *>(dialog.editor("smooth"))->setChecked(true);
    qobject_cast<QComboBox *>(dialog.editor("mode"))->setCurrentIndex(0);
    QCOMPARE(qobject_cast<QDoubleSpinBox *>(dialog.editor("max"))->suffix(), QStringLiteral(" °C"));
    values = dialog.values();
    QCOMPARE(values.value("channel").toString(), QStringLiteral("压力"));
    QCOMPARE(values.value("max").toDouble(), 100.0);
    QVERIFY(values.value("smooth").toBool());
    QCOMPARE(values.value("mode").toString(), QStringLiteral("fast"));

    // 检查不过：窗口不关，显示说明；改对了才关
    dialog.setChecker([](const QJsonObject &v) {
        return v.value("points").toInt() < 10 ? QStringLiteral("点数至少为 10") : QString();
    });
    qobject_cast<QSpinBox *>(dialog.editor("points"))->setValue(5);
    dialog.show();
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    buttons->button(QDialogButtonBox::Save)->click();
    QVERIFY(dialog.isVisible());
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    bool shown = false;
    for (QLabel *label : dialog.findChildren<QLabel *>())
        shown = shown || (label->isVisible() && label->text() == QStringLiteral("点数至少为 10"));
    QVERIFY(shown);
    qobject_cast<QSpinBox *>(dialog.editor("points"))->setValue(20);
    buttons->button(QDialogButtonBox::Save)->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void TestPlugins::settingsFormFromPlugin()
{
    PluginManager manager;
    manager.load({QStringLiteral(VELIX_TEST_PLUGIN_DIR)});
    VelixTilePlugin *plugin = manager.tilePlugin(QStringLiteral("example-led"));
    QVERIFY(plugin);
    ChannelStore store;
    store.applyMeta({{QStringLiteral("温度"), QStringLiteral("°C")}});
    ExposedPluginTile tile(QStringLiteral("LED 1"), plugin, &store);
    QVERIFY(tile.hasSettingsForm());

    // 弹出来的是标准窗口：改阈值、清空通道(检查不过)，再填上通道保存
    bool sawError = false;
    QTimer::singleShot(0, this, [&] {
        auto *dialog = qobject_cast<SettingsFormDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QCOMPARE(dialog->windowTitle(), QStringLiteral("LED 1 设置"));
        qobject_cast<QDoubleSpinBox *>(dialog->editor("threshold"))->setValue(42.5);
        auto *channel = qobject_cast<QComboBox *>(dialog->editor("channel"));
        QCOMPARE(channel->count(), 1);
        channel->setCurrentText(QString());
        auto *save = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        save->click();
        for (QLabel *label : dialog->findChildren<QLabel *>())
            sawError = sawError || (label->isVisible() && label->text() == QStringLiteral("请选择通道"));
        channel->setCurrentText(QStringLiteral("温度"));
        save->click();
    });
    tile.openSettingsNow();
    QVERIFY(sawError);
    const QJsonObject saved = tile.toJson().value("settings").toObject();
    QCOMPARE(saved.value("threshold").toDouble(), 42.5);
    QCOMPARE(saved.value("channel").toString(), QStringLiteral("温度"));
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

// 协议插件进解码器、信号处理插件在 function 里用(类型「C++ 插件」)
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
    FunctionDefinition def;
    def.name = QStringLiteral("滤波");
    def.kind = FunctionDefinition::Kind::Plugin;
    def.pluginType = QStringLiteral("example-kalman");
    def.pluginParams = QJsonObject{{QStringLiteral("q"), 0.001}, {QStringLiteral("r"), 1}};
    def.pluginInputs = {QStringLiteral("温度")};
    def.outputs = {{FunctionDefinition::outputKey(0), QStringLiteral("滤波"), {}, {}}};
    FunctionScript script;
    QString error;
    QVERIFY2(script.compile(def, &error), qPrintable(error));
    QList<double> out;
    QVERIFY(script.tryOnce(0, {{QStringLiteral("温度"), 10.0}}, &out));
    QCOMPARE(out.value(0), 10.0);
    QVERIFY(script.tryOnce(1, {{QStringLiteral("温度"), 20.0}}, &out));
    QVERIFY(out.value(0) > 10.0 && out.value(0) < 20.0);
    // 没装的插件：说清楚
    def.pluginType = QStringLiteral("nope");
    QVERIFY(!script.compile(def, &error));
    QVERIFY(error.contains(QStringLiteral("nope")));
}

void TestPlugins::version3Interface()
{
    ChannelStore store;
    store.appendFrames({{1.0f}});
    CommandStore commands;
    Command stop;
    stop.name = QStringLiteral("停止");
    stop.content = QStringLiteral("STOP");
    commands.add(stop);
    Automation::AutomationStore automation;
    QStringList errors;
    const QJsonObject config{
        {"variables", QJsonObject{{"SPEED", "10"}}},
        {"flows", QJsonArray{QJsonObject{{"id", "boot"}, {"name", "启动"},
                                         {"steps", QJsonArray{QJsonObject{{"type", "delay"}, {"ms", 10}}}}}}},
    };
    QVERIFY2(automation.load(config, &commands, &errors), qPrintable(errors.join('\n')));
    FileStore files;
    QTemporaryDir folder;

    RecordingPlugin plugin;
    ExposedPluginTile tile(QStringLiteral("记录 1"), &plugin, &store);
    tile.setServices(&commands, &automation, &files, folder.path());
    RecordingWidget *widget = plugin.widget;
    VelixHost *host = plugin.host;
    QVERIFY(tile.usesVersion3());

    // 指令：按名字发，跟按钮一样走 commandRequested
    QSignalSpy sent(&tile, &Tile::commandRequested);
    QCOMPARE(host->commandNames(), QStringList{QStringLiteral("停止")});
    QVERIFY(host->sendStoredCommand(QStringLiteral("停止")));
    QVERIFY(!host->sendStoredCommand(QStringLiteral("没有")));
    QCOMPARE(sent.count(), 1);
    QCOMPARE(sent.first().first().toByteArray(), QByteArray("STOP\r\n"));
    commands.add(Command{});
    QCOMPARE(widget->commandChanges, 1);

    // 变量：读、改(只能改已定义的)、改了通知
    QCOMPARE(host->variableNames(), QStringList{QStringLiteral("SPEED")});
    QCOMPARE(host->variable(QStringLiteral("SPEED")), QStringLiteral("10"));
    QVERIFY(host->setVariable(QStringLiteral("SPEED"), QStringLiteral("25")));
    QVERIFY(!host->setVariable(QStringLiteral("NOPE"), QStringLiteral("1")));
    QCOMPARE(automation.variables().value(QStringLiteral("SPEED")), QStringLiteral("25"));
    QCOMPARE(widget->variables, QStringList{QStringLiteral("SPEED=25")});
    automation.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("30"));  // 别处改的也通知
    QCOMPARE(widget->variables.last(), QStringLiteral("SPEED=30"));

    // 流程：按名字运行(交给 flowRequested，带编号)、停止、状态
    QSignalSpy run(&tile, &PluginTile::flowRequested);
    QSignalSpy stopFlow(&tile, &PluginTile::flowStopRequested);
    QCOMPARE(host->flowNames(), QStringList{QStringLiteral("启动")});
    QVERIFY(host->runFlow(QStringLiteral("启动")));
    QVERIFY(!host->runFlow(QStringLiteral("没有")));
    QCOMPARE(run.count(), 1);
    QCOMPARE(run.first().first().toString(), QStringLiteral("boot"));
    host->stopFlow();
    QCOMPARE(stopFlow.count(), 1);
    tile.setRunningFlow(QStringLiteral("启动"));
    QCOMPARE(host->runningFlow(), QStringLiteral("启动"));
    tile.setRunningFlow(QString());
    QCOMPARE(widget->flowStates, (QStringList{QStringLiteral("启动"), QString()}));

    // 文件区：存文件、按名字取路径；同名的覆盖，文件名不能带路径
    QString error;
    QVERIFY2(host->saveFile(QStringLiteral("log.csv"), "a,b\n", &error), qPrintable(error));
    QCOMPARE(host->fileNames(), QStringList{QStringLiteral("log.csv")});
    QCOMPARE(widget->fileChanges, 1);
    const QString path = host->filePath(QStringLiteral("log.csv"));
    QVERIFY(path.startsWith(folder.path()));
    QVERIFY(host->saveFile(QStringLiteral("log.csv"), "c,d\n", &error));
    QCOMPARE(files.count(), 1);
    QFile saved(path);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(saved.readAll(), QByteArray("c,d\n"));
    QVERIFY(!host->saveFile(QStringLiteral("../x"), "x", &error));
    QVERIFY(host->filePath(QStringLiteral("没有")).isEmpty());

    // 提示和日志
    QSignalSpy message(&tile, &PluginTile::messageRequested);
    QSignalSpy log(&tile, &PluginTile::logRequested);
    host->showMessage(QStringLiteral("已保存"), false);
    host->log(QStringLiteral("开始记录"));
    QCOMPARE(message.count(), 1);
    QCOMPARE(log.first().first().toString(), QStringLiteral("开始记录"));

    // 刷新节拍：要了、看得见才有
    tile.show();
    host->requestFrames(true);
    QTRY_VERIFY(widget->frames3 >= 3);
    host->requestFrames(false);
    const int frames = widget->frames3;
    QTest::qWait(100);
    QCOMPARE(widget->frames3, frames);

    // 通道拖放：插件要了才接收，放下时按通道名找到编号
    QVERIFY(tile.acceptDrops());
    auto *mime = new QMimeData;
    mime->setData(QStringLiteral("application/x-velix-channel"), store.channel(0).name.toUtf8());
    // 拖放的事件只能在真拖动时经 QApplication 送到(见 docs/dev-notes.md)，这里直接调；真拖动的测试在 tst_channelpanel
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)  // 6.12 有 QPointF 版、QPoint 版弃用；Windows 打包用的 6.10 只有 QPoint 版
    QDragEnterEvent enter(QPointF(10, 10), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
#else
    QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
#endif
    tile.dragEnterEvent(&enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
    tile.dropEvent(&drop);
    QTRY_COMPARE(widget->dropped, QList<int>{0});
    delete mime;

    // 第 2 版的插件：这些通知都不调(它没有这些函数)
    RecordingPlugin old(2);
    ExposedPluginTile oldTile(QStringLiteral("记录 2"), &old, &store);
    oldTile.setServices(&commands, &automation, &files, folder.path());
    QVERIFY(!oldTile.usesVersion3());
    QVERIFY(!oldTile.acceptDrops());
    automation.setSharedValue(QStringLiteral("SPEED"), QStringLiteral("40"));
    oldTile.setRunningFlow(QStringLiteral("启动"));
    QVERIFY(old.widget->variables.isEmpty());
    QVERIFY(old.widget->flowStates.isEmpty());
}

void TestPlugins::packageInstall()
{
    const QFileInfoList packages = QDir(QStringLiteral(VELIX_TEST_PACKAGE_DIR)).entryInfoList({QStringLiteral("*.vxplugin")});
    QCOMPARE(packages.size(), 1);
    const QString packagePath = packages.first().absoluteFilePath();
    QVERIFY(packagePath.endsWith(QStringLiteral("velix-example-led-%1.vxplugin").arg(PluginPackage::currentPlatform())));

    PluginPackage::Package package;
    QString error;
    QVERIFY2(PluginPackage::parse(packagePath, &package, &error), qPrintable(error));
    QCOMPARE(package.manifest.id, QStringLiteral("velix-example-led"));
    QCOMPARE(package.manifest.version, QStringLiteral("1.0.0"));
    QCOMPARE(package.manifest.permissions, (QStringList{"readChannels", "sendCommands"}));
    QVERIFY(QLibrary::isLibrary(package.fileName));
    QVERIFY(package.library.size() > 1000);

    // 另一个平台单独打一个包，再合并：合并后两个平台都在，本机的那份不变
    QTemporaryDir work;
    const QString other = work.filePath(QStringLiteral("other.vxplugin"));
    const QString merged = work.filePath(QStringLiteral("merged.vxplugin"));
    auto runCMake = [](const QStringList &args) {
        QProcess cmake;
        cmake.start(QStringLiteral(VELIX_CMAKE_COMMAND), args + QStringList{"-P", QStringLiteral(VELIX_PACK_SCRIPT)});
        return cmake.waitForFinished(60000) && cmake.exitCode() == 0;
    };
    QVERIFY(!runCMake({"-DVX_OUT=" + other}));  // 缺参数时报错
    QFile manifest(work.filePath(QStringLiteral("manifest.json")));
    QVERIFY(manifest.open(QIODevice::WriteOnly));
    manifest.write(R"({"id": "velix-example-led", "name": "LED"})");
    manifest.close();
    QVERIFY(runCMake({"-DVX_MANIFEST=" + manifest.fileName(), "-DVX_LIBRARY=" + manifest.fileName(),
                      "-DVX_PLATFORM=templeos-x86_64", "-DVX_OUT=" + other}));
    QVERIFY(runCMake({"-DVX_MERGE=" + packagePath + ";" + other, "-DVX_OUT=" + merged}));
    PluginPackage::Package both;
    QVERIFY2(PluginPackage::parse(merged, &both, &error), qPrintable(error));
    QCOMPARE(both.platforms.size(), 2);
    QVERIFY(both.platforms.contains(QStringLiteral("templeos-x86_64")));
    QCOMPARE(both.library, package.library);

    // 安装：先放在 .pending，重启(applyPending)后才换进去、才加载
    QTemporaryDir root;
    QVERIFY2(PluginPackage::install(root.path(), package, &error), qPrintable(error));
    QList<PluginPackage::Installed> list = PluginPackage::installed(root.path());
    QCOMPARE(list.size(), 1);
    QVERIFY(list.first().pendingInstall);
    {
        PluginManager manager;
        manager.load({root.path()});
        QVERIFY(manager.tilePlugins().isEmpty());
    }
    PluginPackage::applyPending(root.path());
    list = PluginPackage::installed(root.path());
    QCOMPARE(list.size(), 1);
    QVERIFY(!list.first().pendingInstall);
    QCOMPARE(list.first().manifest.name, QStringLiteral("LED 指示灯(插件例子)"));
    {
        PluginRegistry::clear();
        PluginManager manager;
        manager.load({root.path()});
        QCOMPARE(manager.tilePlugins().size(), 1);
        QVERIFY2(manager.errors().isEmpty(), qPrintable(manager.errors().join('\n')));
    }

    // 卸载：重启后删掉
    PluginPackage::scheduleUninstall(root.path(), package.manifest.id);
    QVERIFY(PluginPackage::installed(root.path()).first().pendingUninstall);
    PluginPackage::applyPending(root.path());
    QVERIFY(PluginPackage::installed(root.path()).isEmpty());

    // 坏的安装包
    QVERIFY(!PluginPackage::parseData("不是 JSON", &both, &error));
    QVERIFY(!PluginPackage::parseData(R"({"velixPlugin": 1, "manifest": {"id": "../x"}})", &both, &error));
    const QByteArray evil = QStringLiteral(R"({"velixPlugin": 1, "manifest": {"id": "ok"}, "binaries": {"%1": {"file": "../evil.so", "data": "AA=="}}})")
                                .arg(PluginPackage::currentPlatform()).toUtf8();
    QVERIFY(!PluginPackage::parseData(evil, &both, &error));
    // 没有本机的版本：能解析(给用户看)，不能安装
    const QByteArray foreign = R"({"velixPlugin": 1, "manifest": {"id": "ok"}, "binaries": {"templeos-x86_64": {"file": "a", "data": "AA=="}}})";
    QVERIFY(PluginPackage::parseData(foreign, &both, &error));
    QVERIFY(both.fileName.isEmpty());
    QVERIFY(!PluginPackage::install(root.path(), both, &error));
}

void TestPlugins::crashChild()
{
    const QString state = qEnvironmentVariable("VELIX_CRASH_STATE");
    if (state.isEmpty())
        return;
    PluginCrashGuard::install(state);
    PluginManager manager;
    manager.load({QStringLiteral(VELIX_TEST_CRASH_PLUGIN_DIR)});
    QCOMPARE(manager.tilePlugins().size(), 1);
    if (qEnvironmentVariable("VELIX_TEST_CRASH") == QLatin1String("host")) {
        volatile int *pointer = nullptr;  // 崩在测试程序自己的代码里
        *pointer = 1;
    }
    manager.tilePlugins().first()->createWidget(nullptr, nullptr);
}

void TestPlugins::crashDetection()
{
    QDir folder(QStringLiteral(VELIX_TEST_CRASH_PLUGIN_DIR));
    const QFileInfoList files = folder.entryInfoList(QDir::Files);
    QString pluginPath;
    for (const QFileInfo &file : files)
        if (QLibrary::isLibrary(file.fileName()))
            pluginPath = QDir::toNativeSeparators(file.absoluteFilePath());
    QVERIFY(!pluginPath.isEmpty());

    auto runChild = [](const QString &state, const QString &mode) {
        QProcess child;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("VELIX_CRASH_STATE"), state);
        env.insert(QStringLiteral("VELIX_TEST_CRASH"), mode);
        child.setProcessEnvironment(env);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("crashChild")});
        return child.waitForFinished(60000) && (child.exitStatus() == QProcess::CrashExit || child.exitCode() != 0);
    };

    struct Case { const char *mode; bool recorded; bool duringLoad; };
    for (const Case &c : {Case{"load", true, true}, Case{"create", true, false}, Case{"host", false, false}}) {
        QTemporaryDir state;
        QVERIFY2(runChild(state.path(), QString::fromLatin1(c.mode)), c.mode);
        PluginCrashGuard::install(state.path());
        const PluginCrashGuard::Report report = PluginCrashGuard::takeReport();
        QCOMPARE(report.path, c.recorded ? pluginPath : QString());
        QCOMPARE(report.duringLoad, c.duringLoad);
        QVERIFY(PluginCrashGuard::takeReport().path.isEmpty());  // 只报一次
    }

    // 停用了的不加载
    PluginManager manager;
    manager.setDisabled({pluginPath});
    manager.load({folder.path()});
    QVERIFY(manager.tilePlugins().isEmpty());
    QCOMPARE(manager.skipped(), QStringList{pluginPath});
}

QTEST_MAIN(TestPlugins)
#include "tst_plugins.moc"
