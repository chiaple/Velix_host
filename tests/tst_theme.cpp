// 外观设置的读取：用过已撤掉的「风格」(科幻 HUD)的设置，读回来是默认风格下用户调的颜色；背景日志的设置
#include <QJsonObject>
#include <QPainter>
#include <QApplication>
#include <QTest>

#include "ui/theme.h"
#include "ui/backgroundlog.h"
#include "ui/focuslogview.h"
#include <QPlainTextEdit>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBlock>
#include <QSlider>
#include <QScrollArea>
#include <QElapsedTimer>
#include <QListWidget>
#include "ui/tilecatalogdialog.h"
#include "ui/tileusage.h"
#include "ui/ambientrenderer.h"
#include <QTimer>
#include <cmath>
#include "ui/timelinebar.h"
#include "ui/timelineslider.h"
#include "data/channelstore.h"
#include "data/timewindow.h"
#include <QSettings>
#include <QSignalSpy>
#include "ui/appearancedialog.h"

namespace {
struct RestoreLogAppearance {
    Theme::Settings previous = Theme::settings();
    ~RestoreLogAppearance() { Theme::setSettings(previous); }
};
}

class TestTheme : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { Theme::apply(*qobject_cast<QApplication *>(QCoreApplication::instance())); }
    void timelineLiveTriggerDoesNotJitter();
    void quickTilesPersistAndRank();
    void catalogSearchCategoriesAndSelection();
    void appearanceCanShrinkAndScroll();
    void lightweightThemeChanges();
    void sliderPreviewMergesAndCancels();
    void ambientSettingsAndFrames();
    void ambientHighResolutionFrames();
    void ambientAsyncFramesAndInvalidation();
    void ambientGuiResponsiveness();
    void plainSettings();
    void settingsFromRemovedStyle();
    void backgroundLogSettings();
    void backgroundLogSources();
    void backgroundRasterMatchesAndReuses();
    void backgroundAnimationOnlyDamagesChangingRows();
    void backgroundRasterTiming();
    void backgroundBurstPublishesOnThrottle();
    void focusedLogScrollAndFilters();
    void focusedLogSharesSettings();
};

void TestTheme::timelineLiveTriggerDoesNotJitter()
{
    RestoreLogAppearance restore;
    Theme::setSettings(Theme::Settings{}, false);
    ChannelStore store(2000);
    TimeWindow window(&store); window.setSize(201); window.setFrameIntervalUs(1000);
    TimeWindow::Trigger trigger; trigger.enabled = true; trigger.channel = 0; trigger.level = 0;
    window.setTrigger(trigger);
    auto append = [&](int count) {
        QList<QList<float>> frames;
        const qint64 start = store.totalFrames();
        for (int i = 0; i < count; ++i) frames.append(QList<float>{float(std::sin(2 * 3.14159265358979323846 * double(start+i) / 100))});
        store.appendFrames(frames);
    };
    append(500);
    TimelineBar bar(&store, &window); bar.resize(1100, 60); bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    auto *slider = bar.findChild<TimelineSlider *>(QStringLiteral("timeline"));
    QVERIFY(slider && slider->isEnabled());
    auto rightEdge = [&] {
        const QImage image = slider->grab().toImage();
        for (int x = image.width()-1; x >= 0; --x) {
            const auto color = image.pixelColor(x, image.height()/2);
            if (color == Theme::color("accent") || color == Theme::color("accentHover"))
                return qRound(x / image.devicePixelRatio());
        }
        return -1;
    };
    const int right = slider->width() - 4;
    const QRect geometry = slider->geometry();
    for (int i = 0; i < 16; ++i) {
        append(i < 6 ? 37 : 137); // 触发点间隙不断变化，并覆盖单位切换和缓冲区滚动。
        QTest::qWait(55);
        QCOMPARE(window.triggerState(), TimeWindow::TriggerState::Triggered);
        QCOMPARE(slider->geometry(), geometry);
        QVERIFY2(std::abs(rightEdge() - right) <= 1, "实时触发对齐不能让滑块在最新位置附近来回跳");
    }
    window.setPaused(true); window.scrollByFrames(100); QTest::qWait(55);
    const int pausedEdge = rightEdge();
    QVERIFY(pausedEdge < right - 5); // 暂停回看时仍要显示真实历史位置。
    // 缓冲区已满，暂停后追加数据仍应保留用户选择的位置。
    append(100); QTest::qWait(55);
    QVERIFY(rightEdge() >= 0);
    window.setPaused(false);
    QTRY_VERIFY(std::abs(rightEdge() - right) <= 1);
}

void TestTheme::quickTilesPersistAndRank()
{
    const QString key = QStringLiteral("workspace/tileUsage");
    struct RestoreUsage {
        QSettings settings;
        QString key;
        QVariant previous;
        bool hadValue;
        explicit RestoreUsage(const QString &name) : key(name), previous(settings.value(key)), hadValue(settings.contains(key)) {}
        ~RestoreUsage() { if (hadValue) settings.setValue(key, previous); else settings.remove(key); }
    } restore(key);
    restore.settings.remove(key);
    const QStringList known = {"waveform", "button", "slider", "value", "console", "image", "heatmap"};
    QCOMPARE(TileUsage::quickTypes(known), QStringList({"waveform", "button", "slider", "value", "console"}));
    TileUsage::record("image");
    QCOMPARE(TileUsage::quickTypes(known).first(), QStringLiteral("image"));
    for (int i = 0; i < 3; ++i) TileUsage::record("button");
    QCOMPARE(TileUsage::quickTypes(known).first(), QStringLiteral("button"));
    TileUsage::record("image"); TileUsage::record("image");
    QCOMPARE(TileUsage::quickTypes(known).first(), QStringLiteral("image")); // 最近使用的优先。
    restore.settings.sync();
    QCOMPARE(TileUsage::quickTypes(known, 2), QStringList({"image", "button"}));
    TileUsage::record("removed_type");
    QVERIFY(!TileUsage::quickTypes(known).contains("removed_type"));
    QCOMPARE(TileUsage::quickTypes(known).size(), 5);
    QVERIFY(TileUsage::quickTypes(known, 0).isEmpty());
    QVERIFY(TileUsage::quickTypes({}).isEmpty());
    restore.settings.remove(key);
    for (const auto &pair : QList<QPair<QString, int>>{{"waveform", 10}, {"button", 8}, {"slider", 5}, {"image", 3}, {"heatmap", 1}, {"value", 1}})
        for (int i = 0; i < pair.second; ++i) TileUsage::record(pair.first);
    QCOMPARE(TileUsage::quickTypes(known), QStringList({"value", "heatmap", "waveform", "button", "slider"}));
    QCOMPARE(TileUsage::quickTypes(known, 1), QStringList({"value"}));
    TileUsage::record("slider");
    QCOMPARE(TileUsage::quickTypes(known), QStringList({"slider", "value", "waveform", "button", "image"}));
    TileUsage::record("removed_type"); // 无效历史不能挤占最近两项。
    QCOMPARE(TileUsage::quickTypes(known), QStringList({"slider", "value", "waveform", "button", "image"}));
    restore.settings.sync();
    QCOMPARE(TileUsage::quickTypes(known, 2), QStringList({"slider", "value"}));
    restore.settings.setValue(key, QByteArray("damaged preferences"));
    QCOMPARE(TileUsage::quickTypes(known).first(), QStringLiteral("waveform"));
    const auto before = restore.settings.value(key);
    TileUsage::record({});
    QCOMPARE(restore.settings.value(key), before);
    QCOMPARE(TileUsage::quickTypes({"button", "image"}).size(), 2);
}

void TestTheme::catalogSearchCategoriesAndSelection()
{
    const QList<TileCatalogEntry> entries = {
        {"waveform", "波形", "信号与分析", "FFT 与谐波测量"},
        {"button", "按钮", "控制与输入", "按下松开发送指令"},
        {"image", "实时图像", "可视化", "图像帧"}
    };
    TileCatalogDialog dialog(entries);
    dialog.resize(900, 520); dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *search = dialog.findChild<QLineEdit *>(QStringLiteral("catalogSearch"));
    auto *categories = dialog.findChild<QListWidget *>(QStringLiteral("catalogCategories"));
    auto *tiles = dialog.findChild<QListWidget *>(QStringLiteral("catalogTiles"));
    auto *add = dialog.findChild<QPushButton *>(QStringLiteral("catalogAdd"));
    QVERIFY(search && categories && tiles && add);
    QCOMPARE(tiles->count(), 3);
    for (int i = 0; i < tiles->count(); ++i) QVERIFY(!tiles->item(i)->icon().isNull());
    QCOMPARE(dialog.selectedType(), QStringLiteral("waveform"));
    categories->setCurrentRow(2);
    QCOMPARE(dialog.selectedType(), QStringLiteral("button"));
    QVERIFY(tiles->item(0)->isHidden());
    search->setText("image");
    QVERIFY(dialog.selectedType().isEmpty());
    QVERIFY(!add->isEnabled());
    categories->setCurrentRow(0);
    QCOMPARE(dialog.selectedType(), QStringLiteral("image"));
    search->setText(" FFT ");
    QCOMPARE(dialog.selectedType(), QStringLiteral("waveform"));
    search->setText("不存在的控件");
    QVERIFY(!add->isEnabled());
    search->clear(); tiles->setCurrentRow(1);
    add->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.selectedType(), QStringLiteral("button"));
    TileCatalogDialog empty({});
    QVERIFY(empty.selectedType().isEmpty());
    QVERIFY(!empty.findChild<QPushButton *>(QStringLiteral("catalogAdd"))->isEnabled());
}

void TestTheme::appearanceCanShrinkAndScroll()
{
    RestoreLogAppearance restore;
    AppearanceDialog dialog;
    dialog.resize(560, 420);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(dialog.height() <= 420);
    auto *scroll = dialog.findChild<QScrollArea *>(QStringLiteral("appearanceScroll"));
    QVERIFY(scroll);
    QVERIFY(scroll->verticalScrollBar()->maximum() > 0);
    // 只上下滚：页面不能比窗口宽(长的颜色名、下拉选项曾把页面撑宽，多出横向滚动条，滚到某一项时左边被切掉)
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    auto *ambient = dialog.findChild<QCheckBox *>(QStringLiteral("ambientBackground"));
    QVERIFY(ambient && scroll->widget()->isAncestorOf(ambient));
    scroll->ensureWidgetVisible(ambient);
    QCoreApplication::processEvents();
    const QPoint location = ambient->mapTo(scroll->viewport(), QPoint(0, 0));
    QVERIFY(scroll->viewport()->rect().contains(location));
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
    QVERIFY(scroll->verticalScrollBar()->value() > 0);
    dialog.resize(560, 360);
    QCoreApplication::processEvents();
    QVERIFY(dialog.height() <= 360);
    dialog.reject();
}

void TestTheme::lightweightThemeChanges()
{
    RestoreLogAppearance restore;
    Theme::Settings settings;
    settings.ambientBackground = true;
    Theme::setSettings(settings, false);
    QWidget probe;
    probe.show();
    QCoreApplication::processEvents();
    struct StyleCounter : QObject {
        int changes = 0;
        bool eventFilter(QObject *, QEvent *event) override {
            if (event->type() == QEvent::StyleChange) ++changes;
            return false;
        }
    } counter;
    probe.installEventFilter(&counter);
    QSignalSpy changed(Theme::notifier(), &Theme::Notifier::changed);
    settings.ambientSpeed = 90;
    settings.ambientStrength = 30;
    settings.backgroundLogOpacity = 65;
    settings.imageBlur = 20;
    Theme::setSettings(settings, false);
    QCOMPARE(changed.count(), 1); // 轻量设置仍通知背景等绘图区更新。
    QCOMPARE(counter.changes, 0); // 但不重新给所有控件套样式。
    settings.tileOpacity = 20;
    Theme::setSettings(settings, false);
    QVERIFY(counter.changes > 0); // 真正影响 QSS 的颜色变化仍会更新。
}

void TestTheme::sliderPreviewMergesAndCancels()
{
    RestoreLogAppearance restore;
    Theme::Settings base;
    base.ambientBackground = true;
    Theme::setSettings(base, false);
    AppearanceDialog dialog(nullptr, true);
    auto *opacity = dialog.findChild<QSlider *>(QStringLiteral("tileOpacity"));
    auto *speed = dialog.findChild<QSlider *>(QStringLiteral("ambientSpeed"));
    QVERIFY(opacity && speed);
    QSignalSpy changed(Theme::notifier(), &Theme::Notifier::changed);
    opacity->setSliderDown(true);
    for (int i = 1; i <= 60; ++i) {
        opacity->setValue(i);
        QCoreApplication::processEvents();
    }
    QCOMPARE(changed.count(), 0);
    opacity->setSliderDown(false);
    QCOMPARE(changed.count(), 1); // 松手时立即应用最终值。
    QCOMPARE(Theme::settings().tileOpacity, 60);
    changed.clear();
    for (int i = 11; i <= 90; ++i) speed->setValue(i);
    QCOMPARE(changed.count(), 0);
    QTRY_COMPARE(changed.count(), 1); // 键盘、滚轮或拖动停顿也会预览。
    QCOMPARE(Theme::settings().ambientSpeed, 90);
    changed.clear();
    opacity->setValue(15);
    dialog.restore();
    QCOMPARE(Theme::settings().tileOpacity, base.tileOpacity);
    QCOMPARE(changed.count(), 1);
    QTest::qWait(150);
    QCOMPARE(changed.count(), 1); // 取消后没有延迟预览覆盖恢复值。
    changed.clear();
    speed->setValue(70);
    dialog.save();
    QCOMPARE(Theme::settings().ambientSpeed, 70);
    QTest::qWait(150);
    QCOMPARE(changed.count(), 1); // 应用/确定也会取消待处理的预览。
    changed.clear();
    auto *temporary = new AppearanceDialog(nullptr, true);
    temporary->findChild<QSlider *>(QStringLiteral("ambientSpeed"))->setValue(40);
    delete temporary;
    QTest::qWait(150);
    QCOMPARE(changed.count(), 0);
}

void TestTheme::ambientSettingsAndFrames()
{
    RestoreLogAppearance restore;
    QVERIFY(!Theme::Settings::fromJson({}).ambientBackground);
    Theme::Settings settings;
    settings.ambientBackground = true;
    settings.ambientMotion = false;
    settings.ambientStrength = 72;
    settings.ambientSpeed = 80;
    settings.backgroundImage = QStringLiteral("preserved.png");
    const auto restored = Theme::Settings::fromJson(settings.toJson());
    QVERIFY(restored.ambientBackground);
    QVERIFY(!restored.ambientMotion);
    QCOMPARE(restored.ambientStrength, 72);
    QCOMPARE(restored.ambientSpeed, 80);
    QCOMPARE(Theme::Settings::fromJson({}).ambientSpeed, 50);
    QCOMPARE(Theme::Settings::fromJson({{"background", QJsonObject{{"ambientSpeed", 0}}}}).ambientSpeed, 10);
    QCOMPARE(restored.backgroundImage, settings.backgroundImage);
    QCOMPARE(Theme::Settings::fromJson({{"background", QJsonObject{{"ambientStrength", 500}}}}).ambientStrength, 100);
    Theme::setSettings(settings, false);
    const QImage still = Theme::ambientFrame(0).toImage();
    QCOMPARE(still, Theme::ambientFrame(50).toImage());
    settings.ambientMotion = true;
    settings.panelOpacity = 0;
    Theme::setSettings(settings, false);
    QVERIFY(still != Theme::ambientFrame(50).toImage());
    settings.ambientSpeed = 50;
    Theme::setSettings(settings, false);
    const QImage moving = Theme::ambientFrame(3).toImage();
    qint64 difference = 0;
    for (int y = 0; y < still.height(); ++y) for (int x = 0; x < still.width(); ++x) {
        const QColor a = still.pixelColor(x, y), b = moving.pixelColor(x, y);
        difference += qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue());
    }
    // 默认速度三秒内应有肉眼可见的变化，避免再次变成近似静态的背景。
    QVERIFY(difference / double(still.width() * still.height() * 3) > 5);
    settings.ambientSpeed = 100;
    Theme::setSettings(settings, false);
    QVERIFY(moving != Theme::ambientFrame(3).toImage());
    QCOMPARE(Theme::color(QStringLiteral("mainWindowBg")).alpha(), 0);
    QCOMPARE(Theme::color(QStringLiteral("surfaceBg")).alpha(), 0);
    settings.ambientStrength = 0;
    Theme::setSettings(settings, false);
    const QImage plain = Theme::ambientFrame(0).toImage();
    QCOMPARE(plain.pixelColor(192, 120), Theme::color(QStringLiteral("windowBg")));
}

void TestTheme::ambientHighResolutionFrames()
{
    RestoreLogAppearance restore;
    Theme::Settings settings;
    settings.ambientBackground = true;
    settings.ambientMotion = false;
    settings.ambientStrength = 37;
    Theme::setSettings(settings, false);
    const QImage frame = Theme::ambientFrame(0, QSize(640, 400)).toImage();
    QCOMPARE(frame.size(), QSize(640, 400));
    QCOMPARE(frame, Theme::ambientFrame(30, QSize(640, 400)).toImage()); // 抖动不随帧闪烁。
    for (int y = 0; y < frame.height(); ++y) for (int x = 0; x < frame.width(); ++x) {
        const QRgb pixel = frame.pixel(x, y);
        QVERIFY(qRed(pixel) <= qAlpha(pixel) && qGreen(pixel) <= qAlpha(pixel) && qBlue(pixel) <= qAlpha(pixel));
    }
    QElapsedTimer timer; timer.start();
    QPixmap large;
    for (int i = 0; i < 3; ++i) large = Theme::ambientFrame(i, QSize(1938, 1280));
    qInfo() << "高分辨率流光每帧耗时(ms):" << timer.elapsed() / 3.0;
    QVERIFY(large.width() <= 1920 && large.height() <= 1200);
    if (!qEnvironmentVariableIsEmpty("VELIX_AMBIENT_PREVIEW")) large.save(QStringLiteral("/tmp/velix-gradient-after.png"));
    settings.ambientStrength = 0;
    Theme::setSettings(settings, false);
    const QImage plain = Theme::ambientFrame(0, QSize(640, 400)).toImage();
    QCOMPARE(plain.pixelColor(0, 0), Theme::color(QStringLiteral("windowBg")));
    QCOMPARE(plain.pixelColor(639, 399), Theme::color(QStringLiteral("windowBg")));
}

void TestTheme::ambientAsyncFramesAndInvalidation()
{
    RestoreLogAppearance restore;
    Theme::Settings settings;
    settings.ambientBackground = true;
    Theme::setSettings(settings, false);
    auto first = Theme::ambientRequest(0, QSize(1938, 1280));
    auto middle = first; middle.phase = 1;
    auto last = first; last.phase = 2;
    AmbientRenderer renderer;
    QSignalSpy ready(&renderer, &AmbientRenderer::frameReady);
    int beats = 0; QTimer heartbeat; heartbeat.setInterval(2);
    connect(&heartbeat, &QTimer::timeout, this, [&] { ++beats; }); heartbeat.start();
    renderer.request(first); renderer.request(middle); renderer.request(last);
    QTRY_VERIFY(!renderer.isBusy());
    heartbeat.stop();
    QCOMPARE(ready.size(), 2); // 第一帧和最新帧，中间请求合并。
    QVERIFY(beats > 0); // 高分辨率计算期间界面事件循环仍然运行。
    QCOMPARE(qvariant_cast<QImage>(ready.last().first()), Theme::renderAmbientFrame(last));
    ready.clear();
    renderer.request(first);
    renderer.invalidate();
    renderer.request(last);
    // 修改全局主题也不能影响已提交的颜色快照。
    settings.ambientStrength = 0; Theme::setSettings(settings, false);
    QTRY_VERIFY(!renderer.isBusy());
    QCOMPARE(ready.size(), 1);
    QCOMPARE(qvariant_cast<QImage>(ready.first().first()), Theme::renderAmbientFrame(last));
    auto *temporary = new AmbientRenderer;
    temporary->request(first); delete temporary; // 关闭窗口不会等待后台任务或访问已删除的控件。
}

void TestTheme::ambientGuiResponsiveness()
{
    RestoreLogAppearance restore;
    Theme::Settings settings;
    settings.ambientBackground = true;
    Theme::setSettings(settings, false);
    const auto request = Theme::ambientRequest(0, QSize(1938, 1280));
    auto measure = [&](bool background) {
        AmbientRenderer renderer;
        int beats = 0; qint64 longest = 0;
        QElapsedTimer clock, previous; clock.start(); previous.start();
        QTimer heartbeat, animation;
        heartbeat.setTimerType(Qt::PreciseTimer); heartbeat.setInterval(16);
        animation.setTimerType(Qt::PreciseTimer); animation.setInterval(66);
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++beats; longest = qMax(longest, previous.restart()); });
        connect(&animation, &QTimer::timeout, this, [&] {
            if (background) renderer.request(request);
            else { const QImage image = Theme::renderAmbientFrame(request); Q_UNUSED(image); }
        });
        heartbeat.start(); animation.start(); QTest::qWait(550); heartbeat.stop(); animation.stop();
        const auto elapsed = clock.elapsed();
        qInfo() << (background ? "后台流光" : "同步流光") << "界面定时器次/秒:" << beats * 1000.0 / elapsed << "最大间隔(ms):" << longest;
        return beats;
    };
    measure(false);
    QVERIFY(measure(true) > 0);
}

void TestTheme::plainSettings()
{
    const QJsonObject json{{"mode", "dark"}, {"dark", QJsonObject{{"accent", "#112233"}}}};
    const Theme::Settings settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#112233")));
}

void TestTheme::settingsFromRemovedStyle()
{
    // 选着 HUD 时存的：dark 是 HUD 下调的，默认风格调的在 otherStyles.default
    QJsonObject json{{"mode", "dark"},
                     {"style", "hud"},
                     {"dark", QJsonObject{{"accent", "#ff00ff"}}},
                     {"otherStyles", QJsonObject{{"default", QJsonObject{{"dark", QJsonObject{{"accent", "#112233"}}},
                                                                         {"light", QJsonObject{}}}}}}};
    Theme::Settings settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#112233")));

    // 默认风格下从没调过颜色：HUD 下调的也不带过来，全用默认颜色
    json.remove("otherStyles");
    settings = Theme::Settings::fromJson(json);
    QVERIFY(settings.dark.isEmpty());

    // 选着默认风格时存的：照常读 dark
    json.insert("style", "default");
    settings = Theme::Settings::fromJson(json);
    QCOMPARE(settings.dark.value(QStringLiteral("accent")), QColor(QStringLiteral("#ff00ff")));
}

// 背景日志：存进去读出来一样；老设置没有这一项是关着的；不透明度超范围夹回来
void TestTheme::backgroundLogSettings()
{
    Theme::Settings settings;
    QVERIFY(!Theme::Settings::fromJson(QJsonObject{{"mode", "dark"}}).backgroundLog);
    settings.backgroundLog = true;
    settings.backgroundLogDetailed = true;
    settings.backgroundLogOpacity = 40;
    settings.backgroundLogHacker = true;
    settings.backgroundLogAll = true;
    const Theme::Settings back = Theme::Settings::fromJson(settings.toJson());
    QVERIFY(back.backgroundLog);
    QVERIFY(back.backgroundLogDetailed);
    QCOMPARE(back.backgroundLogOpacity, 40);
    QVERIFY(back.backgroundLogHacker);
    QVERIFY(back.backgroundLogAll);
    QVERIFY(!Theme::Settings::fromJson(QJsonObject{}).backgroundLogAll);
    QVERIFY(!Theme::Settings::fromJson(QJsonObject{}).backgroundLogHacker);  // 老设置：普通风格
    const Theme::Settings clamped =
        Theme::Settings::fromJson(QJsonObject{{"backgroundLog", QJsonObject{{"enabled", true}, {"opacity", 500}}}});
    QCOMPARE(clamped.backgroundLogOpacity, 80);
}

void TestTheme::backgroundLogSources()
{
    BackgroundLog log;
    log.append("←", "received");
    log.append("→", "sent");
    log.append("⚙", "automation");
    log.append("•", "connected");
    const auto now = QDateTime::currentDateTime();
    log.appendRuntime(2, now, "[信息] connected");
    log.appendRuntime(1, now.addSecs(-1), "[警告] worker warning"); // 跨线程消息可能乱序
    log.appendRuntime(2, now, "[信息] connected"); // 历史与队列交接不能重复
    QCOMPARE(log.visibleLines(false), QStringList({"received", "automation", "connected"}));
    QVERIFY(log.visibleLines(true).contains("sent"));
    log.setAllLogs(true);
    const auto lines = log.visibleLines(false);
    QCOMPARE(lines.size(), 5);
    QCOMPARE(lines.first(), QString("[警告] worker warning"));
    QVERIFY(lines.contains("sent"));
    QVERIFY(!lines.contains("connected"));
    QCOMPARE(lines.count("[信息] connected"), 1);
    log.setAllLogs(false);
    QVERIFY(!log.visibleLines(true).contains("[警告] worker warning"));
}

void TestTheme::backgroundRasterMatchesAndReuses()
{
    BackgroundLog log;
    for (int i = 0; i < 100; ++i)
        log.append(i % 2 ? QStringLiteral("←") : QStringLiteral("→"),
                   QStringLiteral("line %1 中文 mixed ASCII 0123456789 long text long text long text").arg(i));
    const QRect area(17, 11, 900, 550);
    for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
        for (bool hacker : {false, true}) {
            for (bool detailed : {false, true}) {
                QImage actual(QSize(950, 600) * dpr, QImage::Format_ARGB32_Premultiplied);
                actual.setDevicePixelRatio(dpr);
                actual.fill(Qt::transparent);
                QImage expected = actual.copy();
                QPainter cached(&actual);
                log.paint(cached, area, detailed, 25, hacker);
                cached.end();
                QPainter direct(&expected);
                if (hacker) log.paintHacker(direct, area, detailed, 0.25, false);
                else log.paintPlain(direct, area, detailed, 0.25, false);
                direct.end();
                QCOMPARE(actual, expected);
                const auto builds = log.m_rasterBuilds;
                for (int i = 0; i < 20; ++i) {
                    actual.fill(Qt::transparent);
                    QPainter again(&actual);
                    log.paint(again, area, detailed, 25, hacker);
                }
                QCOMPARE(log.m_rasterBuilds, builds);
                QCOMPARE(actual, expected);
            }
        }
    }
    const auto builds = log.m_rasterBuilds;
    log.setSource(QStringLiteral("→"));
    QImage filtered(950, 600, QImage::Format_ARGB32_Premultiplied);
    filtered.fill(Qt::transparent);
    QPainter painter(&filtered);
    log.paint(painter, area, true, 25, true);
    QCOMPARE(log.m_rasterBuilds, builds + 1);
    QVERIFY(!log.repaintRegion(area, true, true).isEmpty());
    log.clear();
    QVERIFY(log.repaintRegion(area, true, true).isEmpty());
}

void TestTheme::backgroundAnimationOnlyDamagesChangingRows()
{
    BackgroundLog log;
    const auto oldTime = QDateTime::currentDateTime().addSecs(-5);
    for (int i = 0; i < 100; ++i)
        log.appendRuntime(i, oldTime, QStringLiteral("old line %1").arg(i));
    log.setAllLogs(true);
    QTest::qSleep(500); // 历史记录已打完，只有随后追加的一行参与动画。
    log.setAnimated(true);
    log.appendRuntime(101, QDateTime::currentDateTime(), QStringLiteral("new line still typing"));
    const QRect area(0, 0, 1200, 800);
    auto paint = [&] {
        QImage image(area.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        log.paint(painter, area, true, 25, true);
        return image;
    };
    const QImage before = paint();
    const QRegion dirty = log.repaintRegion(area, true, true, true);
    QVERIFY(dirty.boundingRect().height() < 50);
    QVERIFY(log.repaintRegion(area, true, true).boundingRect().height() > 500);
    QSignalSpy dataChanged(&log, &BackgroundLog::changed);
    QSignalSpy animationChanged(&log, &BackgroundLog::animationChanged);
    QTest::qSleep(100);
    QVERIFY(QMetaObject::invokeMethod(&log.m_typing, "timeout", Qt::DirectConnection));
    QCOMPARE(dataChanged.size(), 0);
    QCOMPARE(animationChanged.size(), 1);
    const QImage after = paint();
    QVERIFY(before != after);
    QCOMPARE(before.copy(QRect(0, 0, 1200, dirty.boundingRect().top())),
             after.copy(QRect(0, 0, 1200, dirty.boundingRect().top())));
    log.setAnimated(false);
    const QImage complete = paint();
    QVERIFY(complete != after);
    log.clear();
    log.appendRuntime(102, QDateTime::currentDateTime(), QString(100, QLatin1Char('x')));
    log.appendRuntime(103, QDateTime::currentDateTime(), QStringLiteral("x"));
    log.setAnimated(true);
    QVERIFY(log.m_typing.isActive());
    QTest::qSleep(50);
    QVERIFY(QMetaObject::invokeMethod(&log.m_typing, "timeout", Qt::DirectConnection));
    QVERIFY(log.m_typing.isActive()); // 最新短行完成后，前一条长行仍应继续打字。
}

void TestTheme::backgroundBurstPublishesOnThrottle()
{
    BackgroundLog log;
    log.append(QStringLiteral("←"), QStringLiteral("first"));
    QImage image(800, 400, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    log.paint(painter, image.rect(), true, 25, true);
    const auto builds = log.m_rasterBuilds;
    for (int i = 0; i < 100; ++i) {
        log.append(QStringLiteral("←"), QStringLiteral("burst %1").arg(i));
        log.paint(painter, image.rect(), true, 25, true);
    }
    QCOMPARE(log.m_rasterBuilds, builds); // 收包不能突破 100 ms 发布节流。
    QVERIFY(QMetaObject::invokeMethod(&log.m_throttle, "timeout", Qt::DirectConnection));
    log.paint(painter, image.rect(), true, 25, true);
    QCOMPARE(log.m_rasterBuilds, builds + 1);
    QCOMPARE(log.records().size(), 101);
}

void TestTheme::backgroundRasterTiming()
{
    for (int lines : {4, 400}) {
        BackgroundLog log;
        for (int i = 0; i < lines; ++i)
            log.append(QStringLiteral("←"), QStringLiteral("[WARN] 温度偏高 72.4 °C · 测试数据运行 %1 秒 0123456789 abcdefghijklmnopqrstuvwxyz").arg(i));
        const QRect area(0, 0, 1938, 1280);
        QImage target(area.size() * 2, QImage::Format_ARGB32_Premultiplied);
        target.setDevicePixelRatio(2);
        target.fill(Qt::transparent);
        QPainter painter(&target);
        log.paint(painter, area, true, 25, true);
        constexpr int repeats = 30;
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < repeats; ++i) log.paintHacker(painter, area, true, 0.25, false);
        const double directMs = timer.nsecsElapsed() / 1e6 / repeats;
        const auto builds = log.m_rasterBuilds;
        timer.restart();
        for (int i = 0; i < repeats; ++i) log.paint(painter, area, true, 25, true);
        const double cachedMs = timer.nsecsElapsed() / 1e6 / repeats;
        QCOMPARE(log.m_rasterBuilds, builds);
        qInfo("背景日志 %d 条 1938×1280 @2x: 直接文字绘制 %.3f ms，缓存合成 %.3f ms", lines, directMs, cachedMs);
    }
}

void TestTheme::focusedLogScrollAndFilters()
{
    RestoreLogAppearance restore;
    Theme::setSettings(Theme::Settings{}, false);
    BackgroundLog log;
    for (int i = 0; i < 400; ++i) log.append(QStringLiteral("←"), QString("line-%1 status").arg(i));
    FocusLogView view(&log);
    view.resize(700, 300);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    view.refresh();
    auto *text = view.findChild<QPlainTextEdit *>("focusLogText");
    auto *search = view.findChild<QLineEdit *>("focusLogSearch");
    auto *source = view.findChild<QComboBox *>("focusLogSource");
    auto *follow = view.findChild<QCheckBox *>("focusLogFollow");
    auto *latest = view.findChild<QPushButton *>("focusLogLatest");
    QVERIFY(text && search && source && follow && latest);
    auto *bar = text->verticalScrollBar();
    QVERIFY(bar->maximum() > 10);
    QCOMPARE(bar->value(), bar->maximum());
    bar->setValue(10);
    QVERIFY(!follow->isChecked());
    const QString anchor = text->document()->findBlockByNumber(bar->value()).text();
    // 缓存满后新增日志会淘汰首条，但正在阅读的行应留在原位置。
    log.append(QStringLiteral("←"), "new message");
    view.refresh();
    QCOMPARE(text->document()->findBlockByNumber(bar->value()).text(), anchor);
    latest->click();
    QVERIFY(follow->isChecked());
    QCOMPARE(bar->value(), bar->maximum());
    search->setText("LINE-399");
    QCOMPARE(text->document()->blockCount(), 1);
    QVERIFY(text->toPlainText().contains("line-399"));
    QTextCursor cursor = text->textCursor();
    cursor.select(QTextCursor::Document);
    text->setTextCursor(cursor);
    const QString selected = cursor.selectedText();
    log.append(QStringLiteral("←"), "line-399 extra matching message");
    view.refresh();
    QCOMPARE(text->textCursor().selectedText(), selected);
    log.appendRuntime(1, QDateTime::currentDateTime(), "[警告] worker message");
    search->setText("worker");
    source->setCurrentIndex(source->findData("all"));
    QVERIFY(text->toPlainText().contains("worker message"));
    source->setCurrentIndex(source->findData(QStringLiteral("←")));
    QVERIFY(text->toPlainText().isEmpty());
    source->setCurrentIndex(source->findData("APP"));
    QVERIFY(text->toPlainText().contains("worker message"));
    search->clear();
    log.clear();
    view.refresh();
    QVERIFY(text->toPlainText().isEmpty());
}

void TestTheme::focusedLogSharesSettings()
{
    RestoreLogAppearance restore;
    Theme::Settings appearance;
    appearance.backgroundLogSource = "APP";
    appearance.backgroundLogDetailed = true;
    Theme::setSettings(appearance, false);
    BackgroundLog log;
    log.append(QStringLiteral("←"), "device data");
    log.append(QStringLiteral("→"), "command data");
    const QDateTime time(QDate(2026, 11, 13), QTime(12, 34, 56, 123));
    log.appendRuntime(1, time, "[警告] runtime warning");
    FocusLogView view(&log);
    view.refresh();
    auto *source = view.findChild<QComboBox *>("focusLogSource");
    auto *text = view.findChild<QPlainTextEdit *>("focusLogText");
    QCOMPARE(source->currentData().toString(), QString("APP"));
    QVERIFY(text->toPlainText().startsWith("12:34:56.123  APP"));
    QVERIFY(!text->toPlainText().contains("device data"));
    // 在这里改来源，立即写入共用外观配置，保存/恢复后保持相同。
    source->setCurrentIndex(source->findData("all"));
    QCOMPARE(Theme::settings().logSource(), QString("all"));
    const auto saved = Theme::Settings::fromJson(Theme::settings().toJson());
    QCOMPARE(saved.logSource(), QString("all"));
    QVERIFY(text->toPlainText().contains("command data"));
    // 从外观侧修改来源和格式，同步回此处下拉框与文本。
    appearance.backgroundLogSource = QStringLiteral("←");
    appearance.backgroundLogDetailed = false;
    Theme::setSettings(appearance, false);
    QCOMPARE(source->currentData().toString(), QStringLiteral("←"));
    QCOMPARE(text->toPlainText(), QString("device data"));
    appearance.backgroundLogHacker = true;
    Theme::setSettings(appearance, false);
    QVERIFY(text->toPlainText().startsWith("["));
    QVERIFY(text->toPlainText().contains(QStringLiteral("RX ▸")));
    appearance.backgroundLogDetailed = true;
    Theme::setSettings(appearance, false);
    QVERIFY(text->toPlainText().contains("64 65 76 69 63 65"));
    log.setSource(appearance.logSource());
    QCOMPARE(log.visibleLines(true), QStringList{"device data"});
    const auto oldAll = Theme::Settings::fromJson(QJsonObject{{"backgroundLog", QJsonObject{{"all", true}}}});
    QCOMPARE(oldAll.logSource(), QString("all"));
    const auto unknown = Theme::Settings::fromJson(QJsonObject{{"backgroundLog", QJsonObject{{"source", "unknown"}}}});
    QCOMPARE(unknown.logSource(), QString("traffic"));
}

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"
