// 波形图的参考波形：读 CSV、存进布局再读回、文件没了不出错
#include <QDir>
#include <ctime>
#include <QFile>
#include <QJsonObject>
#include <QTest>
#include <QRegularExpression>
#include <QAction>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QEnterEvent>
#include <QToolButton>
#include <QMenu>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QElapsedTimer>
#include <QEventLoop>
#include <algorithm>
#include <limits>
#include "ui/plotstyle.h"
#include <QSignalSpy>
#include <QTimer>
#include <QThread>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QTableWidget>
#include <QSemaphore>
#include <atomic>
#include <memory>
#include "ui/latestcomputation.h"
#include "ui/plotexport.h"
#include <QJsonArray>
#include "ui/harmonicpanel.h"

#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/waveformtile.h"
#include "ui/detailwaveformtile.h"
#if defined(VELIX_HAS_DIRECT_OPENGL)
#include <QOpenGLWidget>
#endif
#include "ui/waveformview.h"
#include "comm/replaysource.h"
#include "comm/streamdecoder.h"
#include "ui/spectrumview.h"
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include "ui/displayframeclock.h"
#include "ui/waveformgpurenderer.h"
#include "ui/smoothing.h"
#include <QScopeGuard>
#if defined(VELIX_HAS_OPENGL)
#include <QOpenGLContext>
#include <QOffscreenSurface>
#endif
#include "ui/backgroundlog.h"
#include "ui/connection/simulatedpanel.h"
#include "comm/simulatedsource.h"

class TestReference : public QObject
{
    Q_OBJECT
private slots:
    void detailWaveformSettings();
    void detailWaveformDirectDisplay();
    void detailWaveformDenseGpuZoom();
    void denseWaveformAntiAliased();
    void liveWaveformTiming();
    void denseThreeChannelTiming();
    void gpuCurvesClearClipScaleAndRestoreContext();
    void gpuDenseWarmupLeavesRealFrameUnchanged();
    void gpuZoomKeepsOriginalSamplesAndVectorExport();
    void gpuVerticalZoomAndPanReturnToCache();
    void gpuBurstRangesReuseBuffers();
    void gpuPreparedBeforeDataAndRetainedWhileVisible();
    void performanceSourceSettings();
    void zoomWaveformTiming();
    void denseWindowTiming();
    void repairedRasterMatchesFullDrawing();
    void replayFileTiming();
    void playbackClockRefreshesBetweenPackets();
    void displayClockCoalescesDirtyRegions();
    void displayClockIgnoresEmptyTailButReportsRealStalls();
    void backgroundRepaintKeepsSubmittedFrame();
    void waveformRefreshSurvivesBackgroundPaint();
    void rasterCacheReusesOnlyUnchangedGeometry_data();
    void rasterCacheReusesOnlyUnchangedGeometry();
    void rawRollingReusesMostRasterBlocks();
    void asynchronousSpectrumMatchesSnapshot();
    void spectrumDropsObsoleteSettings();
    void automaticRateUpdatesDoNotStarveResults();
    void asynchronousMeasurementsMatchVisibleSamples();
    void waveformReusesUnchangedHistory();
    void integralMeasurementUnitsAndCache();
    void floatingMeasurementPanels();
    void measurementFieldsPersist();
    void measurementExportIsCompleteSnapshot();
    void measurementsUseVisibleSamples();
    void measurementColumnsStayStable();
    void triggerHandleAvoidsCloseButton();
    void triggerDragStaysInsideAxis();
    void triggerToggleDoesNotAccumulateConnections();
    void hiddenPlotsStopRefreshing();
    void loadSaveAndMissing();
    void decompositionWithinWaveform();
private:
    void verifyGpuCache(WaveformView &view, ChannelStore &store, WaveformGpuRenderer &probe);
};

namespace {

// 人为占住计算线程，验证界面继续响应、请求快照不受后续输入影响。
class ComputationPause
{
public:
    ComputationPause()
    {
        for (int i = 0; i < 2; ++i) {
            holds.push_back(QtConcurrent::run(controlComputationPool(), [gate = gate, count = count] {
                ++*count;
                gate->acquire();
            }));
        }
    }
    ~ComputationPause() { resume(); controlComputationPool()->waitForDone(); }
    int started() const { return count->load(); }
    void resume() { if (!released) { released = true; gate->release(2); } }
private:
    std::shared_ptr<QSemaphore> gate = std::make_shared<QSemaphore>();
    std::shared_ptr<std::atomic<int>> count = std::make_shared<std::atomic<int>>(0);
    std::vector<QFuture<void>> holds;
    bool released = false;
};

// 只比较测量文字，排除曲线、透明底色和背景重绘对截图的影响。
QImage measurementInk(WaveformView &view, bool header)
{
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&view, &leave);
    const auto source = view.grab().toImage().scaled(view.size(), Qt::IgnoreAspectRatio, Qt::FastTransformation);
    const QFontMetricsF metrics(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const double line = metrics.height() + 2;
    const double bottom = view.measurementPanelRect().bottom();
    const int top = int(std::floor(bottom - (header ? 2 : 1) * line - 4));
    const int height = int(std::ceil(line));
    QImage mask(view.width(), height, QImage::Format_Grayscale8);
    mask.fill(0);
    const auto ink = header ? PlotStyle::axisText() : PlotStyle::legendText();
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < view.width(); ++x) {
            const auto pixel = source.pixelColor(x, top + y);
            // 小字号的细笔画可能全经过抗锯齿，没有恰好等于前景色的像素。
            if (std::abs(pixel.red() - ink.red()) <= 8 && std::abs(pixel.green() - ink.green()) <= 8
                && std::abs(pixel.blue() - ink.blue()) <= 8) mask.scanLine(y)[x] = 255;
        }
    }
    return mask;
}

int inkCount(const QImage &mask)
{
    int count = 0;
    for (int y = 0; y < mask.height(); ++y)
        for (int x = 0; x < mask.width(); ++x) count += mask.constScanLine(y)[x] != 0;
    return count;
}

class MenuWaveformTile : public WaveformTile
{
public:
    using WaveformTile::WaveformTile;
    using WaveformTile::fillContextMenu;
};

} // namespace

void TestReference::detailWaveformSettings()
{
    ChannelStore store;
    TimeWindow time(&store);
    DetailWaveformTile tile(QStringLiteral("GPU"), &store, &time);
    auto state = tile.toJson();
    state["settings"] = QJsonObject{{"channels", QJsonArray{0, 2}}, {"autoY", false},
                                    {"low", -12}, {"high", 12}, {"fps", 90}, {"screenSync", false}};
    tile.loadJson(state);
    QCOMPARE(tile.toJson().value("type").toString(), QStringLiteral("detailwaveform"));
    QCOMPARE(tile.toJson().value("settings").toObject(), state.value("settings").toObject());
    auto legacy = state.value("settings").toObject(); legacy.remove("screenSync"); legacy["fps"] = 60;
    auto oldState = state; oldState["settings"] = legacy; tile.loadJson(oldState);
    QVERIFY(tile.toJson().value("settings").toObject().value("screenSync").toBool());
    legacy["screenSync"] = false; oldState["settings"] = legacy; tile.loadJson(oldState);
    QVERIFY(!tile.toJson().value("settings").toObject().value("screenSync").toBool());
    tile.loadJson(state);
    tile.channelRemoved(1);
    QCOMPARE(tile.toJson().value("settings").toObject().value("channels").toArray(), QJsonArray({0, 1}));
    tile.channelInserted(0);
    QCOMPARE(tile.toJson().value("settings").toObject().value("channels").toArray(), QJsonArray({1, 2}));
}

void TestReference::detailWaveformDenseGpuZoom()
{
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) QSKIP("Needs native OpenGL window");
    ChannelStore store;
    QList<QList<float>> frames;
    for (int i = 0; i < 100000; ++i)
        frames.append({i % 97 == 0 ? 8.f : float(std::sin(i * 2.1)), float(std::cos(i * 1.7))});
    store.appendFrames(frames);
    TimeWindow time(&store); time.setSize(100000); time.setPaused(true);
    DetailWaveformTile tile(QStringLiteral("Dense GPU"), &store, &time);
    auto state = tile.toJson();
    state["settings"] = QJsonObject{{"channels", QJsonArray{0, 1}}, {"autoY", false}, {"low", -10}, {"high", 10}};
    tile.loadJson(state); tile.resize(960, 420); tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *view = tile.findChild<QOpenGLWidget *>(); QVERIFY(view);
    QTRY_VERIFY(view->isValid()); QTest::qWait(80);
    const auto before = view->grabFramebuffer();
    const auto uploads = view->property("gpuVertexUploads").toULongLong();
    QVERIFY(uploads > 6); // The initial frame populated more blocks than a scroll may replace.
    for (int i = 0; i < 12; ++i) {
        QWheelEvent wheel(QPointF(300, 180), view->mapToGlobal(QPoint(300, 180)), QPoint(), QPoint(0, 120),
                          Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(view, &wheel);
        view->repaint();
    }
    QVERIFY(view->grabFramebuffer() != before);
    QCOMPARE(view->property("gpuVertexUploads").toULongLong(), uploads);
    // A live scroll replaces only the edge blocks of each channel.
    time.setPaused(false);
    QTest::qWait(80);
    view->grabFramebuffer();
    const auto beforeScroll = view->property("gpuVertexUploads").toULongLong();
    for (int batch = 0; batch < 8; ++batch) {
        store.appendFrames(frames.mid(batch * 32, 32));
        view->grabFramebuffer();
    }
    const auto scrollUploads = view->property("gpuVertexUploads").toULongLong() - beforeScroll;
    QVERIFY(scrollUploads > 0);
    QVERIFY2(scrollUploads <= 8 * 6, "Real-time scroll rebuilt sealed history blocks");
    // Data-coordinate buffers survive repeated vertical zoom without rebuilding or uploading geometry.
    tile.channelRemoved(0); view->repaint();
    QVERIFY(!view->grabFramebuffer().isNull());
#else
    QSKIP("OpenGLWidgets unavailable");
#endif
}

void TestReference::detailWaveformDirectDisplay()
{
#if defined(VELIX_HAS_DIRECT_OPENGL)
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) QSKIP("Needs native OpenGL window");
    ChannelStore store;
    QList<QList<float>> frames;
    for (int i = 0; i < 10000; ++i) frames.append({float(std::sin(i * .01)), float(std::cos(i * .01))});
    store.appendFrames(frames);
    TimeWindow time(&store); time.setSize(5000); time.setFrameIntervalUs(1000); time.setPaused(true);
    DetailWaveformTile tile(QStringLiteral("细节波形 GPU"), &store, &time);
    auto state = tile.toJson();
    state["settings"] = QJsonObject{{"channels", QJsonArray{0, 1}}, {"autoY", false}, {"low", -1.2}, {"high", 1.2}, {"fps", 60}};
    tile.loadJson(state); tile.resize(960, 420);
    QPalette colors = tile.palette(); colors.setColor(QPalette::WindowText, Theme::color(QStringLiteral("text")));
    tile.setPalette(colors); tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *view = tile.findChild<QOpenGLWidget *>(); QVERIFY(view);
    QTRY_VERIFY(view->isValid());
    QTest::qWait(100);
    // Only the test takes a screenshot; normal refresh never reads framebuffer pixels back.
    const QImage before = view->grabFramebuffer(); QVERIFY(!before.isNull());
    int colored = 0;
    for (int y = 70; y < before.height()-60; ++y) for (int x = 120; x < before.width()-30; ++x) {
        QColor color = before.pixelColor(x, y);
        if (color.saturation() > 150 && color.value() > 120) ++colored;
    }
    QVERIFY(colored > 500);
    store.appendFrames(frames);
    view->update(); QTest::qWait(50);
    QCOMPARE(view->grabFramebuffer(), before); // Paused window stays anchored as data arrives.
    auto settings = state.value("settings").toObject(); settings["low"] = -5; settings["high"] = 5;
    state["settings"] = settings; tile.loadJson(state); QTest::qWait(50);
    QVERIFY(view->grabFramebuffer() != before);
    if (qEnvironmentVariableIsSet("VELIX_DETAIL_SCREENSHOT"))
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_DETAIL_SCREENSHOT")));
    tile.hide(); tile.show(); QTest::qWait(50); QVERIFY(view->isValid());
#else
    QSKIP("OpenGLWidgets unavailable");
#endif
}

void TestReference::asynchronousSpectrumMatchesSnapshot()
{
    ChannelStore store(100000);
    QList<QList<float>> rows;
    std::vector<float> sine, cosine;
    for (int i = 0; i < 65536; ++i) {
        const double phase = 6.283185307179586 * 17 * i / 1000;
        sine.push_back(float(std::sin(phase)));
        cosine.push_back(float(std::cos(phase)));
        rows.append({sine.back(), cosine.back()});
    }
    store.appendFrames(rows);
    TimeWindow window(&store);
    window.setSize(rows.size()); window.setPaused(true); window.setFrameIntervalUs(1000);
    FrameRateMeter meter(&store);
    ComputationPause pause;
    QTRY_COMPARE(pause.started(), 2);
    SpectrumView view(&store, &window, &meter);
    view.setChannelFilter([](int) { return true; });
    QSignalSpy ready(&view, &SpectrumView::analysisReady);
    view.show();
    QVERIFY(!view.spectrum(0));
    bool heartbeat = false;
    QTimer::singleShot(0, &view, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QCOMPARE(ready.count(), 0); // FFT 没有阻塞界面，也没有同步计算。
    store.appendFrames({{99.0f, -99.0f}}); // 后续输入不能改变工作线程持有的快照。
    pause.resume();
    QTRY_VERIFY(view.spectrum(0) && view.spectrum(1));
    const auto expectedSine = Spectrum::compute(sine, 1000);
    const auto expectedCosine = Spectrum::compute(cosine, 1000);
    QCOMPARE(view.spectrum(0)->amplitude, expectedSine.amplitude);
    QCOMPARE(view.spectrum(1)->amplitude, expectedCosine.amplitude);
    QCOMPARE(view.spectrum(0)->resolutionHz, expectedSine.resolutionHz);
    QCOMPARE(view.spectrum(0)->sampleCount, 65536);
}

void TestReference::spectrumDropsObsoleteSettings()
{
    ChannelStore store(20000);
    QList<QList<float>> rows;
    for (int i = 0; i < 10000; ++i) rows.append({float(std::sin(i * 0.03)), float(std::cos(i * 0.05))});
    store.appendFrames(rows);
    TimeWindow window(&store);
    window.setSize(10000); window.setPaused(true);
    FrameRateMeter meter(&store);
    ComputationPause pause;
    QTRY_COMPARE(pause.started(), 2);
    SpectrumView view(&store, &window, &meter);
    view.setManualSampleRate(1000);
    view.setChannelFilter([](int c) { return c == 0; });
    QSignalSpy ready(&view, &SpectrumView::analysisReady);
    view.show();
    view.setChannelFilter([](int c) { return c == 1; });
    view.setManualSampleRate(2000);
    window.setSize(1024);
    QTest::qWait(150); // 定时器提交最新设置，旧任务尚未开始。
    pause.resume();
    QTRY_VERIFY(view.spectrum(1));
    QVERIFY(!view.spectrum(0));
    QCOMPARE(ready.count(), 1);
    std::vector<float> expected;
    for (int i = rows.size() - 1024; i < rows.size(); ++i) expected.push_back(rows[i][1]);
    QCOMPARE(view.spectrum(1)->amplitude, Spectrum::compute(expected, 2000).amplitude);
    store.clear();
    QCoreApplication::processEvents();
    QVERIFY(!view.spectrum(1)); // 清空后旧代结果不能复活。
}

void TestReference::automaticRateUpdatesDoNotStarveResults()
{
    ChannelStore store(20000);
    QList<QList<float>> rows;
    for (int i = 0; i < 10000; ++i) rows.append(QList<float>{float(std::sin(i * 0.03))});
    store.appendFrames(rows);
    TimeWindow window(&store);
    window.setSize(10000);
    FrameRateMeter meter(&store);
    for (auto *timer : meter.findChildren<QTimer *>()) timer->stop();
    meter.addSample(0, 1000);
    meter.addSample(1000, 2000);
    QCOMPARE(meter.rate(), 1000.0);
    ComputationPause pause;
    QTRY_COMPARE(pause.started(), 2);
    SpectrumView view(&store, &window, &meter);
    view.setChannelFilter([](int) { return true; });
    QList<double> resolutions;
    connect(&view, &SpectrumView::analysisReady, &view, [&] {
        resolutions.append(view.spectrum(0)->binHz);
    });
    view.show();
    meter.addSample(2000, 3400);
    QCOMPARE(meter.rate(), 1200.0);
    QTest::qWait(150); // 实测帧率变了，新请求排在旧快照后；旧计算仍应能交付。
    pause.resume();
    QTRY_COMPARE(resolutions.size(), 2);
    QCOMPARE(resolutions[0], 1000.0 / 16384);
    QCOMPARE(resolutions[1], 1200.0 / 16384);
}

void TestReference::asynchronousMeasurementsMatchVisibleSamples()
{
    ChannelStore store(150000);
    QList<QList<float>> rows;
    std::vector<float> expected;
    for (int i = 0; i < 100000; ++i) {
        const float value = i % 173 == 0 ? std::numeric_limits<float>::quiet_NaN() : float(3 * std::sin(i * 0.01));
        rows.append({value, 2.0f});
        expected.push_back(std::isfinite(value) && std::abs(value) <= 1 ? value : std::numeric_limits<float>::quiet_NaN());
    }
    store.appendFrames(rows);
    TimeWindow window(&store);
    window.setSize(rows.size()); window.setPaused(true); window.setFrameIntervalUs(1000);
    ComputationPause pause;
    QTRY_COMPARE(pause.started(), 2);
    WaveformView view(&store, &window);
    view.resize(900, 500); view.setShowAllChannels(true); view.setMeasureShown(true);
    view.setManualYRange(-4, 4);
    view.show(); view.grab();
    QVERIFY(!view.measurement(0));
    view.setManualYRange(-1, 1);
    view.setMeasurementFields(WaveformView::measurementFieldKeys());
    view.grab();
    QSignalSpy ready(&view, &WaveformView::measurementsReady);
    bool heartbeat = false;
    QTimer::singleShot(0, &view, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QCOMPARE(ready.count(), 0);
    pause.resume();
    QTRY_VERIFY(view.measurement(0) && view.measurement(1));
    const auto actual = *view.measurement(0);
    const auto reference = Measure::compute(expected);
    QCOMPARE(actual.count, reference.count);
    QCOMPARE(actual.min, reference.min);
    QCOMPARE(actual.max, reference.max);
    QCOMPARE(actual.mean, reference.mean);
    QCOMPARE(actual.rms, reference.rms);
    QCOMPARE(actual.integralFrames, reference.integralFrames);
    QCOMPARE(actual.absoluteIntegralFrames, reference.absoluteIntegralFrames);
    QCOMPARE(actual.standardDeviation, reference.standardDeviation);
    QCOMPARE(actual.integratedIntervals, reference.integratedIntervals);
    QCOMPARE(actual.periodFrames, reference.periodFrames);
    QCOMPARE(view.measurement(1)->count, 0); // 全部在纵轴范围外，不能混入统计。
    QCOMPARE(ready.count(), 1);
    store.clear();
    view.grab();
    QVERIFY(!view.measurement(0));
}

void TestReference::waveformReusesUnchangedHistory()
{
    ChannelStore store(4096);
    QList<QList<float>> rows;
    for (int i = 0; i < 2000; ++i) rows.append(QList<float>{float(std::sin(i * 0.02))});
    store.appendFrames(rows);
    const int generated = store.addVirtualChannel("generated", QString(), store.channel(0).color);
    for (int i = 0; i < 2000; ++i) store.setSampleAtFrame(generated, i, float(std::cos(i * 0.02)));
    TimeWindow window(&store);
    window.setSize(300); window.setPaused(true); window.setScrollBack(1400);
    WaveformView view(&store, &window);
    view.resize(900, 500); view.setChannelShown(generated, true);
    view.setManualYRange(-2, 2); view.setInfoVisible(false); view.show();
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    const auto first = view.grab().toImage();
    const auto count = view.tracePreparationCount();
    for (int i = 0; i < 20; ++i) view.grab(); // 模拟背景、遮挡恢复、鼠标交互引起的重绘。
    QCOMPARE(view.tracePreparationCount(), count);
    QVERIFY(count > 0);
    QCOMPARE(view.grab().toImage(), first);
    store.appendFrames(QList<QList<float>>(128, {9.0f}));
    view.grab();
    QCOMPARE(view.tracePreparationCount(), count); // 正在接收的数据位于暂停窗口外。
    QCOMPARE(window.currentRange().firstFrameNumber, qint64(300));
    store.setSampleAtFrame(generated, 400, 1.8f); // 历史计算通道被改写：必须立即重建。
    const auto changed = view.grab().toImage();
    QCOMPARE(view.tracePreparationCount(), count + 1);
    QVERIFY(first != changed);
    view.setPointsOnly(true); view.grab();
    QCOMPARE(view.tracePreparationCount(), count + 2);
    view.resize(1100, 500); view.grab();
    QCOMPARE(view.tracePreparationCount(), count + 3);
    store.setAlias(generated, "renamed"); view.grab();
    QCOMPARE(view.tracePreparationCount(), count + 4);
    store.clear(); view.grab();
    store.appendFrames(rows); view.grab(); // 清空、重连不能复用旧内容。
    window.setPaused(false); view.grab();
    QVERIFY(view.tracePreparationCount() > count + 4);
}

class TimedWaveform : public WaveformView {
public:
    using WaveformView::WaveformView;
    QElapsedTimer clock;
    std::vector<double> starts, costs;
    void paintEvent(QPaintEvent *event) override {
        if (!clock.isValid()) clock.start();
        const double start = clock.nsecsElapsed() / 1e6;
        starts.push_back(start);
        const auto cpuStart = std::clock();
        const auto previousRasters = rasterPreparationCount();
        WaveformView::paintEvent(event);
        if (qEnvironmentVariableIsSet("VELIX_DENSE_PROFILE") && clock.nsecsElapsed() / 1e6 - start > 25)
            qInfo() << "slow waveform" << clock.nsecsElapsed()/1e6-start << "raster blocks" << rasterPreparationCount()-previousRasters << "CPU ms" << (std::clock()-cpuStart)*1000.0/CLOCKS_PER_SEC;
        costs.push_back(clock.nsecsElapsed() / 1e6 - start);
    }
};
void TestReference::waveformRefreshSurvivesBackgroundPaint()
{
    ChannelStore store(1000); store.appendFrames({{0}, {1}});
    TimeWindow window(&store);
    TimedWaveform view(&store, &window);
    view.resize(400, 250); view.setShowAllChannels(true); view.setManualYRange(-2, 2); view.show();
    QCoreApplication::processEvents();
    auto *timer = view.findChild<QTimer *>("waveformRefresh");
    QVERIFY(timer); timer->stop();
    auto tick = [&] { QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection); QCoreApplication::processEvents(); };
    tick();
    store.appendFrames({{.5f}});
    view.repaint(); // 模拟背景在正常刷新前抢先导致的重绘。
    const auto before = view.starts.size();
    tick();
    QVERIFY(view.starts.size() > before); // 正常刷新不能因此跳过一拍。
    const auto after = view.starts.size();
    tick();
    QCOMPARE(view.starts.size(), after); // 无新数据不空转。
    window.setPaused(true); QCoreApplication::processEvents();
    const auto paused = view.starts.size();
    store.appendFrames({{-.5f}}); tick();
    QCOMPARE(view.starts.size(), paused);
}

void TestReference::rasterCacheReusesOnlyUnchangedGeometry_data()
{
    QTest::addColumn<int>("frames");
    QTest::newRow("raw-short-window") << 600;
    QTest::newRow("dense-envelope") << 12000;
}

void TestReference::rasterCacheReusesOnlyUnchangedGeometry()
{
    QFETCH(int, frames);
    ChannelStore store(20000);
    const int channel = store.addVirtualChannel("signal", "V", Qt::blue);
    for (int i = 0; i < 16000; ++i) store.appendVirtualFrame({{channel, float(std::sin(i * .00628))}});
    TimeWindow window(&store); window.setSize(frames); window.setPaused(true); window.setScrollBack(1000);
    WaveformView view(&store, &window);
    view.resize(700, 300); view.setChannelShown(channel, true); view.setManualYRange(-2, 2); view.setInfoVisible(false); view.show();
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    const auto initial = view.grab().toImage();
    const auto prepared = view.rasterPreparationCount();
    QVERIFY(prepared > 0);
    for (int i = 0; i < 5; ++i) view.grab();
    QCOMPARE(view.rasterPreparationCount(), prepared);
    store.appendVirtualFrame({{channel, 9}}); view.grab();
    QCOMPARE(view.rasterPreparationCount(), prepared); // 窗口外收到的数据不能使冻结画面失效。
    QCOMPARE(view.grab().toImage(), initial);
    store.setSampleAtFrame(channel, window.currentRange().firstFrameNumber + frames / 2, 1.8f);
    QVERIFY(view.grab().toImage() != initial);
    QVERIFY(view.rasterPreparationCount() > prepared);
    auto count = view.rasterPreparationCount();
    view.setManualYRange(-1, 1); view.grab();
    QVERIFY(view.rasterPreparationCount() > count);
    count = view.rasterPreparationCount();
    // 缩放与历史滚动均需刷新相应的几何；矢量导出不复用位图。
    view.resize(800, 300); view.grab();
    QVERIFY(view.rasterPreparationCount() > count);
    const auto vector = PlotExport::capture(&view, true);
    QVERIFY(!vector.picture.isNull());
    count = view.rasterPreparationCount();
    view.grab(); QVERIFY(view.rasterPreparationCount() > count);
    view.setPointsOnly(true); view.grab();
    count = view.rasterPreparationCount();
    view.setPointsOnly(false); view.grab();
    QVERIFY(view.rasterPreparationCount() > count);
    store.clear(); view.grab();
}

void TestReference::rawRollingReusesMostRasterBlocks()
{
    ChannelStore store(20000);
    QList<QList<float>> rows;
    quint32 seed = 1;
    auto append = [&](int count) {
        rows.clear();
        for (int i = 0; i < count; ++i) {
            seed = seed * 1664525u + 1013904223u;
            rows.append(QList<float>{float(2010 + (seed >> 31))});
        }
        store.appendFrames(rows);
    };
    append(5000);
    TimeWindow window(&store); window.setSize(1476); window.setFrameIntervalUs(1000);
    WaveformView view(&store, &window);
    view.resize(1400, 400); view.setChannelShown(0, true); view.setManualYRange(2009, 2012); view.show();
    view.grab();
    auto before = view.rasterPreparationCount();
    QVERIFY(before > 20);
    for (int i = 0; i < 10; ++i) {
        append(48); view.grab();
        const auto now = view.rasterPreparationCount();
        QVERIFY(now > before);
        QVERIFY2(now - before < 16, "短窗口滚动应复用绝大多数图块，不能每帧重新描整条曲线");
        before = now;
    }
    QCOMPARE(store.totalFrames(), qint64(5480));
}

class PaintCounter : public QWidget
{
public:
    using QWidget::QWidget;
    int paints = 0;
    void paintEvent(QPaintEvent *) override {
        ++paints;
        QPainter painter(this); painter.fillRect(rect(), palette().window());
    }
};

void TestReference::displayClockCoalescesDirtyRegions()
{
    QWidget root;
    auto *layout = new QHBoxLayout(&root);
    PaintCounter left, right;
    left.setAttribute(Qt::WA_OpaquePaintEvent); right.setAttribute(Qt::WA_OpaquePaintEvent);
    layout->addWidget(&left); layout->addWidget(&right);
    root.resize(600, 250); root.show();
    QVERIFY(QTest::qWaitForWindowExposed(&root)); QTest::qWait(30);
    auto *clock = DisplayFrameClock::forWidget(&left);
    QVERIFY(clock); QCOMPARE(clock, DisplayFrameClock::forWidget(&right));
    const int untouched = right.paints;
    int callbacks = 0;
    clock->subscribe(&left, [&](quint64) { ++callbacks; left.update(); return callbacks < 3; });
    for (int i = 0; i < 100; ++i) clock->requestFrame();
    QTRY_COMPARE_WITH_TIMEOUT(callbacks, 3, 1000);
    QTest::qWait(25); QCOMPARE(callbacks, 3);
    QCOMPARE(right.paints, untouched); // 不能走 QWidgetWindow 的整窗 repaint，否则每一帧都会重画右边。
    clock->unsubscribe(&left);
    auto *temporary = new PaintCounter(&root); temporary->show();
    int removed = 0;
    clock->subscribe(temporary, [&](quint64) { ++removed; delete temporary; return true; });
    clock->requestFrame();
    QTRY_COMPARE_WITH_TIMEOUT(removed, 1, 1000);
    QTest::qWait(25); QCOMPARE(removed, 1); // 删除订阅者不会继续调用悬空回调。
}

void TestReference::displayClockIgnoresEmptyTailButReportsRealStalls()
{
    QWidget root;
    PaintCounter active(&root), idle(&root);
    active.resize(200, 100); idle.setGeometry(200, 0, 200, 100);
    root.resize(400, 100); root.show();
    QVERIFY(QTest::qWaitForWindowExposed(&root));
    auto *clock = DisplayFrameClock::forWidget(&active);
    QVERIFY(clock);
    bool draw = false;
    clock->subscribe(&active, [&](quint64) { if (draw) active.update(); return draw; });
    clock->subscribe(&idle, [](quint64) { return false; });
    auto deliverDelayed = [&](bool previouslyActive) {
        clock->m_active = previouslyActive;
        clock->m_pending = true;
        clock->m_lastDeliveryNs = clock->m_clock.nsecsElapsed() - 200000000;
        QEvent event(QEvent::UpdateRequest);
        QVERIFY(clock->eventFilter(root.windowHandle(), &event));
    };
    // 断开后最后一个排队刷新没有新内容：不报告，也不消耗真正长帧的日志限流。
    deliverDelayed(true);
    QCOMPARE(clock->m_lastSlowReportMs, qint64(-10000));
    QVERIFY(!clock->m_active);
    draw = true;
    // 真正空闲后重新开始刷新，同样不能把空闲时间算成卡顿。
    deliverDelayed(false);
    QCOMPARE(clock->m_lastSlowReportMs, qint64(-10000));
    // 持续刷新中确实提交新画面：仍报告长间隔，计数只算本次提交画面的控件。
    QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("界面刷新停顿：.*活跃波形 1")));
    deliverDelayed(true);
    QVERIFY(clock->m_lastSlowReportMs >= 0);
    QCoreApplication::sendPostedEvents(clock, QEvent::MetaCall);
    draw = false;
    clock->unsubscribe(&active); clock->unsubscribe(&idle);
}

void TestReference::backgroundRepaintKeepsSubmittedFrame()
{
    ChannelStore store(20000);
    store.appendFrames(QList<QList<float>>(2000, {1.0f}));
    TimeWindow window(&store); window.setSize(300);
    QWidget root; auto *layout = new QVBoxLayout(&root);
    auto *view = new TimedWaveform(&store, &window, &root);
    layout->addWidget(view); view->setChannelShown(0, true); view->setManualYRange(-2, 2);
    root.resize(800, 400); root.show(); QVERIFY(QTest::qWaitForWindowExposed(&root));
    auto *clock = DisplayFrameClock::forWidget(view); QVERIFY(clock); view->setDisplayFrameClock(clock);
    QTRY_VERIFY_WITH_TIMEOUT(clock->deliveredFrames() > 0, 1000);
    const double submitted = view->presentedFrameEnd();
    store.appendFrames(QList<QList<float>>(80, {1.0f}));
    root.repaint();
    QCOMPARE(view->presentedFrameEnd(), submitted); // 背景刷新不能绕过屏幕时钟推进横轴。
    QTRY_VERIFY_WITH_TIMEOUT(view->presentedFrameEnd() > submitted, 1000);
    window.setPaused(true); QTest::qWait(30);
    const double frozen = view->presentedFrameEnd();
    store.appendFrames(QList<QList<float>>(80, {1.0f})); root.repaint(); QTest::qWait(30);
    QCOMPARE(view->presentedFrameEnd(), frozen);
    view->setYSmoothing(true); view->setAutoY();
    QTRY_VERIFY_WITH_TIMEOUT(view->yMax() > 2.001, 1000);
    const double axis = view->yMax();
    QThread::msleep(15); root.repaint();
    QCOMPARE(view->yMax(), axis); // 背景重绘也不能额外推进纵轴动画。
    view->hide(); const auto paints = view->starts.size(); QTest::qWait(30);
    QCOMPARE(view->starts.size(), paints);
}

void TestReference::playbackClockRefreshesBetweenPackets()
{
    ChannelStore store(20000);
    TimeWindow window(&store); window.setSize(500); window.setPlaybackScrollEnabled(true);
    for (int t = 0; t <= 300; t += 10) {
        store.appendFrames(QList<QList<float>>(30, {1.0f}));
        window.notePlaybackFrames(t, 1); QTest::qWait(10);
    }
    TimedWaveform view(&store, &window);
    view.resize(700, 300); view.setChannelShown(0, true); view.setManualYRange(-2, 2); view.show();
    view.findChild<QTimer *>("waveformRefresh")->setInterval(8);
    QTest::qWait(20);
    const auto before = view.starts.size();
    const auto frameCount = store.totalFrames();
    auto end = [&] { const auto r = window.currentRange(); return double(r.firstFrameNumber + r.count) - r.fraction; };
    const auto previous = end();
    QTest::qWait(20);
    QCOMPARE(store.totalFrames(), frameCount);
    QVERIFY(view.starts.size() > before); // 包间没有新数据也要按时钟推进，不能仍只靠接收计数刷新。
    QVERIFY(end() > previous);
    window.setPaused(true); QTest::qWait(20);
    const auto pausedPaints = view.starts.size(); const double stopped = end();
    QTest::qWait(30);
    QCOMPARE(view.starts.size(), pausedPaints); QCOMPARE(end(), stopped);
}

void TestReference::replayFileTiming()
{
    const QString path = qEnvironmentVariable("VELIX_REPLAY_FILE");
    if (path.isEmpty()) QSKIP("设置 VELIX_REPLAY_FILE 可测实际录制回放与绘图节奏");
    const bool fastest = qEnvironmentVariableIsSet("VELIX_REPLAY_FASTEST");
    for (bool visible : {false, true}) {
        if (fastest && visible) continue;
        ChannelStore store(20000);
        TimeWindow window(&store); window.setSize(4504); window.setFrameIntervalUs(1000);
        StreamDecoder decoder;
        ReplaySource source;
        TimedWaveform view(&store, &window);
        view.resize(1400, 800); view.setChannelShown(0, true); view.setManualYRange(2009, 2012);
        view.setInfoVisible(false);
        QTimer ambient;
        if (visible) {
            view.show();
            view.findChild<QTimer *>("waveformRefresh")->setInterval(6); // 高刷新率场景。
            if (qEnvironmentVariableIsSet("VELIX_DISPLAY_SYNC")) {
                view.setDisplayFrameClock(DisplayFrameClock::forWidget(&view));
                connect(&ambient, &QTimer::timeout, &view, qOverload<>(&QWidget::update));
                ambient.start(66); // 模拟背景额外请求重绘；不能推进屏幕提交的时间位置。
            }
        }
        connect(&decoder, &StreamDecoder::framesDecoded, &store, &ChannelStore::appendFrames);
        connect(&decoder, &StreamDecoder::framesDecoded, &window, [&] {
            window.notePlaybackFrames(source.timestampSeconds() * 1000, source.playbackSpeed());
        });
        QElapsedTimer clock; clock.start();
        qint64 workNs = 0, callbacks = 0;
        double lastTimestamp = 0, worstLag = 0;
        connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &bytes) {
            lastTimestamp = source.timestampSeconds();
            worstLag = std::max(worstLag, clock.elapsed() - lastTimestamp * 1000);
            QElapsedTimer work; work.start(); decoder.feed(bytes); workNs += work.nsecsElapsed(); ++callbacks;
        });
        connect(&source, &DataSource::opened, this, [&] { clock.restart(); window.setPlaybackScrollEnabled(source.hasPlaybackTiming()); });
        QVERIFY(source.open(path, fastest ? 0 : 1, false));
        QEventLoop loop;
        connect(&source, &DataSource::closed, &loop, &QEventLoop::quit);
        if (!fastest) QTimer::singleShot(1000, &loop, [&] {
            view.costs.clear(); view.starts.clear(); worstLag = 0; workNs = 0; callbacks = 0;
        }); // 排除首次字体加载和尚未铺满窗口的阶段，测稳定播放。
        QTimer::singleShot(fastest ? 30000 : 6000, &loop, &QEventLoop::quit);
        loop.exec();
        if (fastest) QVERIFY(!source.isOpen()); // 完整解码录制，不能只测开头。
        source.close();
        std::vector<double> intervals;
        for (size_t i = 1; i < view.starts.size(); ++i) intervals.push_back(view.starts[i] - view.starts[i-1]);
        std::sort(intervals.begin(), intervals.end());
        std::sort(view.costs.begin(), view.costs.end());
        qInfo() << "实际录制 回放显示" << visible << "wall ms" << clock.elapsed()
            << "录制时间ms" << lastTimestamp * 1000 << "最大延迟ms" << worstLag
            << "帧数" << store.totalFrames() << "未识别字节" << decoder.stats().unknownBytes
            << "回调数" << callbacks << "解码累计ms" << workNs / 1e6
            << "绘图p50/p95" << (view.costs.empty() ? 0 : view.costs[view.costs.size()/2])
            << (view.costs.empty() ? 0 : view.costs[size_t((view.costs.size()-1)*.95)])
            << "帧间隔p95(ms)" << (intervals.empty() ? 0 : intervals[size_t((intervals.size()-1)*.95)]);
    }
}

void TestReference::liveWaveformTiming()
{
    if (!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 可测实时绘图与帧间隔");
    for (int channels : {1, 2}) for (bool background : {false, true}) {
        ChannelStore store(200000);
        qint64 total = 0;
        auto append = [&] {
            QList<QList<float>> frames;
            for (int i = 0; i < 5; ++i, ++total) {
                QList<float> row{float(std::sin(total * 0.006283185307))};
                if (channels == 2) row.append(float(std::cos(total * 0.006283185307)));
                frames.append(row);
            }
            store.appendFrames(frames);
        };
        while (total < 20000) append();
        TimeWindow window(&store);
        window.setSize(13754); window.setFrameIntervalUs(1000);
        TimedWaveform view(&store, &window);
        view.resize(1400, 800); view.setShowAllChannels(true);
        view.setManualYRange(-1.1, 1.1); view.setInfoVisible(false); view.show();
        QTimer source;
        source.setTimerType(Qt::PreciseTimer);
        connect(&source, &QTimer::timeout, &view, append);
        source.start(5);
        QTimer ambient;
        connect(&ambient, &QTimer::timeout, &view, qOverload<>(&QWidget::update));
        if (background) ambient.start(66);
        QEventLoop warmup;
        QTimer::singleShot(250, &warmup, &QEventLoop::quit);
        warmup.exec();
        view.starts.clear(); view.costs.clear();
        QEventLoop loop;
        QTimer::singleShot(2000, &loop, &QEventLoop::quit);
        loop.exec();
        source.stop(); ambient.stop();
        std::vector<double> intervals;
        for (size_t i = 2; i < view.starts.size(); ++i) intervals.push_back(view.starts[i] - view.starts[i - 1]);
        auto percentile = [](std::vector<double> values, double p) {
            std::sort(values.begin(), values.end());
            return values[size_t(p * (values.size() - 1))];
        };
        QVERIFY(!intervals.empty());
        qInfo() << "实时波形 DPR" << view.devicePixelRatioF() << "通道" << channels << "背景重绘" << background
                << "绘制ms p50/p95" << percentile(view.costs, .5) << percentile(view.costs, .95)
                << "间隔ms p50/p95/max" << percentile(intervals, .5) << percentile(intervals, .95) << percentile(intervals, 1.0)
                << "帧数" << view.starts.size() << "曲线准备" << view.tracePreparationCount()
                << "缓存块重画" << view.rasterPreparationCount();
    }
}

void TestReference::repairedRasterMatchesFullDrawing()
{
    ChannelStore store(50000);
    QList<QList<float>> frames;
    quint32 seed = 1;
    for (int i = 0; i < 40000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        frames.append(QList<float>{float(int(seed >> 16) - 32768) / 32768.0f * .15f});
    }
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(32000); window.setPaused(true); window.setScrollBack(2000);
    WaveformView view(&store, &window);
    view.resize(700, 230); view.setShowAllChannels(true); view.setManualYRange(-.2, .2); view.setInfoVisible(false); view.show();
    for (int step = 0; step < 6; ++step) {
        if (step == 4) store.appendFrames(frames.mid(0, 20000)); // 环形缓存覆盖最早采样。
        if (step == 5) view.setManualYRange(-.3, .3);
        window.setScrollBack(2000 - step * 9);
        if (step == 1) store.setSampleAtFrame(0, window.currentRange().firstFrameNumber + 16000, .19f);
        if (step == 2) for (int gap = 0; gap < 200; ++gap)
            store.setSampleAtFrame(0, window.currentRange().firstFrameNumber + 11000 + gap, std::numeric_limits<float>::quiet_NaN());
        const auto previousPoints = view.m_rasterPointPreparationCount;
        view.grab();
        const auto updatedPoints = view.m_rasterPointPreparationCount - previousPoints;
        QVERIFY(!view.m_rasterCache.empty());
        const double dpr = view.devicePixelRatioF();
        const int padding = int(std::ceil(dpr * .5)) + 1;
        QVERIFY(!view.m_rasterCache[0].empty());
        for (const auto &block : view.m_rasterCache[0]) {
            QImage full(QSize(32 + 2 * padding, block.image.height()), QImage::Format_ARGB32_Premultiplied);
            full.fill(Qt::transparent);
            QPainter painter(&full);
            painter.translate(0, -block.top);
            painter.setRenderHint(QPainter::Antialiasing);
            QPen pen(block.color, dpr); pen.setCapStyle(Qt::FlatCap);
            painter.setPen(pen); painter.drawLines(block.lines); painter.end();
            full = full.copy(padding, 0, 32, block.image.height());
            full.setDevicePixelRatio(dpr);
            QCOMPARE(block.image, full); // 与原先整块重画逐像素相同，包括抗锯齿、尖峰和 NaN 断线。
        }
        const auto cached = view.m_rasterCache[0];
        view.m_rasterCache.clear();
        const auto beforeFull = view.m_rasterPointPreparationCount;
        view.grab(); // 强制从全部采样生成新图块，独立核对复用结果，不能仅靠旧线段自证。
        if (step == 1) QVERIFY(updatedPoints * 4 < view.m_rasterPointPreparationCount - beforeFull);
        QCOMPARE(view.m_rasterCache[0].size(), cached.size());
        for (size_t i = 0; i < cached.size(); ++i) {
            QCOMPARE(cached[i].column, view.m_rasterCache[0][i].column);
            QCOMPARE(cached[i].image, view.m_rasterCache[0][i].image);
        }
    }
}

void TestReference::denseWindowTiming()
{
    if (!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 测完整窗口和 5000 帧/秒接收");
    class Root : public QWidget {
    public:
        BackgroundLog log{this};
        bool logs = false;
        void paintEvent(QPaintEvent *) override {
            QPainter painter(this);
            painter.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));
            if (logs) log.paint(painter, rect(), true, 25, true);
        }
    };
    for (bool logs : {false, true}) {
        ChannelStore store(200000);
        quint32 seed = 1;
        auto append = [&](int count) {
            QList<QList<float>> frames;
            for (int i = 0; i < count; ++i) {
                QList<float> row;
                for (int c = 0; c < 3; ++c) {
                    seed = seed * 1664525u + 1013904223u;
                    row.append(float(int(seed >> 16) - 32768) / 32768.0f * (c == 1 ? .15f : .1f));
                }
                frames.append(row);
            }
            store.appendFrames(frames);
        };
        append(130000);
        TimeWindow window(&store); window.setSize(102400); window.setFrameIntervalUs(200);
        Root root; root.resize(1938, 1280); root.logs = logs;
        TimedWaveform view(&store, &window, &root);
        view.setGeometry(20, 160, 1450, 320); view.setShowAllChannels(true); view.setInfoVisible(false);
        view.setManualYRange(-.2, .2);
        for (int i = 0; i < 400; ++i) root.log.append(QStringLiteral("←"), QString("[WARN] 温度偏高 72.4 °C · 测试数据 %1 秒").arg(i));
        root.log.setAnimated(logs);
        connect(&root.log, &BackgroundLog::changed, &root, [&] { if (logs) root.update(root.log.repaintRegion(root.rect(), true, true)); });
        connect(&root.log, &BackgroundLog::animationChanged, &root, [&] { if (logs) root.update(root.log.repaintRegion(root.rect(), true, true, true)); });
        root.show();
        if (qEnvironmentVariableIsSet("VELIX_DISPLAY_SYNC")) view.setDisplayFrameClock(DisplayFrameClock::forWidget(&view));
        else view.findChild<QTimer *>("waveformRefresh")->setInterval(6);
        QTimer source, logging;
        source.setTimerType(Qt::PreciseTimer);
        source.setInterval(5);
        QElapsedTimer elapsed; elapsed.start();
        qint64 sent = 0;
        double appendMax = 0;
        connect(&source, &QTimer::timeout, &view, [&] {
            const qint64 target = elapsed.nsecsElapsed() / 200000;
            QElapsedTimer cost; cost.start();
            append(int(target - sent)); sent = target;
            appendMax = qMax(appendMax, cost.nsecsElapsed()/1e6);
        });
        connect(&logging, &QTimer::timeout, &root, [&] { root.log.append(QStringLiteral("←"), QString("测试数据运行 %1 秒").arg(elapsed.elapsed()/1000)); });
        source.start(); if (logs) logging.start(1000);
        QEventLoop warmup; QTimer::singleShot(1800, &warmup, &QEventLoop::quit); warmup.exec();
        view.starts.clear(); view.costs.clear();
        QEventLoop measuring; QTimer::singleShot(2500, &measuring, &QEventLoop::quit); measuring.exec();
        source.stop(); logging.stop();
        std::vector<double> intervals;
        for (size_t i = 1; i < view.starts.size(); ++i) intervals.push_back(view.starts[i]-view.starts[i-1]);
        QVERIFY(!intervals.empty());
        auto percentile = [](std::vector<double> values, double fraction) {
            std::sort(values.begin(), values.end()); return values[size_t((values.size()-1)*fraction)];
        };
        qInfo() << "完整窗口 DPR" << view.devicePixelRatioF() << "背景日志" << logs << "提交帧数" << view.starts.size()
                << "实际接收帧/秒" << sent*1000.0/elapsed.elapsed()
                << "接收批次最大ms" << appendMax
                << "绘制ms p50/p95/max" << percentile(view.costs,.5) << percentile(view.costs,.95) << percentile(view.costs,1)
                << "间隔ms p50/p95/max" << percentile(intervals,.5) << percentile(intervals,.95) << percentile(intervals,1);
    }
}

void TestReference::gpuDenseWarmupLeavesRealFrameUnchanged()
{
    for (int dpr : {1, 2}) {
        WaveformGpuRenderer warmed, fresh;
        if (!warmed.initialize() || !fresh.initialize()) QSKIP(qPrintable(warmed.description()));
        const QSize size = QSize(360, 200) * dpr;
        const QRectF clip(8, 8, 344, 184);
        warmed.warmUp(size, dpr);
        const auto allocations = warmed.frameAllocationCount();
        QCOMPARE(allocations, quint64(1));
        warmed.warmUp(size, dpr); // 同尺寸重复请求不再重画预热数据。
        QCOMPARE(warmed.frameAllocationCount(), allocations);
        QVector<WaveformGpuRenderer::Stroke> strokes;
        for (int c = 0; c < 3; ++c) {
            WaveformGpuRenderer::Stroke stroke;
            stroke.color = c == 0 ? QColor(Qt::red) : c == 1 ? QColor(Qt::green) : QColor(Qt::blue);
            if (c == 2) stroke.color.setAlphaF(.7);
            for (int i = 0; i < 4000; ++i) {
                const double x = i * 360.0 / 4000;
                const double y = 100 + 80 * std::sin(i * .03 + c);
                stroke.lines.append(QLineF(x, y, x + .09, c == 1 ? 200 - y : y + 1));
            }
            strokes.append(std::move(stroke));
        }
        const auto actual = warmed.render(size, dpr, clip, strokes);
        const auto expected = fresh.render(size, dpr, clip, strokes);
        QVERIFY(!actual.isNull());
        QCOMPARE(actual, expected); // 预热没有污染真实首帧的像素、裁切或透明混合。
        QCOMPARE(warmed.frameAllocationCount(), allocations);
        const auto blank = warmed.render(size, dpr, clip, {});
        for (int y = 0; y < blank.height(); ++y)
            for (int x = 0; x < blank.width(); ++x) QCOMPARE(blank.pixelColor(x, y).alpha(), 0);
    }
}

void TestReference::gpuCurvesClearClipScaleAndRestoreContext()
{
    WaveformGpuRenderer renderer;
    QVERIFY(renderer.render(QSize(),1,QRectF(),{}).isNull());
    if (!renderer.initialize()) QSKIP(qPrintable(renderer.description()));
#if defined(VELIX_HAS_OPENGL)
    QOpenGLContext other;
    QVERIFY(other.create());
    QOffscreenSurface surface; surface.setFormat(other.format()); surface.create();
    QVERIFY(other.makeCurrent(&surface));
    const auto clear = qScopeGuard([&] { other.doneCurrent(); });
#endif
    renderer.warmUp();
    for (int dpr : {1,2}) {
        const QSize physical=QSize(100,80)*dpr;
        const QRectF clip(8,8,84,64);
        const auto image=renderer.render(physical,dpr,clip,{{Qt::green,{QLineF(10,24,90,24)}},
            {Qt::red,{QLineF(20.25,35.25,70.25,65.25)}}});
        QVERIFY(!image.isNull());
#if defined(VELIX_HAS_OPENGL)
        QCOMPARE(QOpenGLContext::currentContext(),&other);
#endif
        QCOMPARE(image.size(),physical);
        QCOMPARE(image.devicePixelRatio(),double(dpr));
        QVERIFY(image.pixelColor(50*dpr,24*dpr).green()>200); // y 方向与 QWidget 一致。
        if (dpr==2) QVERIFY(image.pixelColor(50*dpr,24*dpr).alpha()>240); // 线宽仍为一个逻辑像素。
        QCOMPARE(image.pixelColor(50*dpr,4*dpr).alpha(),0);
        bool antialiased=false;
        for (int y=32*dpr;y<70*dpr;++y) for(int x=15*dpr;x<80*dpr;++x) {
            const auto color=image.pixelColor(x,y);
            if(color.red()>100 && color.alpha()>0 && color.alpha()<255) antialiased=true;
        }
        QVERIFY(antialiased);
        const auto next=renderer.render(physical,dpr,clip,{{Qt::blue,{QLineF(10,48,90,48)}}});
        QCOMPARE(next.pixelColor(50*dpr,24*dpr).alpha(),0); // 不残留前一帧。
        QVERIFY(next.pixelColor(50*dpr,48*dpr).blue()>200);
        renderer.releaseFrame();
#if defined(VELIX_HAS_OPENGL)
        QCOMPARE(QOpenGLContext::currentContext(),&other);
#endif
        const auto renewed=renderer.render(physical,dpr,clip,{{Qt::blue,{QLineF(10,48,90,48)}}});
        QVERIFY(renewed.pixelColor(50*dpr,48*dpr).blue()>200);
        const auto overlap=renderer.render(physical,dpr,clip,{{Qt::green,{QLineF(10,24,90,24)}},
            {Qt::red,{QLineF(50,10,50,60)}}});
        QVERIFY(overlap.pixelColor(50*dpr,24*dpr).red()>150);
        QVERIFY(overlap.pixelColor(50*dpr,24*dpr).green()<110);
        QVERIFY(renderer.render(physical,dpr,clip,{{Qt::blue,{QLineF(0,0,1e20,1e20)}}}).isNull());
    }
}

void TestReference::gpuZoomKeepsOriginalSamplesAndVectorExport()
{
    WaveformGpuRenderer probe;
    if(!probe.initialize()) QSKIP(qPrintable(probe.description()));
    ChannelStore store(20000);
    QList<QList<float>> frames;
    for(int i=0;i<12000;++i) frames.append(QList<float>{float(std::sin(i*.01))});
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(8000); window.setPaused(true);
    WaveformView view(&store,&window); view.resize(700,300); view.setShowAllChannels(true);
    view.setManualYRange(-1.2,1.2); view.show(); view.grab();
    window.setSize(7000); view.grab(); // 「显示多少」下拉框直接切时间范围也走精确硬件绘制。
    QVERIFY(!view.m_rasterCache[0].empty()); // 直接切范围后已回到原来的滚动缓存。
    window.zoomBy(.7,.37);
    QTRY_VERIFY_WITH_TIMEOUT(view.m_gpuActive,2000);
    QCOMPARE(store.totalFrames(),qint64(12000));
    QCOMPARE(store.channel(0).samples.at(4321),frames[4321][0]);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isZooming() && !view.m_gpuActive,3000);
    QVERIFY(!view.m_rasterCache[0].empty());
    const auto prepared=view.rasterPreparationCount();
    view.grab(); view.grab();
    QCOMPARE(view.rasterPreparationCount(),prepared);
    verifyGpuCache(view,store,probe);
    const auto vector=PlotExport::capture(&view,true);
    QVERIFY(!vector.picture.isNull());
    view.hide();
    QVERIFY(!view.m_gpuActive);
}

void TestReference::verifyGpuCache(WaveformView &view, ChannelStore &store, WaveformGpuRenderer &probe)
{
    // 与相同原始采样独立重画的硬件曲线层比较，核对交回 CPU 缓存时的坐标和边缘。
    const auto range=view.m_window->currentRange();
    QVERIFY(range.count > 1);
    QVERIFY(!view.m_traceCache.empty());
    const auto plot=view.plotRect();
    const double dpr=view.devicePixelRatioF(), scale=plot.width()/double(range.count-1);
    const double origin=std::round((plot.left()-(range.firstFrameNumber-range.fraction)*scale)*dpr)/dpr;
    QVector<QLineF> lines;
    QPointF previous; bool down=false;
    for(const auto &point:view.m_traceCache[0].trace.envelope) {
        if(!std::isfinite(point.value)) { down=false; continue; }
        const QPointF value(origin+double(view.m_traceCache[0].firstFrame+point.offset)*scale,
            plot.bottom()-(point.value-view.yMin())*plot.height()/(view.yMax()-view.yMin()));
        if(down) lines.append(QLineF(previous,value));
        previous=value; down=true;
    }
    const auto source=probe.render(view.size()*dpr,dpr,QRectF(view.rect()),{{store.channel(0).color,lines}});
    QVERIFY(!source.isNull());
    QImage expected(view.size()*dpr,QImage::Format_ARGB32_Premultiplied); expected.setDevicePixelRatio(dpr); expected.fill(Qt::transparent);
    QImage actual=expected.copy();
    { QPainter painter(&expected); painter.setClipRect(plot); painter.drawImage(QPointF(0,0),source); }
    {
        QPainter painter(&actual); painter.setClipRect(plot);
        const int padding=int(std::ceil(dpr*.5))+1;
        for(const auto &block:view.m_rasterCache[0])
            painter.drawImage(QPointF((std::round(origin*dpr)+double(block.column*32))/dpr,
                plot.top()+(block.top-padding)/dpr),block.image);
    }
    QCOMPARE(actual,expected);
}

void TestReference::gpuVerticalZoomAndPanReturnToCache()
{
    WaveformGpuRenderer probe;
    if (!probe.initialize()) QSKIP(qPrintable(probe.description()));
    const bool oldSmoothing=Smoothing::axis();
    const auto restore=qScopeGuard([oldSmoothing] { Smoothing::setAxis(oldSmoothing); });
    Smoothing::setAxis(true);
    ChannelStore store(20000);
    QList<QList<float>> frames;
    for (int i=0;i<12000;++i) frames.append(QList<float>{float(std::sin(i*.01))});
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(8000); window.setPaused(true);
    WaveformView view(&store,&window); view.resize(700,300); view.setShowAllChannels(true);
    view.setManualYRange(-1.2,1.2); view.show(); view.grab();
    const auto range=window.currentRange();
    const double ratio=.37, py=view.plotRect().top()+view.plotRect().height()*ratio;
    const double anchor=view.m_yMax-ratio*(view.m_yMax-view.m_yMin);
    view.zoomY(.7,py);
    QTRY_VERIFY_WITH_TIMEOUT(view.m_gpuActive,2000);
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_yZoom.isActive() && !view.m_gpuActive,3000);
    QCOMPARE(window.currentRange().firstFrameNumber,range.firstFrameNumber);
    QCOMPARE(window.currentRange().count,range.count);
    QVERIFY(std::abs(view.m_yMax-ratio*(view.m_yMax-view.m_yMin)-anchor)<1e-8);
    QVERIFY(!view.m_rasterCache[0].empty());
    const auto prepared=view.rasterPreparationCount();
    view.grab(); view.grab();
    QCOMPARE(view.rasterPreparationCount(),prepared);
    verifyGpuCache(view,store,probe);
    QCOMPARE(store.totalFrames(),qint64(12000));
    QCOMPARE(store.channel(0).samples.at(4321),frames[4321][0]);

    // 纵轴拖动期间保持硬件绘制，松开时即使暂停、没有新数据也应交回缓存。
    view.m_dragAxis=WaveformView::DragAxis::Vertical;
    view.setManualYRange(view.m_yMin+.2,view.m_yMax+.2); view.grab();
    QVERIFY(view.m_gpuActive);
    QMouseEvent release(QEvent::MouseButtonRelease,view.plotRect().center(),view.mapToGlobal(view.plotRect().center()),
                        Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
    QCoreApplication::sendEvent(&view,&release);
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_gpuActive,2000);
    verifyGpuCache(view,store,probe);

    // 关闭平滑时的单步纵轴缩放仍要加速并精确预热缓存。
    Smoothing::setAxis(false);
    view.zoomY(1.3,py); view.grab();
    QVERIFY(!view.m_gpuActive);
    verifyGpuCache(view,store,probe);
}

void TestReference::performanceSourceSettings()
{
    SimulatedPanel panel;
    const auto oldSettings = panel.saveSettings();
    QVERIFY(!oldSettings.value("performance").toBool());
    panel.loadSettings({{"performance", true}, {"performanceRate", 12000}, {"performanceChannels", 32},
                        {"array", true}, {"image", true}, {"frequencyResponse", true}});
    SimulatedPanel restored;
    restored.loadSettings(panel.saveSettings());
    QCOMPARE(restored.saveSettings(), panel.saveSettings());
    QVERIFY(restored.open(nullptr));
    auto *source = qobject_cast<SimulatedSource *>(restored.source());
    QVERIFY(source);
    QCOMPARE(source->frameRate(), 12000);
    QVERIFY(source->description().contains(QStringLiteral("32")));
    source->close();
    if (qEnvironmentVariableIsSet("VELIX_CAPTURE_PERFORMANCE_PANEL")) {
        Theme::apply(*qApp);
        panel.resize(700, panel.sizeHint().height()); panel.show(); QTest::qWait(50);
        QVERIFY(panel.grab().save(qEnvironmentVariable("VELIX_CAPTURE_PERFORMANCE_PANEL")));
    }
    restored.loadSettings({});
    QVERIFY(restored.open(nullptr));
    QCOMPARE(source->frameRate(), 1000);
    source->close();
}

void TestReference::gpuPreparedBeforeDataAndRetainedWhileVisible()
{
    WaveformGpuRenderer probe;
    if (!probe.initialize()) QSKIP(qPrintable(probe.description()));
    ChannelStore store(20000);
    TimeWindow window(&store); window.setSize(8000);
    WaveformView view(&store, &window); view.resize(700, 300); view.setShowAllChannels(true);
    view.setManualYRange(-1.2, 1.2); view.show();
    // 尚未连接、尚未收数据时，就应按实际尺寸预热，不把分配成本留给第一次突变。
    QTRY_VERIFY_WITH_TIMEOUT(view.m_gpuRenderer->frameAllocationCount() > 0, 2000);
    const auto prepared = view.m_gpuRenderer->frameAllocationCount();
    QList<QList<float>> frames;
    for (int i = 0; i < 12000; ++i) frames.append(QList<float>{float(std::sin(i * .01))});
    store.appendFrames(frames); window.setPaused(true); view.grab(); view.setManualYRange(-10, 10);
    view.requestVisualFrame(); QTest::qWait(80);
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), prepared);
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_gpuActive, 3000);
    QTest::qWait(1700); // 超过旧的 1.5 秒空闲释放期限，再突变仍不能重新分配。
    view.setManualYRange(-10000, 10000); view.requestVisualFrame(); QTest::qWait(80);
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), prepared);
    verifyGpuCache(view, store, probe);
    view.hide();
    view.show();
    QTRY_COMPARE_WITH_TIMEOUT(view.m_gpuRenderer->frameAllocationCount(), prepared + 1, 2000);
    view.setManualYRange(-100, 100); view.requestVisualFrame(); QTest::qWait(80);
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), prepared + 1);
    verifyGpuCache(view, store, probe);
    view.resize(780, 340);
    QTRY_COMPARE_WITH_TIMEOUT(view.m_gpuRenderer->frameAllocationCount(), prepared + 2, 2000);
    view.setManualYRange(-2, 2); view.requestVisualFrame(); QTest::qWait(80);
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), prepared + 2);
    verifyGpuCache(view, store, probe);
}

void TestReference::gpuBurstRangesReuseBuffers()
{
    WaveformGpuRenderer probe;
    if (!probe.initialize()) QSKIP(qPrintable(probe.description()));
    const bool previousSmoothing = Smoothing::axis();
    const auto restore = qScopeGuard([previousSmoothing] { Smoothing::setAxis(previousSmoothing); });
    Smoothing::setAxis(false); // 目标已到位仍应合并连续的小量程变化。
    ChannelStore store(20000);
    QList<QList<float>> frames;
    for (int i = 0; i < 12000; ++i) frames.append(QList<float>{float(std::sin(i * .01))});
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(8000);
    WaveformView view(&store, &window); view.resize(700, 300); view.setShowAllChannels(true); view.show();
    QTest::qWait(80);
    for (int i = 0; i < 3; ++i) {
        store.appendFrames({{float(1000 + i * 1000)}});
        view.requestVisualFrame();
        QTRY_VERIFY_WITH_TIMEOUT(view.m_yMax > 1000 + i * 1000, 2000);
        QVERIFY(view.m_gpuActive);
        QVERIFY(view.m_rasterCache[0].empty());
    }
    const auto allocations = view.m_gpuRenderer->frameAllocationCount();
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_gpuActive, 3000);
    QVERIFY(!view.m_rasterCache[0].empty());
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), allocations);
    // 交回缓存后立即再来大阶跃，不能重新分配同尺寸 MSAA / 读回缓冲。
    store.appendFrames({{10000.f}}); view.requestVisualFrame();
    QTRY_VERIFY_WITH_TIMEOUT(view.m_yMax > 10000, 2000);
    QCOMPARE(view.m_gpuRenderer->frameAllocationCount(), allocations);
    QTRY_VERIFY_WITH_TIMEOUT(!view.m_gpuActive, 3000);
    verifyGpuCache(view, store, probe);
    QCOMPARE(store.channel(0).samples.at(12003), 10000.f);
    view.hide();
}

void TestReference::zoomWaveformTiming()
{
    if(!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 测时间轴缩放");
    ChannelStore store(200000);
    QList<QList<float>> frames;
    quint32 seed=1;
    for(int i=0;i<130000;++i) {
        QList<float> row;
        for(int c=0;c<3;++c) { seed=seed*1664525u+1013904223u; row.append(float(int(seed>>16)-32768)/32768.f); }
        frames.append(row);
    }
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(102400); window.setPaused(true); window.setScrollBack(1000);
    TimedWaveform view(&store,&window); view.resize(1450,320); view.setShowAllChannels(true);
    view.setManualYRange(-1.2,1.2); view.setInfoVisible(false); view.show();
    QEventLoop warmup; QTimer::singleShot(400,&warmup,&QEventLoop::quit); warmup.exec();
    view.starts.clear(); view.costs.clear();
    window.zoomBy(.5,.5);
    QEventLoop loop; QTimer::singleShot(1500,&loop,&QEventLoop::quit); loop.exec();
    auto values=view.costs; std::sort(values.begin(),values.end()); QVERIFY(!values.empty());
    qInfo()<<"时间轴缩放 DPR"<<view.devicePixelRatioF()<<"GPU"<<view.m_gpuActive<<"绘制ms p50/p95/max"<<values[values.size()/2]
        <<values[size_t((values.size()-1)*.95)]<<values.back()<<"帧数"<<values.size()<<"最终点数"<<window.size();
}

void TestReference::denseThreeChannelTiming()
{
    if (!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 测 102400 点三通道密集噪声");
    for (bool automatic : {false, true}) {
        ChannelStore store(200000);
        quint32 seed = 1;
        auto append = [&](int count) {
            QList<QList<float>> frames;
            for (int i = 0; i < count; ++i) {
                QList<float> row;
                for (int c = 0; c < 3; ++c) {
                    seed = seed * 1664525u + 1013904223u;
                    row.append(float(int(seed >> 16) - 32768) / 32768.0f * (c == 1 ? .15f : .1f));
                }
                frames.append(row);
            }
            store.appendFrames(frames);
        };
        append(130000);
        TimeWindow window(&store); window.setSize(102400); window.setFrameIntervalUs(200);
        TimedWaveform view(&store, &window);
        view.resize(1450, 320); view.setShowAllChannels(true); view.setInfoVisible(false);
        if (!automatic) view.setManualYRange(-.2, .2);
        view.show();
        QEventLoop warmup; QTimer::singleShot(100, &warmup, &QEventLoop::quit); warmup.exec();
        view.starts.clear(); view.costs.clear();
        const auto builds = view.rasterPreparationCount();
        for (int i = 0; i < 120; ++i) { append(32); view.repaint(); }
        auto values = view.costs; std::sort(values.begin(), values.end());
        QVERIFY(!values.empty());
        qInfo() << "102400点三通道 DPR" << view.devicePixelRatioF() << "自动纵轴" << automatic
                << "绘图ms p50/p95" << values[values.size()/2] << values[size_t(values.size()*.95)]
                << "重画缓存块" << view.rasterPreparationCount()-builds;
    }
}

void TestReference::denseWaveformAntiAliased()
{
    ChannelStore store(20000);
    QList<QList<float>> samples;
    for (int i = 0; i < 13770; ++i) {
        const double phase = 2 * 3.141592653589793 * i / 1000;
        samples.append(QList<float>{float(std::sin(phase)), float(std::cos(phase))});
    }
    store.appendFrames(samples);
    TimeWindow window(&store);
    window.setSize(samples.size()); window.setFrameIntervalUs(1000); window.setPaused(true);
    WaveformView view(&store, &window);
    view.setShowAllChannels(true); view.setManualYRange(-1.1, 1.1); view.setInfoVisible(false);
    view.resize(1200, 600); view.show();
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    QElapsedTimer timer; timer.start();
    QImage rendered;
    for (int i = 0; i < 12; ++i) rendered = view.grab().toImage();
    qInfo() << "稠密双通道绘制 DPR" << view.devicePixelRatioF() << "平均耗时(ms)" << timer.elapsed() / 12.0;
    const double dpr = rendered.devicePixelRatio();
    for (int channel = 0; channel < 2; ++channel) {
        const QColor stroke = store.channel(channel).color;
        int covered = 0, blended = 0;
        for (int y = int(50 * dpr); y < rendered.height() - int(60 * dpr); ++y) {
            for (int x = int(20 * dpr); x < rendered.width() - int(20 * dpr); ++x) {
                const auto pixel = rendered.pixelColor(x, y);
                const bool onCurve = channel == 0
                    ? pixel.blue() > pixel.green() + 20 && pixel.green() > pixel.red() + 20
                    : pixel.red() > pixel.green() + 20 && pixel.green() > pixel.blue() + 20;
                if (onCurve) {
                    ++covered;
                    if (pixel.rgb() != stroke.rgb()) ++blended;
                }
            }
        }
        QVERIFY2(covered > 100, channel == 0 ? "正弦曲线缺失" : "余弦曲线缺失");
        QVERIFY2(blended > 100, channel == 0 ? "正弦缺少抗锯齿边缘" : "余弦缺少抗锯齿边缘");
    }
    QCOMPARE(store.totalFrames(), qint64(13770));
    QCOMPARE(store.channel(0).samples.at(100), samples[100][0]);
}

void TestReference::integralMeasurementUnitsAndCache()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    ChannelStore store(1000), missing(1000);
    store.appendFrames({{2.0f}, {2.0f}, {2.0f}, {2.0f}});
    missing.appendFrames({{nan}, {nan}, {nan}, {nan}});
    store.applyMeta({{QStringLiteral("电压"), QStringLiteral("V")}});
    missing.applyMeta({{QStringLiteral("电压"), QStringLiteral("V")}});
    TimeWindow window(&store), noData(&missing);
    window.setFrameIntervalUs(1000); noData.setFrameIntervalUs(1000);
    window.setPaused(true); noData.setPaused(true);
    WaveformView view(&store, &window), none(&missing, &noData);
    for (auto *v : {&view, &none}) {
        v->resize(1400, 400); v->setShowAllChannels(true); v->setMeasureShown(true);
        v->setManualYRange(-3, 3); v->show();
    }
    measurementInk(view, false); // 先缓存不含扩展项的基础测量。
    for (auto *v : {&view, &none}) v->setMeasurementFields({"integral"});
    const auto first = measurementInk(view, false);
    const auto absent = measurementInk(none, false);
    QVERIFY(first != absent); // 切换项目后必须重新计算扩展结果，不能还显示“—”。
    window.setFrameIntervalUs(2000);
    QVERIFY(measurementInk(view, false) != first); // 相同采样，Δt 加倍则积分值加倍。
    view.setManualYRange(-0.5, 0.5); none.setManualYRange(-0.5, 0.5);
    const auto empty = measurementInk(none, false);
    QTRY_COMPARE_WITH_TIMEOUT(measurementInk(view, false), empty, 1000);
}

void TestReference::floatingMeasurementPanels()
{
    ChannelStore store(1000);
    QList<QList<float>> samples;
    for (int i = 0; i < 1000; ++i) samples.append(QList<float>{float(std::sin(i * 0.02))});
    store.appendFrames(samples);
    store.applyMeta({{QStringLiteral("正弦"), QStringLiteral("V")}});
    TimeWindow window(&store);
    window.setFrameIntervalUs(1000);
    window.setCursorsShown(true);
    FrameRateMeter meter(&store);
    MenuWaveformTile tile("panels", &store, &window, &meter);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", true}, {"measure", true},
                   {"measureFields", QJsonArray{"max", "rms", "integral"}}, {"yAuto", false}, {"yMin", -2}, {"yMax", 2}}}});
    tile.resize(1200, 700); tile.show();
    auto *view = tile.view();
    view->grab();
    const auto before = window.currentRange();
    const auto a = window.cursorFrame(TimeWindow::CursorA), b = window.cursorFrame(TimeWindow::CursorB);
    auto drag = [&](const QRectF &rect, const QPointF &target) {
        const QPoint offset(60, 10);
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, rect.topLeft().toPoint() + offset);
        const QPointF pos = target + QPointF(offset);
        QMouseEvent move(QEvent::MouseMove, pos, QPointF(view->mapToGlobal(pos.toPoint())),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view, &move);
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, pos.toPoint());
        view->grab();
    };
    const double cursorHeight = view->cursorPanelRect().height();
    drag(view->cursorPanelRect(), QPointF(12, 180));
    QCOMPARE(view->measurementPanelSettings().value("cursor").toObject().value("x").toDouble(), 0.0);
    drag(view->measurementPanelRect(), QPointF(12, view->height() - 24 - 12 - view->measurementPanelRect().height()));
    const auto measure = view->measurementPanelSettings().value("measure").toObject();
    QCOMPARE(measure.value("x").toDouble(), 0.0);
    QCOMPARE(measure.value("y").toDouble(), 1.0);
    QCOMPARE(window.currentRange().firstFrameNumber, before.firstFrameNumber);
    QCOMPARE(window.currentRange().fraction, before.fraction);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorA), a);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorB), b);
    QCOMPARE(view->yMin(), -2.0);
    QCOMPARE(view->yMax(), 2.0);
    QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, view->cursorPanelRect().topLeft().toPoint() + QPoint(12, 10));
    view->grab();
    QVERIFY(view->measurementPanelSettings().value("cursor").toObject().value("collapsed").toBool());
    QVERIFY(view->cursorPanelRect().height() < cursorHeight / 2);
    QVERIFY(window.cursorsShown()); // 折叠读数框不关闭游标。
    QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, view->measurementPanelRect().topLeft().toPoint() + QPoint(12, 10));
    view->grab();
    QVERIFY(view->measurementPanelSettings().value("measure").toObject().value("collapsed").toBool());
    const auto saved = tile.toJson();
    MenuWaveformTile restored("restored", &store, &window, &meter);
    restored.loadJson(saved); restored.resize(900, 500); restored.show(); restored.view()->grab();
    QCOMPARE(restored.view()->measurementPanelSettings(), view->measurementPanelSettings());
    QVERIFY(QRectF(restored.view()->rect()).contains(restored.view()->cursorPanelRect()));
    QVERIFY(QRectF(restored.view()->rect()).contains(restored.view()->measurementPanelRect()));
    QMenu menu;
    restored.fillContextMenu(&menu);
    for (auto *action : menu.actions())
        if (action->text() == QStringLiteral("重置测量框位置")) action->trigger();
    const auto reset = restored.view()->measurementPanelSettings();
    QCOMPARE(reset.value("cursor").toObject().value("x").toDouble(), 1.0);
    QVERIFY(!reset.value("cursor").toObject().value("collapsed").toBool());
    QVERIFY(!reset.value("measure").toObject().value("collapsed").toBool());
    restored.view()->setMeasurementFields(WaveformView::measurementFieldKeys());
    restored.resize(650, 500); restored.view()->grab();
    QVERIFY(restored.view()->measurementPanelRect().height() > 60); // 多项目窄控件换组，不静默丢弃选中项。
}

void TestReference::measurementFieldsPersist()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    MenuWaveformTile tile("fields", &store, &window, &meter);
    QMenu menu;
    tile.fillContextMenu(&menu);
    auto *choices = menu.findChild<QMenu *>("measurementMenu");
    QVERIFY(choices);
    QCOMPARE(choices->actions().size(), 11);
    for (auto *action : choices->actions())
        action->setChecked(action->data().toString() == "max" || action->data().toString() == "rms");
    QCOMPARE(tile.view()->measurementFields(), (QStringList{"max", "rms"}));
    QVERIFY(tile.view()->measureShown());
    WaveformTile restored("restored", &store, &window, &meter);
    restored.loadJson(tile.toJson());
    QCOMPARE(restored.view()->measurementFields(), tile.view()->measurementFields());
    QVERIFY(restored.view()->measureShown());
    WaveformTile legacy("legacy", &store, &window, &meter);
    legacy.loadJson(QJsonObject{{"settings", QJsonObject{{"measure", true}}}});
    QCOMPARE(legacy.view()->measurementFields(), WaveformView::defaultMeasurementFields());
    for (auto *action : choices->actions()) action->setChecked(false);
    QVERIFY(!tile.view()->measureShown());
    QVERIFY(tile.view()->measurementFields().isEmpty());
    for (auto *action : menu.actions())
        if (action->text() == QStringLiteral("自动测量")) action->setChecked(true);
    QVERIFY(tile.view()->measureShown());
    QCOMPARE(tile.view()->measurementFields(), WaveformView::defaultMeasurementFields());
}

void TestReference::measurementExportIsCompleteSnapshot()
{
    ChannelStore store(1000);
    store.appendFrames({{2.0f}, {4.0f}, {std::numeric_limits<float>::quiet_NaN()}});
    store.applyMeta({{QStringLiteral("电压,\"<A>\""), QStringLiteral("V")}});
    TimeWindow window(&store); window.setSize(3); window.setPaused(true); window.setFrameIntervalUs(1000);
    WaveformView view(&store, &window);
    view.resize(900, 500); view.setShowAllChannels(true); view.setMeasureShown(true);
    view.setMeasurementFields({"mean", "rms", "integral"}); view.setManualYRange(0, 3); view.show(); view.grab();
    auto report = view.measurementReport();
    auto channel = report.value("channels").toArray().first().toObject();
    QCOMPARE(channel.value("validSamples").toInt(), 1);
    QCOMPARE(channel.value("values").toObject().value("rms").toDouble(), 2.0);
    QVERIFY(channel.value("values").toObject().value("integral").isNull());
    QCOMPARE(channel.value("units").toObject().value("integral").toString(), QStringLiteral("V·s"));
    view.setManualYRange(0, 5); QTest::qWait(220); view.grab();
    report = view.measurementReport();
    channel = report.value("channels").toArray().first().toObject();
    QCOMPARE(channel.value("values").toObject().value("integral").toDouble(), 0.003);
    const auto csv = PlotExport::measurementCsv(report);
    QVERIFY(csv.contains("0.003"));
    QVERIFY(PlotExport::measurementHtml(report).contains("&lt;A&gt;"));
    window.setFrameIntervalUs(2000);
    QCOMPARE(view.measurementReport().value("channels").toArray().first().toObject().value("values").toObject().value("integral").toDouble(), 0.006);
    QCOMPARE(report.value("channels").toArray().first().toObject().value("values").toObject().value("integral").toDouble(), 0.003);
    view.setMeasureShown(false); QVERIFY(view.measurementReport().isEmpty());
}

void TestReference::measurementsUseVisibleSamples()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    QList<QList<float>> original, visible, empty;
    for (int i = 0; i < 1000; ++i) {
        const float value = float(10 * std::sin(2 * 3.141592653589793 * i / 100));
        original.append(QList<float>{value});
        visible.append(QList<float>{std::abs(value) <= 2 ? value : nan});
        empty.append(QList<float>{nan});
    }
    ChannelStore actualStore(1000), expectedStore(1000), emptyStore(1000);
    actualStore.appendFrames(original); expectedStore.appendFrames(visible); emptyStore.appendFrames(empty);
    TimeWindow actualWindow(&actualStore), expectedWindow(&expectedStore), emptyWindow(&emptyStore);
    for (auto *window : {&actualWindow, &expectedWindow, &emptyWindow}) {
        window->setFrameIntervalUs(1000); window->setPaused(true);
    }
    WaveformView actual(&actualStore, &actualWindow), expected(&expectedStore, &expectedWindow), none(&emptyStore, &emptyWindow);
    for (auto *view : {&actual, &expected, &none}) {
        view->setShowAllChannels(true); view->setMeasureShown(true); view->resize(1400, 400);
        view->setManualYRange(-2, 2); view->show();
    }
    actual.setManualYRange(-20, 20);
    measurementInk(actual, false); // 先测完整信号；随后只变纵轴，横轴保持不变。
    actual.setManualYRange(-2, 2);
    const auto expectedInk = measurementInk(expected, false);
    QVERIFY(inkCount(expectedInk) > 20);
    QTRY_COMPARE_WITH_TIMEOUT(measurementInk(actual, false), expectedInk, 1000);
    actual.setManualYRange(20, 30);
    none.setManualYRange(20, 30);
    const auto emptyInk = measurementInk(none, false);
    QVERIFY(emptyInk != expectedInk);
    QTRY_COMPARE_WITH_TIMEOUT(measurementInk(actual, false), emptyInk, 1000); // 没有可见采样时显示“—”。
}

void TestReference::measurementColumnsStayStable()
{
    ChannelStore store(1000);
    store.appendFrames({{-1.0f}, {1.0f}, {0.0f}});
    TimeWindow window(&store);
    WaveformView view(&store, &window);
    view.setShowAllChannels(true); view.setMeasureShown(true); view.setManualYRange(-1e6, 1e6);
    view.resize(1400, 400); view.show();
    const auto firstHeader = measurementInk(view, true);
    const auto firstValues = measurementInk(view, false);
    QVERIFY(inkCount(firstHeader) > 20);
    store.appendFrames({{-123456.0f}, {234567.0f}, {0.0f}});
    QTRY_VERIFY_WITH_TIMEOUT(measurementInk(view, false) != firstValues, 1000);
    QCOMPARE(measurementInk(view, true), firstHeader); // 数值跨量级后表头和列位置均不移动。
}

void TestReference::triggerHandleAvoidsCloseButton()
{
    ChannelStore store(1000);
    store.appendFrames({{-0.5f}, {0.5f}});
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    WaveformTile tile("trigger", &store, &window, &meter);
    auto *view = tile.view();
    view->setShowAllChannels(true);
    view->setManualYRange(-1, 1);
    auto *close = tile.findChild<QToolButton *>("closeButton");
    QVERIFY(close);
    QSignalSpy closed(&tile, &Tile::closeRequested);
    TimeWindow::Trigger trigger;
    trigger.enabled = true; trigger.channel = 0; trigger.level = 1;
    window.setTrigger(trigger);
    for (const auto &size : {QSize(24, 24), QSize(52, 36)}) {
        close->setFixedSize(size);
        tile.resize(800 + size.width(), 400);
        tile.show();
        QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(tile.mapToGlobal(QPoint(2, 2))));
        QCoreApplication::sendEvent(&tile, &enter);
        window.setTriggerLevel(1);
        view->grab();
        QVERIFY(close->isVisible());
        const QPoint closeCorner = view->mapFromGlobal(close->mapToGlobal(QPoint()));
        const QPoint handle(closeCorner.x() - 13, 9);
        QCOMPARE(tile.childAt(view->mapTo(&tile, handle)), view);
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, handle);
        const QPointF middle(handle.x(), (view->height() - PlotStyle::kMarginBottom - 1) / 2.0);
        QMouseEvent move(QEvent::MouseMove, middle, QPointF(view->mapToGlobal(middle.toPoint())),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view, &move);
        QVERIFY(std::abs(window.trigger().level) < 0.02); // 上沿的 T 能抓住并拖回中央。
        QCOMPARE(view->yMin(), -1.0);
        QCOMPARE(view->yMax(), 1.0);
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, middle.toPoint());
        QCOMPARE(closed.count(), 0);
    }
    QTest::mouseClick(close, Qt::LeftButton);
    QCOMPARE(closed.count(), 1); // 关闭按钮仍能独立使用。
}

void TestReference::triggerDragStaysInsideAxis()
{
    ChannelStore store(1000);
    store.appendFrames({{-0.5f}, {0.5f}});
    TimeWindow window(&store);
    WaveformView view(&store, &window);
    view.setShowAllChannels(true);
    view.setManualYRange(-1, 1);
    TimeWindow::Trigger trigger;
    trigger.enabled = true; trigger.channel = 0;
    window.setTrigger(trigger);
    for (int height : {120, 400}) {
        view.resize(800, height);
        view.show();
        window.setTriggerLevel(0);
        view.grab(); // 绘制电平标记，建立真实的命中区域。
        const QRectF plot = QRectF(view.rect()).adjusted(PlotStyle::kMarginLeft, PlotStyle::kMarginTop,
                                                        -PlotStyle::kMarginRight, -PlotStyle::kMarginBottom);
        const int x = int(plot.right() - 13);
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(x, int(plot.center().y())));
        auto move = [&](int y) {
            const QPointF local(x, y);
            QMouseEvent event(QEvent::MouseMove, local, QPointF(view.mapToGlobal(local.toPoint())),
                              Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &event);
        };
        move(-100);
        const double upper = window.trigger().level;
        QVERIFY(upper < view.yMax()); // 标记与线都应在上边界内，不能只把 T 挤回来。
        QVERIFY(upper > 0);
        move(-300);
        QCOMPARE(window.trigger().level, upper); // 拖出窗口后继续移动也不越界。
        move(height + 100);
        QVERIFY(window.trigger().level > view.yMin());
        QVERIFY(window.trigger().level < 0);
        QCOMPARE(view.yMin(), -1.0);
        QCOMPARE(view.yMax(), 1.0); // 拖电平不会扩展纵轴。
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(x, int(plot.center().y())));
    }
}

void TestReference::triggerToggleDoesNotAccumulateConnections()
{
    ChannelStore store(1000);
    store.appendFrames({{-1.0f}, {1.0f}});
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    WaveformTile first("first", &store, &window, &meter);
    WaveformTile second("second", &store, &window, &meter);
    auto triggerAction = [](WaveformTile &tile) -> QAction * {
        for (auto *action : tile.findChildren<QAction *>())
            if (action->text() == QStringLiteral("触发")) return action;
        return nullptr;
    };
    auto *firstTrigger = triggerAction(first);
    auto *secondTrigger = triggerAction(second);
    QVERIFY(firstTrigger);
    QVERIFY(secondTrigger);
    // 模拟缩放、暂停、设置变化后再切换：同步勾选不能增加新的连接。
    for (int i = 0; i < 80; ++i) window.setFrameIntervalUs(1000 + i);
    QSignalSpy changes(&window, &TimeWindow::changed);
    for (int i = 0; i < 10; ++i) {
        firstTrigger->setChecked(true);
        QCOMPARE(changes.count(), 1);
        QVERIFY(window.trigger().enabled);
        QVERIFY(secondTrigger->isChecked());
        changes.clear();
        secondTrigger->setChecked(false);
        QCOMPARE(changes.count(), 1);
        QVERIFY(!window.trigger().enabled);
        QVERIFY(!firstTrigger->isChecked());
        changes.clear();
    }
}

void TestReference::hiddenPlotsStopRefreshing()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    QStackedWidget pages;
    auto *plots = new QWidget;
    auto *layout = new QVBoxLayout(plots);
    auto *waveform = new WaveformView(&store, &window);
    auto *spectrum = new SpectrumView(&store, &window, &meter);
    layout->addWidget(waveform);
    layout->addWidget(spectrum);
    pages.addWidget(plots);
    pages.addWidget(new QWidget);
    auto *waveTimer = waveform->findChild<QTimer *>("waveformRefresh");
    auto *fftTimer = spectrum->findChild<QTimer *>("spectrumRefresh");
    QVERIFY(waveTimer);
    QVERIFY(fftTimer);
    QVERIFY(!waveTimer->isActive());
    QVERIFY(!fftTimer->isActive());
    pages.show();
    QVERIFY(waveTimer->isActive());
    QVERIFY(fftTimer->isActive());
    pages.setCurrentIndex(1);
    QVERIFY(!waveTimer->isActive());
    QVERIFY(!fftTimer->isActive());
    store.appendFrames({{1.0f}, {2.0f}});
    pages.setCurrentIndex(0);
    QVERIFY(waveTimer->isActive());
    QVERIFY(fftTimer->isActive());
    pages.hide();
    QVERIFY(!waveTimer->isActive());
    QVERIFY(!fftTimer->isActive());
}

void TestReference::loadSaveAndMissing()
{
    const QString path = QDir::temp().filePath(QStringLiteral("velix-reference-test.csv"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\xEF\xBB\xBF帧号,时间 (s),正弦,电流 (A)\r\n0,0,0,1\r\n1,0.001,0.5,2\r\n2,0.002,1,\r\n");
    }
    ChannelStore store(1000);
    TimeWindow window(&store);
    FrameRateMeter meter(&store);
    WaveformTile tile(QStringLiteral("t"), &store, &window, &meter);
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", true}, {"reference", path}}}});

    const WaveformView::Reference &reference = tile.view()->reference();
    QCOMPARE(reference.names, (QList<QString>{QStringLiteral("正弦"), QStringLiteral("电流")}));
    QCOMPARE(reference.units.at(1), QStringLiteral("A"));
    QCOMPARE(reference.frames(), 3);
    QCOMPARE(reference.data[1][1], 2.0f);
    QVERIFY(std::isnan(reference.data[1][2]));  // 空格子
    QCOMPARE(reference.intervalUs, 1000.0);
    QCOMPARE(reference.fileName, QStringLiteral("velix-reference-test.csv"));
    QCOMPARE(tile.toJson().value("settings").toObject().value("reference").toString(), path);

    // 文件没了：不显示参考，也不存了
    QFile::remove(path);
    WaveformTile again(QStringLiteral("a"), &store, &window, &meter);
    again.loadJson(QJsonObject{{"settings", QJsonObject{{"reference", path}}}});
    QVERIFY(again.view()->reference().isEmpty());
    QVERIFY(!again.toJson().value("settings").toObject().contains("reference"));
}

void TestReference::decompositionWithinWaveform()
{
    ChannelStore store;
    QList<QList<float>> frames;
    for (int i = 0; i < 2048; ++i) frames.append(QList<float>{float(std::sin(2 * 3.141592653589793 * 8 * (i + 0.5) / 1024) >= 0 ? 1 : -1)});
    store.appendFrames(frames);
    TimeWindow window(&store); window.setSize(2048);
    FrameRateMeter meter(&store);
    WaveformTile tile("harmonics", &store, &window, &meter);
    const QJsonObject decomposition{{"shown", true}, {"channel", 0}, {"fundamentalHz", 8}, {"order", 9}, {"selected", QJsonArray{0, 1}}};
    tile.loadJson(QJsonObject{{"settings", QJsonObject{{"showAll", true}, {"spectrum", QJsonObject{{"sampleRate", 1024}}}, {"decomposition", decomposition}}}});
    tile.resize(1100, 700); tile.show(); QVERIFY(QTest::qWaitForWindowExposed(&tile));
    tile.decomposition()->refresh(true);
    QVERIFY(tile.decomposition()->isAnalyzing());
    bool heartbeat = false;
    QTimer::singleShot(0, &tile, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat && !tile.decomposition()->isAnalyzing());
    const auto result = tile.decomposition()->result();
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
    const auto selected = tile.decomposition()->saveSettings().value("selected").toArray();
    QCOMPARE(selected, QJsonArray({0, 1}));
    auto *table = tile.findChild<QTableWidget *>("decompositionTable");
    QVERIFY(table); QCOMPARE(table->rowCount(), 10);
    const double originalError = result.rmsError({0, 1});
    table->item(3, 0)->setCheckState(Qt::Checked);
    QVERIFY(tile.decomposition()->saveSettings().value("selected").toArray().contains(3));
    QVERIFY(result.rmsError({0, 1, 3}) < originalError);
    auto *status = tile.findChild<QLabel *>("decompositionStatus");
    QVERIFY(status);
    QVERIFY(status->text().endsWith(QString::number(result.rmsError({0, 1, 3}), 'g', 4)));
    auto *retainedItem = table->item(0, 0);
    store.appendFrames(QList<QList<float>>{QList<float>{1.0f}});
    tile.decomposition()->refresh();
    QTRY_VERIFY(!tile.decomposition()->isAnalyzing());
    QCOMPARE(table->item(0, 0), retainedItem); // 实时数据到来时复用表格条目。
    QVERIFY(status->text().endsWith(QString::number(tile.decomposition()->result().rmsError({0, 1, 3}), 'g', 4)));
    // 忙碌时连续改参数只保留最新请求，旧基频不能覆盖新设置。
    auto *fundamental = tile.findChild<QDoubleSpinBox *>("decompositionFundamental");
    QVERIFY(fundamental);
    fundamental->setValue(12);
    fundamental->setValue(16);
    QTRY_VERIFY(!tile.decomposition()->isAnalyzing());
    QCOMPARE(tile.decomposition()->result().fundamentalHz, 16.0);
    fundamental->setValue(8);
    QTRY_VERIFY(!tile.decomposition()->isAnalyzing());
    QCOMPARE(tile.decomposition()->result().fundamentalHz, 8.0);
    const auto saved = tile.toJson();
    WaveformTile restored("restore", &store, &window, &meter); restored.loadJson(saved);
    const auto settings = restored.toJson().value("settings").toObject();
    QVERIFY(settings.value("decomposition").toObject().value("shown").toBool());
    QCOMPARE(settings.value("decomposition").toObject().value("selected"), tile.toJson().value("settings").toObject().value("decomposition").toObject().value("selected"));
    if (!qEnvironmentVariable("VELIX_HARMONIC_PREVIEW").isEmpty())
        QVERIFY(tile.grab().save(qEnvironmentVariable("VELIX_HARMONIC_PREVIEW")));
    auto *action = restored.findChild<QAction *>("harmonicDecompositionAction");
    QVERIFY(action); action->setChecked(false);
    QVERIFY(!restored.toJson().value("settings").toObject().value("decomposition").toObject().value("shown").toBool());
    // 未连接时恢复不能把保存的目标通道丢掉。
    ChannelStore empty;
    TimeWindow emptyWindow(&empty); FrameRateMeter emptyMeter(&empty);
    WaveformTile waiting("waiting", &empty, &emptyWindow, &emptyMeter);
    waiting.loadJson(QJsonObject{{"settings", QJsonObject{{"decomposition", QJsonObject{{"channel", 5}, {"shown", true}}}}}});
    QCOMPARE(waiting.toJson().value("settings").toObject().value("decomposition").toObject().value("channel").toInt(), 5);
    // 关闭分析面板时后台任务仍可安全完成；任务不持有通道存储或界面对象。
    auto *temporary = new HarmonicPanel(&store, &window, [] { return QList<int>{0}; }, [] { return 1024.0; });
    temporary->refresh(true);
    QVERIFY(temporary->isAnalyzing());
    delete temporary;
    QTest::qWait(50);
}

QTEST_MAIN(TestReference)
#include "tst_reference.moc"
