#include <QApplication>
#include <QFile>
#include <QImage>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QtTest>
#include <QTimer>
#include <rhi/qshader.h>

#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <set>
#include <vector>

#include "analysis/spectrum.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "data/frameratemeter.h"
#include "data/functionmanager.h"
#include "data/ringbuffer.h"
#include "data/timewindow.h"
#include "scripttimeout.h"
#include "testfunctions.h"
#include "ui/columnraster.h"
#include "ui/heatmaptile.h"
#include "ui/particletile.h"
#include "ui/theme.h"
#include "ui/trajectorytile.h"
#include "ui/waterfalltile.h"
#include "ui/waveformview.h"
#include "ui/xytile.h"

namespace {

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

constexpr double kPi = 3.14159265358979323846;

QByteArray justFloatPacket(const float *values, int channels)
{
    QByteArray bytes(channels * 4, Qt::Uninitialized);
    std::memcpy(bytes.data(), values, size_t(channels) * 4);
    bytes.append("\x00\x00\x80\x7f", 4);
    return bytes;
}

bool hasMultipleColors(const QImage &image)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0)
        return false;
    const QImage converted = image.convertToFormat(QImage::Format_ARGB32);
    const QRgb first = converted.pixel(0, 0);
    for (int y = 0; y < converted.height(); y += std::max(1, converted.height() / 24)) {
        for (int x = 0; x < converted.width(); x += std::max(1, converted.width() / 24)) {
            if (converted.pixel(x, y) != first)
                return true;
        }
    }
    return false;
}

Spectrum::Result naiveComputeSpectrum(const std::vector<float> &samples, double sampleRate)
{
    Spectrum::Result result;
    const size_t n = samples.size();
    if (n < 8 || !(sampleRate > 0.0))
        return result;

    double sum = 0.0;
    size_t valid = 0;
    for (float v : samples) {
        if (std::isfinite(v)) {
            sum += v;
            ++valid;
        }
    }
    if (valid < 8)
        return result;
    const double mean = sum / double(valid);

    size_t size = 1;
    while (size < n)
        size <<= 1;

    std::vector<std::complex<double>> data(size, std::complex<double>(0.0, 0.0));
    double windowSum = 0.0;
    const double step = 2.0 * kPi / double(n);
    for (size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(step * double(i));
        windowSum += w;
        const float v = samples[i];
        data[i] = std::isfinite(v) ? (double(v) - mean) * w : 0.0;
    }

    Spectrum::fft(data);

    result.amplitude.resize(size / 2 + 1);
    for (size_t k = 0; k <= size / 2; ++k) {
        const double scale = (k == 0 || k == size / 2) ? 1.0 : 2.0;
        result.amplitude[k] = float(std::abs(data[k]) * scale / windowSum);
    }
    result.binHz = sampleRate / double(size);
    result.resolutionHz = sampleRate / double(n);
    result.sampleCount = int(n);
    return result;
}

} // namespace

class TestRenderPerf : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        relaxScriptTimeout();
        Theme::apply(*qApp);
    }

    void spectrumRealFftParity();
    void ringBufferStridedAndConstant();
    void streamDecoderFlatFastPathParity();
    void waterfallIncrementalAndHover();
    void trajectoryXYHeatmapParticleRender();
    void waveformShaderAssetsValid();
    void waveformCurveSpansMatchColumnRaster();
    void waveformCpuBaseCacheAndPointsOnly();
};

void TestRenderPerf::spectrumRealFftParity()
{
    const double sampleRate = 10000.0;
    for (const size_t n : {size_t(64), size_t(1000), size_t(1001), size_t(1024), size_t(4096)}) {
        std::vector<float> samples(n);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sampleRate;
            samples[i] = float(2.5 + 1.2 * std::sin(2.0 * kPi * 120.0 * t)
                               + 0.45 * std::cos(2.0 * kPi * 913.0 * t)
                               - 0.25 * std::sin(2.0 * kPi * 3100.0 * t));
        }
        samples[n / 3] = std::numeric_limits<float>::quiet_NaN();

        const Spectrum::Result ref = naiveComputeSpectrum(samples, sampleRate);
        const Spectrum::Result fast1 = Spectrum::compute(samples, sampleRate);
        const Spectrum::Result fast2 = Spectrum::compute(samples, sampleRate);

        QCOMPARE(fast1.sampleCount, ref.sampleCount);
        QCOMPARE(fast1.binHz, ref.binHz);
        QCOMPARE(fast1.resolutionHz, ref.resolutionHz);
        QCOMPARE(fast1.amplitude.size(), ref.amplitude.size());
        QCOMPARE(fast2.amplitude.size(), fast1.amplitude.size());

        for (size_t k = 0; k < ref.amplitude.size(); ++k) {
            QVERIFY2(std::abs(fast1.amplitude[k] - ref.amplitude[k]) < 1e-5f,
                     qPrintable(QStringLiteral("n=%1 bin=%2 fast=%3 ref=%4")
                                    .arg(n)
                                    .arg(k)
                                    .arg(fast1.amplitude[k])
                                    .arg(ref.amplitude[k])));
            QCOMPARE(fast2.amplitude[k], fast1.amplitude[k]);
        }
    }
}

void TestRenderPerf::ringBufferStridedAndConstant()
{
    RingBuffer<float> ref(600);
    RingBuffer<float> fast(600);
    RingBuffer<float> fastStride1(600);
    RingBuffer<float> refStride1(600);

    std::vector<float> interleaved(1600 * 5);
    std::vector<float> contiguous(1600);
    for (int f = 0; f < 1600; ++f) {
        for (int c = 0; c < 5; ++c)
            interleaved[size_t(f * 5 + c)] = float(f * 0.25 + c * 100.0);
        contiguous[size_t(f)] = float(f * 0.5 - 3.0);
    }

    auto verifyMatch = [&](const RingBuffer<float> &a, const RingBuffer<float> &b) {
        QCOMPARE(a.size(), b.size());
        for (qsizetype i = 0; i < b.size(); ++i)
            QCOMPARE(a.at(i), b.at(i));
    };

    const quint64 rev0 = fast.rangeRevision(0, 0);
    for (int f = 0; f < 200; ++f) {
        ref.push(interleaved[size_t(f * 5 + 2)]);
        refStride1.push(contiguous[size_t(f)]);
    }
    fast.pushStrided(interleaved.data() + 2, 200, 5);
    fastStride1.pushStrided(contiguous.data(), 200, 1);
    verifyMatch(fast, ref);
    verifyMatch(fastStride1, refStride1);
    QVERIFY(fast.rangeRevision(0, fast.size()) > rev0);

    const quint64 rev1 = fast.rangeRevision(0, fast.size());
    for (int f = 200; f < 700; ++f) {
        ref.push(interleaved[size_t(f * 5 + 2)]);
        refStride1.push(contiguous[size_t(f)]);
    }
    fast.pushStrided(interleaved.data() + 200 * 5 + 2, 500, 5);
    fastStride1.pushStrided(contiguous.data() + 200, 500, 1);
    QCOMPARE(fast.size(), qsizetype(600));
    verifyMatch(fast, ref);
    verifyMatch(fastStride1, refStride1);
    QVERIFY(fast.rangeRevision(0, fast.size()) > rev1);

    const quint64 rev2 = fast.rangeRevision(0, fast.size());
    for (int f = 700; f < 1600; ++f)
        ref.push(interleaved[size_t(f * 5 + 2)]);
    fast.pushStrided(interleaved.data() + 700 * 5 + 2, 900, 5);
    verifyMatch(fast, ref);
    QVERIFY(fast.rangeRevision(0, fast.size()) > rev2);

    RingBuffer<float> refConst(300);
    RingBuffer<float> fastConst(300);
    for (int f = 0; f < 150; ++f)
        refConst.push(7.5f);
    fastConst.pushConstant(7.5f, 150);
    verifyMatch(fastConst, refConst);

    const quint64 cRev = fastConst.rangeRevision(0, fastConst.size());
    for (int f = 0; f < 450; ++f)
        refConst.push(-2.25f);
    fastConst.pushConstant(-2.25f, 450);
    QCOMPARE(fastConst.size(), qsizetype(300));
    verifyMatch(fastConst, refConst);
    QVERIFY(fastConst.rangeRevision(0, fastConst.size()) > cRev);
}

void TestRenderPerf::streamDecoderFlatFastPathParity()
{
    auto buildStream = []() {
        QByteArray stream;
        stream.append("#CH X,Y,Z,W\n");
        for (int f = 0; f < 2000; ++f) {
            float vals[4] = {std::sin(float(f) * 0.05f),
                             std::cos(float(f) * 0.05f),
                             float(f) * 0.1f,
                             float((f % 17) - 8)};
            if (f == 1234) {
                // 让第一通道浮点字节的低位正好是 'V' (0x56)，确认不会误伤普通图像守卫
                std::uint32_t bits = 0x3f800056u;
                std::memcpy(&vals[0], &bits, 4);
            }
            stream.append(justFloatPacket(vals, 4));
        }
        stream.append("#DT 500us\n");
        for (int f = 2000; f < 2500; ++f) {
            float vals[4] = {float(f), -float(f) * 0.5f, 1.0f, 3.14f};
            stream.append(justFloatPacket(vals, 4));
        }
        return stream;
    };

    const QByteArray payload = buildStream();

    auto runCase = [&](StreamDecoder::Mode mode, bool withFunction) {
        ChannelStore storeLegacy(4000);
        FunctionManager fnLegacy(&storeLegacy);
        StreamDecoder decLegacy;
        decLegacy.setMode(mode);
        QObject::connect(&decLegacy, &StreamDecoder::framesDecoded, &storeLegacy, &ChannelStore::appendFrames);
        QObject::connect(&decLegacy, &StreamDecoder::framesDecoded, &fnLegacy, &FunctionManager::processFrames);
        QObject::connect(&decLegacy, &StreamDecoder::channelInfoReceived, &storeLegacy, &ChannelStore::applyMeta);

        ChannelStore storeFlat(4000);
        FunctionManager fnFlat(&storeFlat);
        StreamDecoder decFlat;
        decFlat.setMode(mode);
        decFlat.setPreferFlatFrames(true);
        QObject::connect(&decFlat, &StreamDecoder::framesDecoded, &storeFlat, &ChannelStore::appendFrames);
        QObject::connect(&decFlat, &StreamDecoder::framesDecoded, &fnFlat, &FunctionManager::processFrames);
        QObject::connect(&decFlat, &StreamDecoder::flatFramesDecoded, &storeFlat, &ChannelStore::appendFlatFrames);
        QObject::connect(&decFlat, &StreamDecoder::flatFramesDecoded, &fnFlat, &FunctionManager::processFlatFrames);
        QObject::connect(&decFlat, &StreamDecoder::channelInfoReceived, &storeFlat, &ChannelStore::applyMeta);

        if (withFunction) {
            QString err;
            QVERIFY2(addSingle(fnLegacy, QStringLiteral("Scaled"), QString(), Qt::cyan,
                               scaledGraph(QStringLiteral("X"), 2.0), &err),
                     qPrintable(err));
            QVERIFY2(addSingle(fnFlat, QStringLiteral("Scaled"), QString(), Qt::cyan,
                               scaledGraph(QStringLiteral("X"), 2.0), &err),
                     qPrintable(err));
        }

        QSignalSpy flatSpy(&decFlat, &StreamDecoder::flatFramesDecoded);
        QSignalSpy legacyReady(&fnLegacy, &FunctionManager::framesReady);
        QSignalSpy flatReady(&fnFlat, &FunctionManager::framesReady);

        // 用非对齐块长度持续喂入，覆盖半帧拼接与锁定后批量 fast-path
        for (qsizetype pos = 0; pos < payload.size(); pos += 73) {
            const qsizetype len = qMin<qsizetype>(73, payload.size() - pos);
            decLegacy.feed(QByteArrayView(payload.constData() + pos, len));
            decFlat.feed(QByteArrayView(payload.constData() + pos, len));
        }

        QVERIFY(flatSpy.count() > 0);
        QCOMPARE(storeFlat.totalFrames(), storeLegacy.totalFrames());
        QCOMPARE(decFlat.stats().unknownBytes, decLegacy.stats().unknownBytes);
        if (mode == StreamDecoder::Mode::JustFloatOnly)
            QCOMPARE(storeFlat.totalFrames(), qint64(2500));
        else
            QVERIFY(storeFlat.totalFrames() > 2400);
        QCOMPARE(storeFlat.count(), storeLegacy.count());
        QCOMPARE(fnFlat.readyFrames(), fnLegacy.readyFrames());
        QVERIFY(legacyReady.count() > 0);
        QVERIFY(flatReady.count() > 0);
        qint64 summedFlatReady = 0;
        for (const QList<QVariant> &args : flatReady)
            summedFlatReady += args.at(1).toInt();
        QCOMPARE(summedFlatReady, fnFlat.readyFrames());

        for (int c = 0; c < storeLegacy.count(); ++c) {
            const auto &chA = storeLegacy.channel(c);
            const auto &chB = storeFlat.channel(c);
            QCOMPARE(chB.name, chA.name);
            QCOMPARE(chB.samples.size(), chA.samples.size());
            for (qsizetype i = 0; i < chA.samples.size(); ++i) {
                const float va = chA.samples.at(i);
                const float vb = chB.samples.at(i);
                if (std::isnan(va))
                    QVERIFY(std::isnan(vb));
                else
                    QCOMPARE(vb, va);
            }
        }
    };

    runCase(StreamDecoder::Mode::Auto, false);
    runCase(StreamDecoder::Mode::Auto, true);
    runCase(StreamDecoder::Mode::JustFloatOnly, false);
    runCase(StreamDecoder::Mode::JustFloatOnly, true);
}

void TestRenderPerf::waterfallIncrementalAndHover()
{
    WaterfallView viewA;
    WaterfallView viewB;
    viewA.resize(340, 220);
    viewB.resize(340, 220);
    viewA.setRange(60.0);
    viewB.setRange(60.0);
    viewA.show();
    viewB.show();
    QApplication::processEvents();

    std::vector<WaterfallView::Row> rows;
    rows.reserve(121);
    for (int r = 0; r < 120; ++r) {
        WaterfallView::Row row;
        row.binHz = 10.0;
        row.msecs = r * 50;
        row.decibels.resize(256);
        for (int k = 0; k < 256; ++k)
            row.decibels[size_t(k)] = (k == 40) ? -10.0f : float(-70.0 + 15.0 * std::sin((r + k) * 0.1));
        rows.push_back(std::move(row));
    }
    WaterfallView::Row loud;
    loud.binHz = 10.0;
    loud.msecs = 120 * 50;
    loud.decibels.resize(256, -65.0f);
    loud.decibels[80] = 5.0f; // 抬高全局最大值，触发整表重算
    rows.push_back(std::move(loud));

    for (int r = 0; r < 120; ++r) {
        viewA.addRow(rows[size_t(r)]);
        if (r == 79 || r == 99 || r == 117 || r == 118 || r == 119)
            (void)viewA.grab();
    }
    for (int r = 0; r < 120; ++r)
        viewB.addRow(rows[size_t(r)]);

    const QImage incBeforePeak = viewA.grab().toImage();
    const QImage refBeforePeak = viewB.grab().toImage();
    QVERIFY(hasMultipleColors(incBeforePeak));
    QCOMPARE(incBeforePeak, refBeforePeak);

    // 新峰值行导致动态范围变宽，应完整重算而不是沿用旧色阶扫描行
    viewA.addRow(rows.back());
    viewB.addRow(rows.back());
    const QImage incAfterPeak = viewA.grab().toImage();
    const QImage refAfterPeak = viewB.grab().toImage();
    QCOMPARE(incAfterPeak, refAfterPeak);

    // 悬停十字准星重绘：应复用缓存瀑布图像且叠加输出完全一致
    QMouseEvent moveA(QEvent::MouseMove, QPointF(160.0, 90.0), QPointF(160.0, 90.0),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QMouseEvent moveB(QEvent::MouseMove, QPointF(160.0, 90.0), QPointF(160.0, 90.0),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&viewA, &moveA);
    QApplication::sendEvent(&viewB, &moveB);
    const QImage hoverA = viewA.grab().toImage();
    const QImage hoverB = viewB.grab().toImage();
    QCOMPARE(hoverA, hoverB);
}

void TestRenderPerf::trajectoryXYHeatmapParticleRender()
{
    constexpr int kFrames = 25000;
    constexpr int kChannels = 4;
    ChannelStore store(kFrames + 5000);
    std::vector<float> flat(size_t(kFrames) * size_t(kChannels));
    for (int f = 0; f < kFrames; ++f) {
        const float phase = float(f) * 0.015f;
        flat[size_t(f * 4 + 0)] = std::cos(phase);
        flat[size_t(f * 4 + 1)] = std::sin(phase * 1.5f);
        flat[size_t(f * 4 + 2)] = std::sin(phase * 0.25f) * 10.0f;
        flat[size_t(f * 4 + 3)] = float((f % 50) - 25);
    }
    // 故意留一帧 NaN 断点以覆盖抽稀断线路径
    flat[size_t(12345 * 4 + 0)] = std::numeric_limits<float>::quiet_NaN();
    flat[size_t(12345 * 4 + 1)] = std::numeric_limits<float>::quiet_NaN();
    store.appendFlatFrames(flat.data(), kFrames, kChannels);

    TimeWindow window(&store);
    window.setSize(kFrames);
    FrameRateMeter rateMeter(&store);

    // 1. 3D Trajectory（>12000 点极值抽稀 + 单遍投影 + 缓存命中）
    TrajectoryTile trajectory(QStringLiteral("Trajectory"), &store, &window, &rateMeter);
    trajectory.resize(480, 360);
    trajectory.show();
    QApplication::processEvents();
    const QImage traj1 = trajectory.grab().toImage();
    const QImage traj2 = trajectory.grab().toImage();
    QVERIFY(hasMultipleColors(traj1));
    QCOMPARE(traj2, traj1);
    if (QWidget *view = trajectory.findChild<QWidget *>(QStringLiteral("trajectoryView"))) {
        QMouseEvent hoverEv(QEvent::MouseMove, QPointF(200.0, 140.0), QPointF(200.0, 140.0),
                            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view, &hoverEv);
        const QImage trajHover = trajectory.grab().toImage();
        QVERIFY(hasMultipleColors(trajHover));
    }

    // 2. XY 散点图（屏幕去重 + 同桶折线合并）
    XYTile xyTile(QStringLiteral("XY"), &store);
    xyTile.resize(400, 320);
    xyTile.show();
    QApplication::processEvents();
    const QImage xyImg = xyTile.grab().toImage();
    QVERIFY(hasMultipleColors(xyImg));

    // 3. 热力图（gap>0 的 drawRects 合批 + gap==0 的 drawImage 合批）
    HeatmapTile heatmap(QStringLiteral("Heatmap"), &store, &window);
    heatmap.resize(480, 260);
    heatmap.show();
    QApplication::processEvents();
    const QImage hmWide1 = heatmap.grab().toImage();
    const QImage hmWide2 = heatmap.grab().toImage();
    QVERIFY(hasMultipleColors(hmWide1));
    QCOMPARE(hmWide2, hmWide1);

    heatmap.resize(220, 30); // rowPitch = (30 - 18) / 4 = 3 < 4 => gap == 0 走 drawImage
    QApplication::processEvents();
    const QImage hmDense = heatmap.grab().toImage();
    QVERIFY(hasMultipleColors(hmDense));

    // 4. 粒子流（showEvent 启动、hideEvent 停止，含快速 sin LUT / xorshift32）
    ParticleTile particle(QStringLiteral("Particles"), &store);
    particle.resize(360, 260);
    const QList<QTimer *> pTimers = particle.findChildren<QTimer *>();
    QVERIFY(!pTimers.isEmpty());
    for (QTimer *timer : pTimers) {
        if (timer->interval() == 16)
            QVERIFY(!timer->isActive());
    }
    particle.show();
    QApplication::processEvents();
    bool sawActiveTimer = false;
    for (QTimer *timer : pTimers) {
        if (timer->interval() == 16 && timer->isActive())
            sawActiveTimer = true;
    }
    QVERIFY(sawActiveTimer);
    QTest::qWait(40);
    const QImage particleImg = particle.grab().toImage();
    QVERIFY(!particleImg.isNull());
    particle.hide();
    QApplication::processEvents();
    for (QTimer *timer : pTimers) {
        if (timer->interval() == 16)
            QVERIFY(!timer->isActive());
    }
}

void TestRenderPerf::waveformShaderAssetsValid()
{
    const char *const shaders[] = {
        ":/shaders/waveformquad.vert.qsb",
        ":/shaders/waveformquad.frag.qsb",
        ":/shaders/waveformresolve.frag.qsb",
        ":/shaders/waveformgrid.vert.qsb",
        ":/shaders/waveformgrid.frag.qsb",
        ":/shaders/waveformcurve.vert.qsb",
        ":/shaders/waveformcurve.frag.qsb",
    };
    for (const char *path : shaders) {
        QFile file{QString::fromLatin1(path)};
        QVERIFY2(file.open(QIODevice::ReadOnly), path);
        const QShader shader = QShader::fromSerialized(file.readAll());
        QVERIFY2(shader.isValid(), path);
    }
}

void TestRenderPerf::waveformCurveSpansMatchColumnRaster()
{
    constexpr int kWidth = 400;
    constexpr int kHeight = 200;
    constexpr qreal kDpr = 2.0;
    constexpr double kLineWidth = 2.0;
    const std::vector<QColor> colors = {
        QColor(0, 140, 255),
        QColor(255, 80, 60),
        QColor(80, 210, 120, 200),
    };
    auto toPixelY = [&](double val, double yLow, double yHigh) {
        return (yHigh - val) * double(kHeight) / (yHigh - yLow);
    };

    // 1. 3 通道（高频正弦、变频 chirp、含 NaN 断线与孤立点）对比 ColumnRaster 与 CurveSpanBuffer::renderCpuReference
    std::vector<std::vector<QPointF>> rawTraces(3);
    for (int i = 0; i <= 4800; ++i) {
        const double x = double(i) * double(kWidth) / 4800.0;
        rawTraces[0].emplace_back(x, 1.5 * std::sin(double(i) * 0.13) * std::cos(double(i) * 0.011));
    }
    for (int i = 0; i <= 1200; ++i) {
        const double x = double(i) * double(kWidth) / 1200.0;
        const double v = (i >= 550 && i <= 580)
            ? std::numeric_limits<double>::quiet_NaN()
            : std::sin(double(i) * 0.004 * double(i) * 0.05) * 1.4;
        rawTraces[1].emplace_back(x, v);
    }
    for (int i = 0; i <= 800; ++i) {
        const double x = double(i) * 0.5;
        double v = -1.0 + 2.0 * (double(i) / 800.0);
        if (i >= 390 && i <= 410 && i != 400)
            v = std::numeric_limits<double>::quiet_NaN();
        if (i == 400)
            v = 0.7;  // 前后断线的孤立单点
        rawTraces[2].emplace_back(x, v);
    }

    auto verifyParity = [&](const CurveSpanBuffer &spans, double yLow, double yHigh) {
        ColumnRaster raster;
        raster.begin(QSize(kWidth, kHeight), kDpr);
        std::vector<QPointF> pxPts;
        for (size_t ch = 0; ch < rawTraces.size(); ++ch) {
            pxPts.clear();
            pxPts.reserve(rawTraces[ch].size());
            for (const QPointF &p : rawTraces[ch])
                pxPts.emplace_back(p.x(), std::isfinite(p.y()) ? toPixelY(p.y(), yLow, yHigh) : p.y());
            raster.drawPolyline(pxPts, colors[ch], kLineWidth);
        }
        const QImage expected = raster.image();
        const QImage actual = spans.renderCpuReference(kHeight, kDpr, colors, yLow, yHigh, kLineWidth);
        QCOMPARE(actual.size(), QSize(kWidth, kHeight));
        QCOMPARE(actual.size(), expected.size());
        int nonZero = 0;
        int maxDiff = 0;
        for (int y = 0; y < kHeight; ++y) {
            const QRgb *er = reinterpret_cast<const QRgb *>(expected.constScanLine(y));
            const QRgb *ar = reinterpret_cast<const QRgb *>(actual.constScanLine(y));
            for (int x = 0; x < kWidth; ++x) {
                if (qAlpha(ar[x]) > 0)
                    ++nonZero;
                maxDiff = std::max(maxDiff, std::abs(qRed(er[x]) - qRed(ar[x])));
                maxDiff = std::max(maxDiff, std::abs(qGreen(er[x]) - qGreen(ar[x])));
                maxDiff = std::max(maxDiff, std::abs(qBlue(er[x]) - qBlue(ar[x])));
                maxDiff = std::max(maxDiff, std::abs(qAlpha(er[x]) - qAlpha(ar[x])));
            }
        }
        QVERIFY2(nonZero > 200, qPrintable(QStringLiteral("rendered pixels=%1").arg(nonZero)));
        QVERIFY2(maxDiff <= 2, qPrintable(QStringLiteral("max per-channel diff=%1").arg(maxDiff)));
    };

    CurveSpanBuffer spans;
    spans.begin(kWidth, 3);
    for (int ch = 0; ch < 3; ++ch)
        spans.drawPolyline(ch, rawTraces[size_t(ch)], kLineWidth);
    verifyParity(spans, -2.0, 2.0);

    // 2. 纵轴动态缩放无需重调 drawPolyline，直接用同一 CurveSpanBuffer 渲染新量程且与 ColumnRaster 一致
    verifyParity(spans, -0.8, 1.2);

    // 3. 持续滚屏触发多次 1.5x 环形缓冲左搬移折叠后，输出与全量重绘完全逐像素一致
    auto sampleAt = [](int ch, qint64 f) -> double {
        if (ch == 2 && (f % 97 == 40))
            return std::numeric_limits<double>::quiet_NaN();
        if (ch == 0)
            return std::sin(double(f) * 0.08);
        if (ch == 1)
            return std::cos(double(f) * 0.03) + 0.3 * std::sin(double(f) * 0.21);
        return 0.6 * std::sin(double(f) * 0.05);
    };
    constexpr double kScaleX = 0.25;  // 4 frames per pixel
    qint64 originFrame = 200;
    auto buildPoints = [&](int ch, qint64 fromF, qint64 toF) {
        std::vector<QPointF> pts;
        pts.reserve(size_t(std::max<qint64>(0, toF - fromF + 1)));
        for (qint64 f = fromF; f <= toF; ++f)
            pts.emplace_back(double(f - originFrame) * kScaleX, sampleAt(ch, f));
        return pts;
    };

    CurveSpanBuffer scrolled;
    scrolled.begin(kWidth, 3);
    for (int ch = 0; ch < 3; ++ch)
        scrolled.drawPolyline(ch, buildPoints(ch, originFrame - 40, originFrame + qint64(kWidth) * 4 + 40), kLineWidth);
    (void)scrolled.takeDirty();

    const int shifts[] = {7, 11, 13, 9};
    for (int step = 0; step < 80; ++step) {
        const int shift = shifts[step % 4];
        originFrame += qint64(shift) * 4;
        const int redrawFrom = kWidth - shift - 12;
        QVERIFY(scrolled.beginScrolled(kWidth, 3, shift, redrawFrom));
        const qint64 fromF = originFrame + qint64(redrawFrom - 16) * 4;
        const qint64 toF = originFrame + qint64(kWidth) * 4 + 40;
        for (int ch = 0; ch < 3; ++ch)
            scrolled.drawPolyline(ch, buildPoints(ch, fromF, toF), kLineWidth);
        QVERIFY(!scrolled.takeDirty().isEmpty());
    }

    CurveSpanBuffer fresh;
    fresh.begin(kWidth, 3);
    for (int ch = 0; ch < 3; ++ch)
        fresh.drawPolyline(ch, buildPoints(ch, originFrame - 40, originFrame + qint64(kWidth) * 4 + 40), kLineWidth);

    const QImage scrolledImg = scrolled.renderCpuReference(kHeight, kDpr, colors, -1.5, 1.5, kLineWidth);
    const QImage freshImg = fresh.renderCpuReference(kHeight, kDpr, colors, -1.5, 1.5, kLineWidth);
    const int skip = int(std::ceil(kLineWidth)) + 1;
    QCOMPARE(scrolledImg.copy(skip, 0, kWidth - skip, kHeight), freshImg.copy(skip, 0, kWidth - skip, kHeight));
}

void TestRenderPerf::waveformCpuBaseCacheAndPointsOnly()
{
    constexpr int kFrames = 20000;
    constexpr int kChannels = 4;
    ChannelStore store(kFrames + 1000);
    std::vector<float> flat(size_t(kFrames) * size_t(kChannels));
    for (int f = 0; f < kFrames; ++f) {
        const float t = float(f) * 0.02f;
        flat[size_t(f * kChannels + 0)] = std::sin(t);
        flat[size_t(f * kChannels + 1)] = std::cos(t * 0.5f) * 0.8f;
        flat[size_t(f * kChannels + 2)] = float((f % 80) - 40) / 40.0f;
        flat[size_t(f * kChannels + 3)] = 0.5f * std::sin(t * 2.7f);
    }
    store.appendFlatFrames(flat.data(), kFrames, kChannels);

    TimeWindow window(&store);
    window.setSize(kFrames);
    window.setPaused(true);

    WaveformView view(&store, &window);
    view.setShowAllChannels(true);
    view.setManualYRange(-1.5, 1.5);
    view.setInfoVisible(false);
    view.setMouseTracking(true);
    view.resize(640, 320);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QApplication::processEvents();
    QEvent initLeave(QEvent::Leave);
    QCoreApplication::sendEvent(&view, &initLeave);

    // 连续静态 grab：预热 + 建缓存与直画视觉一致，命中 m_cpuBaseCache 后像素完全一致
    const QImage img1 = view.grab().toImage();
    const QImage img2 = view.grab().toImage();
    const QImage img3 = view.grab().toImage();
    const QImage img4 = view.grab().toImage();
    QVERIFY(hasMultipleColors(img1));
    QVERIFY(imagesSimilar(img2, img1));
    QVERIFY(imagesSimilar(img3, img1));
    QCOMPARE(img4, img3);

    // 鼠标悬停产生动态十字线，离开后恢复原画面（缓存的静态底图不被污染）
    const QPointF center(view.rect().center());
    QMouseEvent moveEv(QEvent::MouseMove, center, QPointF(view.mapToGlobal(center.toPoint())), Qt::NoButton,
                       Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &moveEv);
    const QImage imgHover = view.grab().toImage();
    QVERIFY(imgHover != img3);

    QEvent leaveEv(QEvent::Leave);
    QCoreApplication::sendEvent(&view, &leaveEv);
    const QImage imgAfter = view.grab().toImage();
    QCOMPARE(imgAfter, img3);

    // 启用高密度点模式（复用 EnvelopeCache::updateBins），输出稳定且与连线模式明显区分
    view.setPointsOnly(true);
    const QImage pts1 = view.grab().toImage();
    const QImage pts2 = view.grab().toImage();
    QVERIFY(hasMultipleColors(pts1));
    QVERIFY(pts1 != img1);
    QVERIFY(imagesSimilar(pts2, pts1));

    view.setPointsOnly(false);
    const QImage restored = view.grab().toImage();
    QVERIFY(imagesSimilar(restored, img1));
}

QTEST_MAIN(TestRenderPerf)
#include "tst_renderperf.moc"
