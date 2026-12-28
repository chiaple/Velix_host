// 波形图的参考波形：读 CSV、存进布局再读回、文件没了不出错
#include <QDir>
#include <QSet>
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
#include "ui/waveformview.h"
#include "comm/replaysource.h"
#include "comm/streamdecoder.h"
#include "ui/spectrumview.h"
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPainter>
#include "ui/displayframeclock.h"
#include "ui/columnraster.h"
#include "ui/smoothing.h"
#include <QScopeGuard>
#include "ui/connection/simulatedpanel.h"
#include "comm/simulatedsource.h"

class TestReference : public QObject
{
    Q_OBJECT
private slots:
    void receiveTimeAxis();
    void disconnectedTimeAxis();
    void yCursors();
    void denseWaveformAntiAliased();
    void infoAboveWaveformAndHoverReveal();
    void gpuLayersMatchCpu();
    void columnRasterCoverage();
    void columnRasterBreaksAndClips();
    void columnRasterScrollWraps();
    void partialWindowFillsFromRight();
    void autoRangeGrowthKeepsScrolling();
    void jumpyDataRedrawsQuickly();
    void scrollingMatchesFullRedraw_data();
    void scrollingMatchesFullRedraw();
    void liveSineTiming();
    void liveWaveformTiming();
    void denseThreeChannelTiming();
    void performanceSourceSettings();
    void zoomWaveformTiming();
    void denseWindowTiming();
    void replayFileTiming();
    void playbackClockRefreshesBetweenPackets();
    void liveClockRefreshesBetweenPackets();
    void displayClockCoalescesDirtyRegions();
    void displayClockIgnoresEmptyTailButReportsRealStalls();
    void backgroundRepaintKeepsSubmittedFrame();
    void waveformRefreshSurvivesBackgroundPaint();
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
    void referenceMeasuredAndRead();
    void measurementColumnsStayStable();
    void triggerHandleAvoidsCloseButton();
    void triggerDragStaysInsideAxis();
    void triggerToggleDoesNotAccumulateConnections();
    void hiddenPlotsStopRefreshing();
    void loadSaveAndMissing();
    void decompositionWithinWaveform();
};

namespace {

// 截图对比留一点容差：不同机器 / 显卡的抗锯齿像素不会完全一致
bool imagesSimilar(const QImage &a, const QImage &b)
{
    if (a.size() != b.size() || a.isNull())
        return a.isNull() && b.isNull();
    const QImage left = a.convertToFormat(QImage::Format_ARGB32);
    const QImage right = b.convertToFormat(QImage::Format_ARGB32);
    int different = 0;
    for (int y = 0; y < left.height(); ++y) {
        for (int x = 0; x < left.width(); ++x) {
            const QRgb l = left.pixel(x, y), r = right.pixel(x, y);
            if (std::abs(qRed(l) - qRed(r)) > 8 || std::abs(qGreen(l) - qGreen(r)) > 8
                || std::abs(qBlue(l) - qBlue(r)) > 8)
                ++different;
        }
    }
    return different < left.width() * left.height() / 20;
}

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

// 菜单里所有的项，连子菜单里的一起(右键菜单按用途分了「频域分析」「测量」几个子菜单)
QList<QAction *> allMenuActions(const QMenu *menu)
{
    QList<QAction *> result;
    for (QAction *action : menu->actions()) {
        result.append(action);
        if (action->menu())
            result += allMenuActions(action->menu());
    }
    return result;
}

class MenuWaveformTile : public WaveformTile
{
public:
    using WaveformTile::WaveformTile;
    using WaveformTile::fillContextMenu;
};

} // namespace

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
    QVERIFY(imagesSimilar(view.grab().toImage(), first));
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
        const auto previousPoints = columnPointCount();
        WaveformView::paintEvent(event);
        if (qEnvironmentVariableIsSet("VELIX_DENSE_PROFILE") && clock.nsecsElapsed() / 1e6 - start > 25)
            qInfo() << "slow waveform" << clock.nsecsElapsed()/1e6-start << "curve points" << columnPointCount()-previousPoints << "CPU ms" << (std::clock()-cpuStart)*1000.0/CLOCKS_PER_SEC;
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
    // macOS 上波形跟着屏幕刷新画(display link)：要画的那一帧等下一次屏幕刷新才画，不是处理完事件马上画。
    // 所以「该画」等到画了为止，「不该画」等一会儿再看没画
    tick();
    QTest::qWait(50);
    store.appendFrames({{.5f}});
    view.repaint(); // 模拟背景在正常刷新前抢先导致的重绘。
    const auto before = view.starts.size();
    tick();
    QTRY_VERIFY_WITH_TIMEOUT(view.starts.size() > before, 1000); // 正常刷新不能因此跳过一拍。
    QTest::qWait(50);
    const auto after = view.starts.size();
    tick(); QTest::qWait(50);
    QCOMPARE(view.starts.size(), after); // 无新数据不空转。
    // 暂停本身会再画一次(慢机器上这一次可能 50 ms 后才到)：等画面停下来(连续 150 ms 没再画)再数
    window.setPaused(true);
    auto settle = [&] {
        for (int i = 0; i < 20; ++i) {
            const auto count = view.starts.size();
            QTest::qWait(150);
            if (view.starts.size() == count)
                return;
        }
    };
    settle();
    const auto paused = view.starts.size();
    store.appendFrames({{-.5f}}); tick(); QTest::qWait(150);
    QCOMPARE(view.starts.size(), paused);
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
    QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("界面刷新停顿：.*活跃示波器 1")));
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

void TestReference::liveClockRefreshesBetweenPackets()
{
    ChannelStore store(2000);
    TimeWindow window(&store);
    window.setSize(50);
    store.appendFrames({{0}, {1}, {0}});
    window.noteLiveFrames();
    TimedWaveform view(&store, &window);
    view.resize(700, 300);
    view.setChannelShown(0, true);
    view.setManualYRange(-2, 2);
    view.show();
    view.findChild<QTimer *>("waveformRefresh")->setInterval(8);
    QTest::qWait(250);
    store.appendFrames({{1}});
    window.noteLiveFrames();
    QTRY_VERIFY_WITH_TIMEOUT(view.presentedFrameEnd() > 3.0, 1000);
    const auto first = view.presentedFrameEnd();
    QVERIFY(first < 4.0);
    QTRY_VERIFY_WITH_TIMEOUT(view.presentedFrameEnd() > first, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(view.presentedFrameEnd(), 4.0, 1500);
    QTest::qWait(50);
    QCOMPARE(view.presentedFrameEnd(), 4.0);
    QCOMPARE(store.totalFrames(), 4);
}

void TestReference::playbackClockRefreshesBetweenPackets()
{
    ChannelStore store(20000);
    TimeWindow window(&store); window.setSize(500); window.setPlaybackScrollEnabled(true);
    // 先把图建好再送数据：回放的画面比收到的晚一小段(缓冲)，包间靠它接着往前滚。
    // 以前先送完 300 ms 的包再建图，慢机器(macOS 打包)上建图、显示的工夫缓冲就播完了，画面本来就该停住
    TimedWaveform view(&store, &window);
    view.resize(700, 300); view.setChannelShown(0, true); view.setManualYRange(-2, 2); view.show();
    view.findChild<QTimer *>("waveformRefresh")->setInterval(8);
    QTest::qWait(20);
    // 录制时间用真实经过的时间(包按录制时的间隔到)：写死每包 10 ms 的话，慢机器上跟到达时间对不上
    QElapsedTimer recording; recording.start();
    while (recording.elapsed() <= 300) {
        store.appendFrames(QList<QList<float>>(30, {1.0f}));
        window.notePlaybackFrames(double(recording.elapsed()), 1); QTest::qWait(10);
    }
    // 最后一包刚到：包间没有新数据也要按时钟推进，不能仍只靠接收计数刷新(macOS 上等下一次屏幕刷新才画)
    const auto before = view.starts.size();
    const auto frameCount = store.totalFrames();
    auto end = [&] { const auto r = window.currentRange(); return double(r.firstFrameNumber + r.count) - r.fraction; };
    const auto previous = end();
    QTRY_VERIFY_WITH_TIMEOUT(view.starts.size() > before && end() > previous, 1000);
    QCOMPARE(store.totalFrames(), frameCount);
    // 暂停前已经排好的那一次重画可能还在路上(慢机器上晚到)：等它画完、连着 50 ms 不再画，再看暂停后是不是一直不动
    window.setPaused(true);
    auto pausedPaints = view.starts.size();
    QElapsedTimer settle; settle.start();
    do { pausedPaints = view.starts.size(); QTest::qWait(50); }
    while (view.starts.size() != pausedPaints && settle.elapsed() < 1000);
    const double stopped = end();
    QTest::qWait(30);
    // 暂停前排好的最后一次重绘可能晚到一帧；允许一帧，不能继续增长
    QVERIFY(view.starts.size() <= pausedPaints + 1);
    QCOMPARE(end(), stopped);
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
                << "曲线点数" << view.columnPointCount();
    }
}

void TestReference::denseWindowTiming()
{
    if (!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 测完整窗口和 5000 帧/秒接收");
    class Root : public QWidget {
    public:
        void paintEvent(QPaintEvent *) override {
            QPainter painter(this);
            painter.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));
        }
    };
    {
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
        Root root; root.resize(1938, 1280);
        TimedWaveform view(&store, &window, &root);
        view.setGeometry(20, 160, 1450, 320); view.setShowAllChannels(true); view.setInfoVisible(false);
        view.setManualYRange(-.2, .2);
        root.show();
        if (qEnvironmentVariableIsSet("VELIX_DISPLAY_SYNC")) view.setDisplayFrameClock(DisplayFrameClock::forWidget(&view));
        else view.findChild<QTimer *>("waveformRefresh")->setInterval(6);
        QTimer source;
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
        source.start();
        QEventLoop warmup; QTimer::singleShot(1800, &warmup, &QEventLoop::quit); warmup.exec();
        view.starts.clear(); view.costs.clear();
        QEventLoop measuring; QTimer::singleShot(2500, &measuring, &QEventLoop::quit); measuring.exec();
        source.stop();
        std::vector<double> intervals;
        for (size_t i = 1; i < view.starts.size(); ++i) intervals.push_back(view.starts[i]-view.starts[i-1]);
        QVERIFY(!intervals.empty());
        auto percentile = [](std::vector<double> values, double fraction) {
            std::sort(values.begin(), values.end()); return values[size_t((values.size()-1)*fraction)];
        };
        qInfo() << "完整窗口 DPR" << view.devicePixelRatioF() << "提交帧数" << view.starts.size()
                << "实际接收帧/秒" << sent*1000.0/elapsed.elapsed()
                << "接收批次最大ms" << appendMax
                << "绘制ms p50/p95/max" << percentile(view.costs,.5) << percentile(view.costs,.95) << percentile(view.costs,1)
                << "间隔ms p50/p95/max" << percentile(intervals,.5) << percentile(intervals,.95) << percentile(intervals,1);
    }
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
    panel.loadSettings({{"performance", true}, {"performanceRate", 1}});
    restored.loadSettings(panel.saveSettings());
    QVERIFY(restored.open(nullptr));
    QCOMPARE(source->frameRate(), 1);
    source->close();
    restored.loadSettings({});
    QVERIFY(restored.open(nullptr));
    QCOMPARE(source->frameRate(), 1000);
    source->close();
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
    qInfo()<<"时间轴缩放 DPR"<<view.devicePixelRatioF()<<"绘制ms p50/p95/max"<<values[values.size()/2]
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
        const auto builds = view.columnPointCount();
        for (int i = 0; i < 120; ++i) { append(32); view.repaint(); }
        auto values = view.costs; std::sort(values.begin(), values.end());
        QVERIFY(!values.empty());
        qInfo() << "102400点三通道 DPR" << view.devicePixelRatioF() << "自动纵轴" << automatic
                << "绘图ms p50/p95" << values[values.size()/2] << values[size_t(values.size()*.95)]
                << "曲线点数" << view.columnPointCount()-builds;
    }
}

void TestReference::columnRasterCoverage()
{
    ColumnRaster raster;
    raster.begin(QSize(10, 20), 1.0);
    // 水平线，中心 y = 10.5，线宽 2：盖住 9.5 ~ 11.5，第 9、11 行各盖一半，第 10 行盖满
    raster.drawPolyline({QPointF(0, 10.5), QPointF(10, 10.5)}, QColor(0, 0, 255), 2.0);
    const QImage &image = raster.image();
    for (int x = 0; x < 10; ++x) {
        QCOMPARE(qAlpha(image.pixel(x, 8)), 0);
        QVERIFY(std::abs(qAlpha(image.pixel(x, 9)) - 128) <= 1);
        QCOMPARE(image.pixel(x, 10), qRgb(0, 0, 255));
        QVERIFY(std::abs(qAlpha(image.pixel(x, 11)) - 128) <= 1);
        QCOMPARE(qAlpha(image.pixel(x, 12)), 0);
    }
    QCOMPARE(raster.paintedBounds(), QRect(0, 9, 10, 3));

    // 一列里从上跳到下：整段竖线都涂满；线宽 2 时线往左右各宽出约一个像素，左右两列也盖住，再往外不受影响
    raster.begin(QSize(10, 20), 1.0);
    QCOMPARE(qAlpha(raster.image().pixel(4, 10)), 0);  // 只清上次画过的几行，也清干净了
    raster.drawPolyline({QPointF(2.5, 2), QPointF(2.5, 18)}, QColor(255, 0, 0), 2.0);
    for (int y = 1; y < 19; ++y) QCOMPARE(raster.image().pixel(2, y), qRgb(255, 0, 0));
    for (int y = 2; y < 18; ++y) {
        QVERIFY(qAlpha(raster.image().pixel(1, y)) > 100 && qAlpha(raster.image().pixel(1, y)) < 255);
        QVERIFY(qAlpha(raster.image().pixel(3, y)) > 100 && qAlpha(raster.image().pixel(3, y)) < 255);
    }
    for (int y = 0; y < 20; ++y) {
        QCOMPARE(qAlpha(raster.image().pixel(0, y)), 0);
        QCOMPARE(qAlpha(raster.image().pixel(4, y)), 0);
    }
    // 线宽 1：竖线基本只占自己这一列，旁边最多沾一点
    raster.begin(QSize(10, 20), 1.0);
    raster.drawPolyline({QPointF(2.5, 2), QPointF(2.5, 18)}, QColor(255, 0, 0), 1.0);
    for (int y = 0; y < 20; ++y) {
        QVERIFY(qAlpha(raster.image().pixel(1, y)) < 100);
        QCOMPARE(qAlpha(raster.image().pixel(0, y)), 0);
    }

    // 陡的斜线(数据突变)：左边缘随着行慢慢挪过去，边上那个像素的深浅一行行渐变。
    // 一列一根竖条的画法是台阶：边上的像素只有一两种深浅
    raster.begin(QSize(40, 40), 1.0);
    raster.drawPolyline({QPointF(10, 0), QPointF(20, 40)}, QColor(0, 0, 255), 2.0);
    QSet<int> edgeShades;
    for (int y = 4; y < 36; ++y) {
        for (int x = 0; x < 40; ++x) {
            const int a = qAlpha(raster.image().pixel(x, y));
            if (a == 0) continue;
            edgeShades.insert(a / 16);
            break;
        }
    }
    QVERIFY2(edgeShades.size() >= 4, "陡斜线的左边缘是台阶，没有横向抗锯齿");

    // 两条线叠在一起：后画的盖在上面，半透明边缘跟底下的颜色混合
    raster.begin(QSize(10, 20), 1.0);
    raster.drawPolyline({QPointF(0, 10.5), QPointF(10, 10.5)}, QColor(0, 0, 255), 2.0);
    raster.drawPolyline({QPointF(0, 9.5), QPointF(10, 9.5)}, QColor(255, 0, 0), 2.0);
    QCOMPARE(raster.image().pixel(5, 9), qRgb(255, 0, 0));
    const QRgb mixed = raster.image().pixel(5, 10);  // 下面一半红盖在蓝上
    QCOMPARE(qAlpha(mixed), 255);
    QVERIFY(qRed(mixed) > 100 && qBlue(mixed) > 100);

    // 斜着的细线：按竖条只贴曲线经过的那几行，贴的面积远小于整张画布；下次开始时也清得干干净净
    raster.begin(QSize(320, 200), 1.0);
    raster.drawPolyline({QPointF(0, 10), QPointF(320, 190)}, QColor(0, 0, 255), 2.0);
    qint64 area = 0;
    for (const QRect &rect : raster.paintedRects()) area += qint64(rect.width()) * rect.height();
    QCOMPARE(raster.paintedBounds(), QRect(0, 9, 320, 182));
    QVERIFY2(area * 4 < 320 * 200, "细斜线不该贴整张画布");
    for (int x = 0; x < 320; x += 5) {
        bool inked = false;
        for (const QRect &rect : raster.paintedRects())
            for (int y = 0; y < 200; ++y)
                if (qAlpha(raster.image().pixel(x, y)) && rect.contains(x, y)) inked = true;
        QVERIFY(inked);  // 画了的像素都在贴的范围里
    }
    raster.begin(QSize(320, 200), 1.0);
    for (int y = 0; y < 200; ++y)
        for (int x = 0; x < 320; ++x) QCOMPARE(qAlpha(raster.image().pixel(x, y)), 0);
}

void TestReference::columnRasterBreaksAndClips()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    ColumnRaster raster;
    raster.begin(QSize(10, 20), 2.0);
    QCOMPARE(raster.image().devicePixelRatio(), 2.0);
    // NaN 断线：第 2 ~ 4 列不连；前后都断的孤立点也画出来
    raster.drawPolyline({QPointF(0.5, 5), QPointF(1.5, 5), QPointF(nan, nan), QPointF(5.5, 15), QPointF(6.5, 15),
                         QPointF(nan, nan), QPointF(8.5, 3), QPointF(nan, nan)},
                        QColor(0, 255, 0), 1.0);
    auto columnPainted = [&](int x) {
        for (int y = 0; y < 20; ++y)
            if (qAlpha(raster.image().pixel(x, y))) return true;
        return false;
    };
    // 线宽让两头各沾一点相邻的列，中间断开的地方(第 3、4 列)一点都没有
    QVERIFY(columnPainted(0) && columnPainted(1));
    QVERIFY(!columnPainted(3) && !columnPainted(4));
    QVERIFY(columnPainted(5) && columnPainted(6));
    QVERIFY(columnPainted(8));

    // 画布外的点：横向裁掉，纵向裁到画布里，不越界
    raster.begin(QSize(10, 20), 2.0);
    raster.drawPolyline({QPointF(-5, 5), QPointF(15, 15)}, QColor(0, 0, 255), 2.0);  // 从左边外面斜着穿过去
    QVERIFY(columnPainted(0) && columnPainted(9));
    raster.drawPolyline({QPointF(4.5, -100), QPointF(4.6, 300)}, QColor(0, 0, 255), 2.0);  // 上下都伸出去的竖线
    for (int y = 0; y < 20; ++y) QCOMPARE(raster.image().pixel(4, y), qRgb(0, 0, 255));
    QCOMPARE(raster.paintedBounds(), QRect(0, 0, 10, 20));
}

void TestReference::jumpyDataRedrawsQuickly()
{
    // 数据剧烈跳变 + 自动纵轴：纵轴一直在滑，每帧都整屏重画。曲线照样画出来，画法换成按列填像素后耗时打印出来对比
    ChannelStore store(200000);
    quint32 seed = 7;
    auto append = [&](int count, float scale) {
        QList<QList<float>> rows;
        for (int i = 0; i < count; ++i) {
            QList<float> row;
            for (int c = 0; c < 2; ++c) {
                seed = seed * 1664525u + 1013904223u;
                row.append(2010.0f + float(int(seed >> 16) - 32768) / 32768.0f * scale);
            }
            rows.append(row);
        }
        store.appendFrames(rows);
    };
    append(20000, 3);
    TimeWindow window(&store); window.setSize(13754);
    TimedWaveform view(&store, &window);
    view.resize(1400, 400); view.setShowAllChannels(true); view.setInfoVisible(false); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    view.grab();
    view.starts.clear(); view.costs.clear();
    const auto before = view.columnPointCount();
    for (int i = 0; i < 60; ++i) {
        append(400, i >= 5 && i < 45 ? 400 : 3);  // 跳变幅度突然变大一阵又变回来：纵轴往外扩、整屏是大跳变，再慢慢收回
        view.repaint();
    }
    QVERIFY(view.columnPointCount() > before);  // 点多：走按列填像素
    auto costs = view.costs; std::sort(costs.begin(), costs.end());
    qInfo() << "跳变数据自动纵轴 DPR" << view.devicePixelRatioF() << "绘制ms p50/max" << costs[costs.size() / 2] << costs.back();

    // 曲线确实画出来了：绘图区中间一行有两个通道的颜色
    const QImage image = view.grab().toImage();
    const double dpr = image.devicePixelRatio();
    int colored = 0;
    for (int x = int(100 * dpr); x < int(1300 * dpr); x += 7) {
        for (int y = int(40 * dpr); y < int(340 * dpr); y += 3) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.saturation() > 80) { ++colored; break; }
        }
    }
    QVERIFY2(colored > 100, "跳变数据的曲线没画出来");

    // 导出 SVG / PDF 用矢量描线，不用位图
    const auto vector = PlotExport::capture(&view, true);
    QVERIFY(!vector.picture.isNull());
}

void TestReference::liveSineTiming()
{
    if (!qEnvironmentVariableIsSet("VELIX_WAVE_PERF")) QSKIP("设置 VELIX_WAVE_PERF 测一个通道正弦实时滚动");
    // 跟用户截图一样：一个通道的正弦，窗口 4917 点，Δt 776.6 µs，1000 帧/秒收数据
    ChannelStore store(200000);
    qint64 total = 0;
    auto append = [&](int count) {
        QList<QList<float>> rows;
        for (int i = 0; i < count; ++i, ++total) rows.append(QList<float>{float(std::sin(total * 0.00976))});
        store.appendFrames(rows);
    };
    append(20000);
    TimeWindow window(&store); window.setSize(4917); window.setFrameIntervalUs(776.6);
    TimedWaveform view(&store, &window);
    view.resize(1380, 330); view.setShowAllChannels(true); view.setInfoVisible(false); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    for (int i = 0; i < 20; ++i) { append(8); view.repaint(); }
    view.starts.clear(); view.costs.clear();
    for (int i = 0; i < 200; ++i) { append(8); view.repaint(); }
    auto costs = view.costs; std::sort(costs.begin(), costs.end());
    qInfo() << "正弦实时滚动 DPR" << view.devicePixelRatioF() << "绘制ms p50/p95/max"
            << costs[costs.size() / 2] << costs[size_t(costs.size() * .95)] << costs.back();
}

void TestReference::scrollingMatchesFullRedraw_data()
{
    QTest::addColumn<int>("window");
    QTest::newRow("dense-envelope") << 13754;  // 点比像素多很多：降采样
    QTest::newRow("raw-samples") << 1500;      // 点跟像素差不多：原始点直接连线
}

void TestReference::scrollingMatchesFullRedraw()
{
    // 实时滚动时上一帧的图左移、只重画右边几列，画出来要跟整个重画一模一样
    QFETCH(int, window);
    ChannelStore store(50000);
    quint32 seed = 11;
    qint64 total = 0;
    auto append = [&](int n) {
        QList<QList<float>> rows;
        for (int i = 0; i < n; ++i, ++total) {
            seed = seed * 1664525u + 1013904223u;
            const float noise = float(int(seed >> 16) - 32768) / 32768.0f;
            rows.append(QList<float>{2011.0f + std::round(noise * 2.0f), 2010.0f + 2.5f * float(std::sin(total * 0.01))});
        }
        store.appendFrames(rows);
    };
    append(20000);
    // 一路 function 输出：后台算的输出晚一点才写回去(下面每步补写前两步的帧)
    const int output = store.addVirtualChannel(QStringLiteral("f"), QString(), Qt::green);
    auto writeOutput = [&](qint64 from, qint64 to) {
        for (qint64 frame = from; frame < to; ++frame)
            store.setSampleAtFrame(output, frame, 2009.0f + float(std::cos(double(frame) * 0.02)));
    };
    // 输出比设备数据晚 1000 帧才写回来(5000 帧/秒时晚 200 ms，超过一块 256 帧，落在左边留着的那部分里)
    constexpr qint64 kLag = 1000;
    qint64 written = total - kLag;
    writeOutput(0, written);
    TimeWindow time(&store); time.setSize(window);
    WaveformView view(&store, &time);
    view.resize(700, 300); view.setShowAllChannels(true); view.setManualYRange(2007.5, 2013.5);
    view.setInfoVisible(false); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    view.grab();
    const auto scrolledBefore = view.scrolledFrames();
    for (int step = 0; step < 25; ++step) {
        append(step % 5 == 0 ? 1 : 9);  // 每次挪的列数不一样
        writeOutput(written, total - kLag);  // 晚到的输出现在才写回来
        written = total - kLag;
        if (step == 12)  // 左边还在画面里的历史数据被改写：从改过的地方往右重画
            store.setSampleAtFrame(output, time.currentRange().firstFrameNumber + window / 3, 2013.0f);
        const QImage scrolled = view.grab().toImage();
        view.m_scrollState.valid = false;  // 强制整个重画，跟上面的结果比
        const QImage full = view.grab().toImage();
        // 最左边那一两列允许不同：左移时那一列还带着刚移出画面的数据的线宽，整个重画时窗口外的数据不参与。
        // 两种都对，而且那里压着坐标轴，看不出来
        const int skip = int(std::ceil(2 * full.devicePixelRatio()));
        QCOMPARE(scrolled.size(), full.size());
        QVERIFY2(scrolled.copy(skip, 0, scrolled.width() - skip, scrolled.height())
                     == full.copy(skip, 0, full.width() - skip, full.height()),
                 qPrintable(QStringLiteral("第 %1 步左移重画跟整个重画不一样").arg(step)));
    }
    QVERIFY2(view.scrolledFrames() - scrolledBefore >= 20, "实时滚动没有走左移上一帧的路");
}

// 左移接着画：画布比看得见的宽一半，左移只挪起点，挪到头才搬回最左边。
// 挪很多次(跨过好几次搬回)，每次都跟整个重画的结果一模一样，搬回时没清干净的旧像素也不能留下
void TestReference::columnRasterScrollWraps()
{
    const QSize size(100, 40);
    ColumnRaster scrolled;
    scrolled.begin(size, 1.0);
    qint64 origin = 0;  // 画面最左边是第几帧(一帧一列)
    auto points = [&](qint64 from) {
        std::vector<QPointF> line;
        for (qint64 frame = from - 2; frame <= from + size.width() + 1; ++frame) {
            // 隔一段断一下线(NaN)，也有大的跳变
            const double y = frame % 37 == 0 ? std::nan("") : 20.0 + 15.0 * std::sin(double(frame) * 0.3) + (frame % 11 == 0 ? 8.0 : 0.0);
            line.emplace_back(double(frame - from) + 0.5, y);
        }
        return line;
    };
    scrolled.drawPolyline(points(origin), Qt::red, 1.0);
    int wraps = 0;
    for (int step = 0; step < 60; ++step) {
        const int shift = 1 + (step * 7) % 9;
        origin += shift;
        const QImage before = scrolled.image();
        const uchar *firstBefore = before.constBits();
        QVERIFY(scrolled.beginScrolled(size, 1.0, shift, size.width() - shift - 3));
        if (scrolled.image().constBits() < firstBefore)
            ++wraps;  // 起点回到了画布左边：搬过一次
        scrolled.drawPolyline(points(origin), Qt::red, 1.0);
        ColumnRaster full;
        full.begin(size, 1.0);
        full.drawPolyline(points(origin), Qt::red, 1.0);
        const QImage a = scrolled.image(), b = full.image();
        // 最左边两列允许不同(跟 scrolledMatchesFullRedraw 一样：左移时还带着刚移出去的数据的线宽)
        for (int y = 0; y < size.height(); ++y)
            for (int x = 2; x < size.width(); ++x)
                QVERIFY2(a.pixel(x, y) == b.pixel(x, y), qPrintable(QStringLiteral("第 %1 步 (%2, %3)").arg(step).arg(x).arg(y)));
    }
    QVERIFY2(wraps >= 3, qPrintable(QString::number(wraps)));
}

// 刚连上、数据还不够一屏：横轴照样按一整屏的比例，数据靠右，左边空着(像示波器那样从右边进来)。
// 比例不变，所以来了新数据也走「左移上一帧、只画右边几列」的路，画出来跟整个重画一样；攒满一屏后跟平时一样
void TestReference::partialWindowFillsFromRight()
{
    ChannelStore store(50000);
    qint64 total = 0;
    auto append = [&](int n) {
        QList<QList<float>> rows;
        for (int i = 0; i < n; ++i, ++total)
            rows.append(QList<float>{float(std::sin(double(total) * 0.01))});
        store.appendFrames(rows);
    };
    append(3000);
    TimeWindow time(&store);
    time.setSize(12000);
    const TimeWindow::Range range = time.currentRange();
    QCOMPARE(range.count, qsizetype(3000));
    QCOMPARE(range.lead, qsizetype(9000));
    QCOMPARE(range.span(), qsizetype(12000));

    WaveformView view(&store, &time);
    view.resize(700, 300); view.setShowAllChannels(true); view.setManualYRange(-1.5, 1.5);
    view.setInfoVisible(false); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    // 曲线只在右边四分之一：左边一大半没有曲线的颜色
    auto inkColumns = [&](const QImage &image) {
        const QColor ink = store.channel(0).color;
        int left = image.width(), right = -1;
        // 只看中间那一条：左上角的通道名标签也是通道的颜色
        for (int x = 0; x < image.width(); ++x)
            for (int y = image.height() / 4; y < image.height() * 3 / 4; ++y) {
                const QColor c = image.pixelColor(x, y);
                if (std::abs(c.red() - ink.red()) < 30 && std::abs(c.green() - ink.green()) < 30 && std::abs(c.blue() - ink.blue()) < 30) {
                    left = std::min(left, x);
                    right = std::max(right, x);
                    break;
                }
            }
        return std::make_pair(left, right);
    };
    const QImage first = view.grab().toImage();
    const auto [inkLeft, inkRight] = inkColumns(first);
    QVERIFY2(inkLeft > first.width() * 0.6, qPrintable(QString::number(inkLeft)));
    QVERIFY2(inkRight > first.width() * 0.9, qPrintable(QString::number(inkRight)));

    // 一批批来数据(还没满一屏)：走左移的路，跟整个重画一样
    const auto scrolledBefore = view.scrolledFrames();
    for (int step = 0; step < 10; ++step) {
        append(step % 3 == 0 ? 7 : 40);
        const QImage scrolled = view.grab().toImage();
        view.m_scrollState.valid = false;
        const QImage full = view.grab().toImage();
        const int skip = int(std::ceil(2 * full.devicePixelRatio()));
        QVERIFY2(scrolled.copy(skip, 0, scrolled.width() - skip, scrolled.height())
                     == full.copy(skip, 0, full.width() - skip, full.height()),
                 qPrintable(QStringLiteral("第 %1 步不一样").arg(step)));
    }
    QVERIFY2(view.scrolledFrames() - scrolledBefore >= 8, "数据还不够一屏时没有走左移的路");

    // 攒满一屏：不再空着
    append(12000);
    QCOMPARE(time.currentRange().lead, qsizetype(0));
    const auto [fullLeft, fullRight] = inkColumns(view.grab().toImage());
    QVERIFY2(fullLeft < first.width() * 0.2, qPrintable(QString::number(fullLeft)));
    Q_UNUSED(fullRight);
}

// 数据一下超出自动纵轴的范围：纵轴往新范围滑的那零点几秒里，画布按目标范围画、贴的时候竖着拉伸，
// 只有开始那一帧整张画，之后每帧只画新进来的几列；滑到位以后跟整个重画一模一样
void TestReference::autoRangeGrowthKeepsScrolling()
{
    ChannelStore store(50000);
    qint64 total = 0;
    double amplitude = 1.0;
    auto append = [&](int n) {
        QList<QList<float>> rows;
        for (int i = 0; i < n; ++i, ++total)
            rows.append(QList<float>{float(amplitude * std::sin(double(total) * 0.05))});
        store.appendFrames(rows);
    };
    append(8000);
    TimeWindow time(&store);
    time.setSize(6000);
    WaveformView view(&store, &time);
    view.resize(700, 300); view.setShowAllChannels(true);
    view.setInfoVisible(false); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QEvent leave(QEvent::Leave); QCoreApplication::sendEvent(&view, &leave);
    QVERIFY(view.isAutoY());
    for (int i = 0; i < 40; ++i) { append(5); view.grab(); QTest::qWait(25); }  // 纵轴先停稳
    const double settledHigh = view.yMax();

    // 幅度一下变成 3 倍：纵轴要往大里滑
    amplitude = 3.0;
    const auto scrolledBefore = view.scrolledFrames();
    int frames = 0;
    for (QElapsedTimer clock; !clock.isValid() || clock.elapsed() < 600; ++frames) {
        if (!clock.isValid()) clock.start();
        append(5);
        view.grab();
        QTest::qWait(10);
    }
    QVERIFY2(view.yMax() > settledHigh * 2.5, qPrintable(QString::number(view.yMax())));  // 纵轴确实滑过去了
    // 只有超出的那一刻整张画(目标变了)，其余都是接着上一帧画
    QVERIFY2(view.scrolledFrames() - scrolledBefore >= quint64(frames - 3),
             qPrintable(QStringLiteral("%1 / %2").arg(view.scrolledFrames() - scrolledBefore).arg(frames)));

    // 停稳以后：接着画的跟整个重画一模一样
    for (int i = 0; i < 40; ++i) { append(5); view.grab(); QTest::qWait(25); }
    append(5);
    const QImage scrolled = view.grab().toImage();
    view.m_scrollState.valid = false;
    const QImage full = view.grab().toImage();
    const int skip = int(std::ceil(2 * full.devicePixelRatio()));
    QVERIFY(scrolled.copy(skip, 0, scrolled.width() - skip, scrolled.height())
            == full.copy(skip, 0, full.width() - skip, full.height()));
}

// 用周期脉冲穿过标签，验证标签画在波形上层，且在 WaveformTile 中仅悬停右上角热区时显示、不与关闭按钮重叠。
void TestReference::infoAboveWaveformAndHoverReveal()
{
    ChannelStore store(20000);
    QList<QList<float>> samples;
    for (int i = 0; i < 12000; ++i)
        samples.append(QList<float>{i % 96 < 48 ? 0.99f : 0.5f});
    store.appendFrames(samples);
    TimeWindow window(&store);
    window.setSize(12000);
    window.setPaused(true);
    WaveformView view(&store, &window);
    view.resize(800, 360);
    view.setShowAllChannels(true);
    view.setManualYRange(-1, 1);
    view.setInfoVisible(false);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    const auto plain = view.grab().toImage().convertToFormat(QImage::Format_RGB32);
    view.setInfoVisible(true);
    const auto tagged = view.grab().toImage().convertToFormat(QImage::Format_RGB32);
    QVERIFY(!view.m_infoTag.isNull());
    QVERIFY(!view.m_infoRect.isEmpty());
    const auto dpr = view.devicePixelRatioF();
    const auto color = store.channel(0).color.rgb();
    int trace = 0, covered = 0;
    const QRectF box = view.m_infoRect;
    for (int y = qCeil(box.top() * dpr); y < qFloor(box.bottom() * dpr); ++y) {
        for (int x = qCeil(box.left() * dpr); x < qFloor(box.right() * dpr); ++x) {
            if (plain.pixel(x, y) == color) {
                ++trace;
                if (tagged.pixel(x, y) != color)
                    ++covered;
            }
        }
    }
    QVERIFY2(trace > 30, qPrintable(QString("trace=%1 covered=%2").arg(trace).arg(covered)));
    QVERIFY2(covered > 30, qPrintable(QString("trace=%1 covered=%2").arg(trace).arg(covered)));

    // WaveformTile：平时隐藏，移入中央仍隐藏，移入右上角热区才显示且不与关闭按钮重叠，移出后隐藏
    FrameRateMeter meter(&store);
    WaveformTile tile(QStringLiteral("info"), &store, &window, &meter);
    tile.resize(800, 360);
    tile.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tile));
    auto *tileView = tile.view();
    tileView->setShowAllChannels(true);
    tileView->setManualYRange(-1, 1);
    auto *close = tile.findChild<QToolButton *>(QStringLiteral("closeButton"));
    QVERIFY(close);
    QVERIFY(!tileView->m_infoVisible);

    auto hover = [&tile](const QPoint &pos) {
        QHoverEvent event(QEvent::HoverMove, pos, tile.mapToGlobal(pos), QPoint(-1, -1));
        QCoreApplication::sendEvent(&tile, &event);
    };
    QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(tile.mapToGlobal(QPoint(2, 2))));
    QCoreApplication::sendEvent(&tile, &enter);
    QVERIFY(!tileView->m_infoVisible);

    hover(tile.rect().center());
    QVERIFY(!tileView->m_infoVisible);

    const QRectF hot = tileView->infoHotZone();
    QVERIFY(!hot.isEmpty());
    const QPoint hotInTile = tileView->mapTo(&tile, hot.center().toPoint());
    hover(hotInTile);
    QVERIFY(tileView->m_infoVisible);
    tileView->grab();
    QVERIFY(!tileView->m_infoRect.isEmpty());
    const QPoint closeTopLeft = tileView->mapFrom(&tile, close->geometry().topLeft());
    const QRectF closeInView(closeTopLeft, close->size());
    QVERIFY(!tileView->m_infoRect.intersects(closeInView));

    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&tile, &leave);
    QVERIFY(!tileView->m_infoVisible);
}

// 分层合成结果应与 CPU 直接绘制一致。
void TestReference::gpuLayersMatchCpu()
{
    ChannelStore store(20000);
    QList<QList<float>> samples;
    for (int i = 0; i < 12000; ++i)
        samples.append(QList<float>{float(std::sin(i * 0.01) + 0.2 * std::sin(i * 0.37)), float(std::cos(i * 0.003))});
    store.appendFrames(samples);
    TimeWindow window(&store);
    window.setSize(samples.size()); window.setPaused(true);
    WaveformView view(&store, &window);
    view.setShowAllChannels(true); view.setManualYRange(-1.3, 1.3); view.setInfoVisible(true);
    view.resize(700, 360); view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    const QImage cpu = view.grab().toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);

    const qreal dpr = view.devicePixelRatioF();
    const QSize pixels = cpu.size();
    for (QImage *image : {&view.m_gpuUnder, &view.m_gpuOver}) {
        *image = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
        image->setDevicePixelRatio(dpr);
        image->fill(Qt::transparent);
    }
    view.m_gpuTraces = {};
    {
        QPainter painter(&view.m_gpuUnder);
        view.paintScene(painter, true);
    }
    QVERIFY2(view.m_gpuTraces.valid, "点多时曲线应交给显卡贴");
    // 底层里不该有曲线：曲线只在画布里(上层可能有通道颜色的小标记，不查)
    const QColor blue = store.channel(0).color;
    auto curvePixels = [&](const QImage &image) {
        int n = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (QColor::fromRgba(qUnpremultiply(image.pixel(x, y))).rgb() == blue.rgb()) ++n;
        return n;
    };
    QCOMPARE(curvePixels(view.m_gpuUnder), 0);

    QImage composed(pixels, QImage::Format_ARGB32_Premultiplied);
    composed.setDevicePixelRatio(dpr);
    composed.fill(PlotStyle::background(&view));
    {
        QPainter painter(&composed);
        painter.drawImage(QPointF(0, 0), view.m_gpuUnder);
        painter.setClipRect(view.m_gpuTraces.clip);
        painter.setOpacity(view.m_gpuTraces.opacity);
        painter.drawImage(view.m_gpuTraces.rect, view.m_columnRaster.image());
        painter.setOpacity(1.0);
        painter.setClipping(false);
        painter.drawImage(QPointF(0, 0), view.m_gpuOver);
    }
    int different = 0;
    for (int y = 0; y < pixels.height(); ++y) {
        for (int x = 0; x < pixels.width(); ++x) {
            const QRgb a = cpu.pixel(x, y), b = composed.pixel(x, y);
            if (std::abs(qRed(a) - qRed(b)) > 8 || std::abs(qGreen(a) - qGreen(b)) > 8 || std::abs(qBlue(a) - qBlue(b)) > 8)
                ++different;
        }
    }
    QVERIFY2(different < pixels.width() * pixels.height() / 100,
             qPrintable(QStringLiteral("分层合成跟 CPU 绘制差 %1 个像素").arg(different)));
}

void TestReference::yCursors()
{
    ChannelStore store(1000);
    QList<QList<float>> samples;
    for (int i = 0; i < 1000; ++i)
        samples.append(QList<float>{float(std::sin(i * 0.02))});
    store.appendFrames(samples);
    TimeWindow window(&store);
    window.setSize(1000);
    window.setPaused(true);
    window.setFrameIntervalUs(1000);
    FrameRateMeter meter(&store);
    MenuWaveformTile tile("cursors", &store, &window, &meter);
    auto *view = tile.view();
    view->setShowAllChannels(true);
    view->setManualYRange(-3, 3);
    tile.resize(900, 500);
    tile.show();
    QMenu menu;
    tile.fillContextMenu(&menu);
    QAction *toggle = nullptr;
    for (auto *action : menu.findChildren<QAction *>())
        if (action->text() == QStringLiteral("纵轴游标 A / B"))
            toggle = action;
    QVERIFY(toggle && !toggle->isChecked());
    toggle->trigger();
    view->grab();
    QVERIFY(view->yCursorsShown() && !window.cursorsShown());
    QCOMPARE(view->m_yCursors[0], -1.0);
    QCOMPARE(view->m_yCursors[1], 1.0);
    const double h = view->cursorPanelRect().height();
    QVERIFY(h > 0);
    window.setCursorsShown(true);
    const auto a = window.cursorFrame(TimeWindow::CursorA);
    const auto b = window.cursorFrame(TimeWindow::CursorB);
    view->grab();
    QVERIFY(view->cursorPanelRect().height() > h);
    const auto drag = [&](QPoint from, int y) {
        QTest::mousePress(view, Qt::LeftButton, Qt::NoModifier, from);
        const QPoint to(from.x(), y);
        QTest::mouseMove(view, to);
        QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, to);
        view->grab();
    };
    const int mid = qRound(view->yOfValue(0));
    drag(QPoint(250, qRound(view->yOfValue(1))), mid);
    QCOMPARE(view->m_yCursors[1], view->valueAtY(mid));
    drag(view->m_yCursorTags[0].center().toPoint(), mid);
    QCOMPARE(view->m_yCursors[0], view->m_yCursors[1]);
    drag(view->m_yCursorTags[0].center().toPoint(), mid + 50);
    QTest::keyClick(view, Qt::Key_Up, Qt::ShiftModifier);
    QCOMPARE(view->yOfValue(view->m_yCursors[0]), double(mid + 40));
    QCOMPARE(view->m_yCursors[1], view->valueAtY(mid));
    const auto values = view->m_yCursors;
    view->setManualYRange(1, 2);
    view->grab();
    QVERIFY(view->m_yCursors == values);
    QVERIFY(view->plotRect().contains(view->m_yCursorTags[0]));
    drag(view->m_yCursorTags[1].center().toPoint(), mid);
    QCOMPARE(view->m_yCursors[1], view->valueAtY(mid));
    toggle->trigger();
    QVERIFY(!view->yCursorsShown() && window.cursorsShown());
    QCOMPARE(window.cursorFrame(TimeWindow::CursorA), a);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorB), b);
}

void TestReference::disconnectedTimeAxis()
{
    using Timing = TimeWindow::Timing;
    ChannelStore store(100);
    TimeWindow window(&store);
    window.setSize(10);
    window.setFrameIntervalUs(1000);
    store.beginLiveSession({});
    store.appendFrames({{0}, {3}});
    window.noteReceivedBatch(10.000);
    store.appendFrames({{6}, {9}, {12}, {15}});
    window.noteReceivedBatch(10.004);
    store.appendFrames({{18}, {21}, {24}, {27}});
    window.noteReceivedBatch(10.020);
    window.updateMeasuredRate(500);
    window.stopLiveSession();
    window.setPaused(true);
    window.setCursorsShown(true);
    window.setCursorFrame(TimeWindow::CursorA, 1);
    window.setCursorFrame(TimeWindow::CursorB, 9);
    WaveformView view(&store, &window);
    view.resize(900, 500);
    view.setShowAllChannels(true);
    view.setMouseTracking(true);
    view.show();
    const auto check = [&](double hoverMs, double deltaMs) {
        const auto range = window.currentRange();
        const double x = view.xOfFrame(range, 5);
        const QPoint pos(qRound(x), 270);
        QMouseEvent move(QEvent::MouseMove, pos, view.mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&view, &move);
        QVERIFY(view.m_hovering);
        const auto image = view.grab();
        QVERIFY(!image.isNull());
        QVERIFY(!view.m_xLabels.empty());
        const auto hover = view.frameAtX(range, view.m_hoverPos.x());
        QCOMPARE(hover, 5);
        QCOMPARE(window.timeOfFrame(hover) * 1000, hoverMs);
        const auto a = window.cursorFrame(TimeWindow::CursorA);
        const auto b = window.cursorFrame(TimeWindow::CursorB);
        QCOMPARE(a, 1);
        QCOMPARE(b, 9);
        QCOMPARE((window.timeOfFrame(b) - window.timeOfFrame(a)) * 1000, deltaMs);
    };
    window.setFrameIntervalUs(4000);
    check(20, 32);
    window.setTiming(Timing::Measured);
    check(10, 16);
    window.setTiming(Timing::Received);
    check(5, 20);
    window.setTimestampChannel("CH0", 1000, Timing::Measured);
    check(15, 24);
    window.setTimestampChannel({}, 1000);
    window.setTiming(Timing::Manual);
    check(20, 32);
}

void TestReference::receiveTimeAxis()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    window.setSize(10);
    window.setFrameIntervalUs(1000);
    store.beginLiveSession({});
    store.appendFrames({{0}, {1}});
    window.noteReceivedBatch(10.000);
    store.appendFrames({{2}, {3}, {4}, {5}});
    window.noteReceivedBatch(10.004);
    store.appendFrames({{6}, {7}, {8}, {9}});
    window.noteReceivedBatch(10.020);
    window.setPaused(true);
    window.setTiming(TimeWindow::Timing::Received);
    WaveformView view(&store, &window);
    view.resize(900, 500);
    view.setShowAllChannels(true);
    view.show();
    QVERIFY(!view.grab().isNull());
    const auto range = window.currentRange();
    const double a = view.xOfFrame(range, 1);
    const double b = view.xOfFrame(range, 5);
    const double c = view.xOfFrame(range, 9);
    QVERIFY(b > a);
    QVERIFY(std::abs((c - b) / (b - a) - 4.0) < 1e-6);
    for (int i = 0; i < 10; ++i)
        QCOMPARE(view.frameAtX(range, view.xOfFrame(range, i)), i);
    window.setTiming(TimeWindow::Timing::Manual);
    QCOMPARE(view.xOfFrame(range, 5), (view.xOfFrame(range, 1) + view.xOfFrame(range, 9)) / 2);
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
    for (auto *action : allMenuActions(&menu))  // 在「测量」子菜单里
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
    QCOMPARE(choices->actions().size(), 13);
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
    for (auto *action : allMenuActions(&menu))  // 在「测量」子菜单里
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

// 参考波形也进自动测量(「REF · 名字」一行，按现在的帧量)和游标读数；两边 Δt 不一样按时间换算
void TestReference::referenceMeasuredAndRead()
{
    ChannelStore store(5000);
    store.applyMeta({{QStringLiteral("正弦"), QStringLiteral("V")}});
    QList<QList<float>> rows;
    for (int i = 0; i < 1000; ++i)
        rows.append(QList<float>{float(std::sin(2 * M_PI * i / 100.0))});
    store.appendFrames(rows);
    TimeWindow window(&store);
    window.setSize(1000);
    window.setPaused(true);
    window.setFrameIntervalUs(1000);
    WaveformView view(&store, &window);
    view.resize(900, 500);
    view.setShowAllChannels(true);
    view.setManualYRange(-3, 3);
    view.setMeasurementFields(WaveformView::measurementFieldKeys());
    view.setMeasureShown(true);
    WaveformView::Reference reference;
    reference.names = {QStringLiteral("正弦")};
    reference.units = {QStringLiteral("V")};
    reference.intervalUs = 500;  // 参考每帧 0.5 ms：参考里 50 帧一个周期 = 现在的 25 帧
    reference.data.emplace_back();
    for (int i = 0; i < 2000; ++i)
        reference.data.back().push_back(float(2 * std::sin(2 * M_PI * i / 50.0)));
    reference.anchor = 0;
    view.setReference(reference);
    QVERIFY(std::abs(view.referenceValueAt(0, 0.5) - double(reference.data[0][1])) < 1e-6);  // 现在 0.5 帧 = 参考第 1 帧
    QVERIFY(std::isnan(view.referenceValueAt(0, -1.0)));
    view.show();
    view.grab();
    QTRY_VERIFY(view.measurement(0) && view.measurement(-1));
    const auto ref = *view.measurement(-1);
    QVERIFY2(std::abs(ref.periodFrames - 25.0) < 0.05, qPrintable(QString::number(ref.periodFrames)));
    QVERIFY(std::abs(ref.max - 2.0) < 0.01);
    QVERIFY(std::abs(view.measurement(0)->periodFrames - 100.0) < 0.05);
    const QJsonArray channels = view.measurementReport().value("channels").toArray();
    QCOMPARE(channels.size(), 2);
    QCOMPARE(channels.at(1).toObject().value("name").toString(), QStringLiteral("REF · 正弦"));
    QVERIFY(channels.at(1).toObject().value("reference").toBool());

    // 挪了参考：重新量
    QSignalSpy ready(&view, &WaveformView::measurementsReady);
    window.setFrameIntervalUs(500);  // 现在也 0.5 ms：周期变成 50 帧
    view.alignReferenceToView();
    view.grab();
    QTRY_VERIFY(ready.count() > 0 && view.measurement(-1)
                && std::abs(view.measurement(-1)->periodFrames - 50.0) < 0.05);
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
    auto hover = [&tile](const QPoint &pos) {
        QHoverEvent event(QEvent::HoverMove, pos, tile.mapToGlobal(pos), QPoint(-1, -1));
        QCoreApplication::sendEvent(&tile, &event);
    };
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
        QVERIFY(!close->isVisible());
        hover(close->geometry().center());
        QVERIFY(close->isVisible());
        hover(tile.rect().center());
        QVERIFY(!close->isVisible());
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
    hover(close->geometry().center());
    QVERIFY(close->isVisible());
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
