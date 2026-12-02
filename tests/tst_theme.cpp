// 外观设置的读取：用过已撤掉的「风格」(科幻 HUD)的设置，读回来是默认风格下用户调的颜色；背景日志的设置
#include <QJsonObject>
#include <QPainter>
#include <QApplication>
#include <QTest>

#include "ui/theme.h"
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
    void initTestCase()
    {
        // 没有组织名时 Windows 上的 QSettings(注册表)什么都存不进去，读到的永远是默认值；也免得碰真正的设置
        QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_theme"));
        Theme::apply(*qobject_cast<QApplication *>(QCoreApplication::instance()));
    }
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
    void settingsFromRemovedBackgroundLog();
    void themedIconNotCroppedAtLowDpr();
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
    // Windows 上设置在注册表里：这个对象的删除要 sync 才真的写进去，不然可能晚一步把下面 record 写的又删掉
    restore.settings.sync();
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
    QTest::qWait(50);  // 上面那次设置引起的(异步的)事件先处理完，下面只数轻量设置引起的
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

// 背景日志删掉了：老设置里的 "backgroundLog" 照样读得进来(忽略掉)，存的时候不再写
void TestTheme::settingsFromRemovedBackgroundLog()
{
    const QJsonObject old{{"mode", "dark"}, {"background", QJsonObject{{"tileOpacity", 40}}},
                          {"backgroundLog", QJsonObject{{"enabled", true}, {"style", "hacker"}, {"opacity", 60}}}};
    const Theme::Settings settings = Theme::Settings::fromJson(old);
    QCOMPARE(settings.tileOpacity, 40);
    QVERIFY(!settings.toJson().contains(QStringLiteral("backgroundLog")));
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

void TestTheme::themedIconNotCroppedAtLowDpr()
{
    const QIcon icon = Theme::icon(QStringLiteral("close"), QStringLiteral("mutedText"), 11, QStringLiteral("danger"));
    QVERIFY(!icon.isNull());

    auto checkMode = [&](QIcon::Mode mode, const QColor &expectedColor) {
        const QImage image = icon.pixmap(QSize(11, 11), 2.0, mode).toImage();
        QVERIFY(!image.isNull());
        const int midX = image.width() / 2;
        const int midY = image.height() / 2;
        int quadrants[4] = {0, 0, 0, 0};  // 左上 / 右上 / 左下 / 右下
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor pixel = image.pixelColor(x, y);
                if (pixel.alpha() <= 64)
                    continue;
                if (pixel.alpha() >= 200) {
                    // 着色后的像素 RGB 应与目标主题色一致（允许预乘反算的 ±1 舍入误差）
                    QVERIFY(std::abs(pixel.red() - expectedColor.red()) <= 1);
                    QVERIFY(std::abs(pixel.green() - expectedColor.green()) <= 1);
                    QVERIFY(std::abs(pixel.blue() - expectedColor.blue()) <= 1);
                }
                const int q = (y >= midY ? 2 : 0) + (x >= midX ? 1 : 0);
                ++quadrants[q];
            }
        }
        // × 图标四个象限都应有笔画；若非 2× 屏发生左上角裁切，右上/左下象限会为空
        for (int q = 0; q < 4; ++q)
            QVERIFY2(quadrants[q] > 0, qPrintable(QStringLiteral("象限 %1 为空，图标被裁切").arg(q)));
    };

    checkMode(QIcon::Normal, Theme::color(QStringLiteral("mutedText")));
    checkMode(QIcon::Active, Theme::color(QStringLiteral("danger")));
}

// 背景日志：存进去读出来一样；老设置没有这一项是关着的；不透明度超范围夹回来
QTEST_MAIN(TestTheme)
#include "tst_theme.moc"
