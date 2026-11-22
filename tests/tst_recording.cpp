// 录制(.vxrec)和回放：录进去的字节和时间读得回来，回放按原来的间隔放、倍速、循环、坏文件
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <cmath>
#include <QtEndian>

#include "scripttimeout.h"
#include "comm/customprotocolexamples.h"
#include "comm/recording.h"
#include "comm/recordingframes.h"
#include "comm/replaysource.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "data/scrollclock.h"
#include <algorithm>
#include <vector>
#include "testfunctions.h"

class TestRecording : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void recordAndLoad();
    void recordAndLoadMetadata();
    void decodeFramesForReference();
    void replayFastest();
    void zeroDurationHasNoDisplayClock();
    void replayKeepsTiming();
    void recordedScrollVelocity();
    void replayLoops();
    void replayDoesNotAccumulateConsumerTime();
    void overdueChunksDrainBetweenSlowFrames();
    void receiverCanCloseDuringDrain();
    void finishNoticeCanOpenAnotherRecording();
    void replayResumesSeekFromTargetTime();
    void replayPreservesVirtualTime();
    void truncatedFile();
    void notARecording();
    void markersRemainSeparateFromData();
    void oldVersionsRemainReadable();
    void seekRebuildsDataToEvent();
    void truncatedMarkerKeepsEarlierData();

private:
    QString makeRecording(const QString &name);  // 录三段：0 ms "a"、约 100 ms "bc"、约 200 ms "def"
    QTemporaryDir m_dir;
};

QString TestRecording::makeRecording(const QString &name)
{
    const QString path = m_dir.filePath(name);
    Recorder recorder;
    QString error;
    if (!recorder.start(path, &error))
        return {};
    recorder.record("a");
    QTest::qWait(100);
    recorder.record("bc");
    QTest::qWait(100);
    recorder.record("def");
    recorder.stop();
    return path;
}

void TestRecording::recordAndLoad()
{
    const QString path = makeRecording("load.vxrec");
    QVERIFY(!path.isEmpty());
    QList<Recording::Chunk> chunks;
    QString error;
    QVERIFY(Recording::load(path, &chunks, &error));
    QCOMPARE(chunks.size(), 3);
    QCOMPARE(chunks.at(2).data, QByteArray("def"));
    QVERIFY(chunks.at(1).timeMs >= 90 && chunks.at(1).timeMs < 400);  // 时间大致对
    QVERIFY(chunks.at(2).timeMs > chunks.at(1).timeMs);
}

void TestRecording::recordAndLoadMetadata()
{
    const QString path = m_dir.filePath("metadata.vxrec");
    Recorder recorder;
    QString error;
    QJsonObject metadata{
        {QStringLiteral("virtualChannels"),
         QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("虚拟通道")},
                                {QStringLiteral("unit"), QStringLiteral("V")},
                                {QStringLiteral("color"), QStringLiteral("#3b82f6")},
                                {QStringLiteral("code"), QStringLiteral("function tick(ctx) { return 1; }")}}}}};
    QVERIFY(recorder.start(path, metadata, &error));
    recorder.record("abc");
    recorder.stop();

    QList<Recording::Chunk> chunks;
    QJsonObject loaded;
    QVERIFY(Recording::load(path, &chunks, &error, &loaded));
    QCOMPARE(chunks.size(), 1);
    QCOMPARE(chunks.first().data, QByteArray("abc"));
    QCOMPARE(loaded.value(QStringLiteral("virtualChannels")).toArray().size(), 1);

    ReplaySource source;
    QVERIFY(source.open(path, 0.0, false));
    QCOMPARE(source.metadata().value(QStringLiteral("virtualChannels")).toArray().size(), 1);
}

void TestRecording::zeroDurationHasNoDisplayClock()
{
    Recorder recorder; QString error;
    const auto path = m_dir.filePath("single-packet.vxrec");
    QVERIFY(recorder.start(path, &error)); recorder.record("1\n2\n"); recorder.stop();
    ReplaySource source;
    QVERIFY(source.open(path, 1, true));
    QVERIFY(!source.hasPlaybackTiming()); // 同一时间戳的循环没有可用播放时长，使用原接收位置。
    source.close();
}

void TestRecording::replayFastest()
{
    ReplaySource source;
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QSignalSpy closed(&source, &DataSource::closed);
    QVERIFY(source.open(makeRecording("fast.vxrec"), 0.0, false));  // 0 = 不等
    QVERIFY(closed.wait(2000));  // 放完自己关掉
    QByteArray all;
    for (const QList<QVariant> &args : received)
        all += args.first().toByteArray();
    QCOMPARE(all, QByteArray("abcdef"));
}

void TestRecording::recordedScrollVelocity()
{
    const QString path = qEnvironmentVariable("VELIX_REPLAY_FILE");
    if (path.isEmpty()) QSKIP("设置 VELIX_REPLAY_FILE，按真实录制包验证滚动速度而不是绘图耗时");
    QList<Recording::Chunk> chunks; QString error;
    QVERIFY2(Recording::load(path, &chunks, &error), qPrintable(error));
    QVERIFY(!chunks.isEmpty());
    StreamDecoder decoder;
    ScrollClock clock; clock.reset(0, 0);
    qint64 frames = 0;
    double now = 0;
    connect(&decoder, &StreamDecoder::framesDecoded, this, [&](const QList<QList<float>> &rows) {
        frames += rows.size();
        clock.observe(frames, now, now, 1);
    });
    std::vector<double> raw, smooth;
    double nextPaint = 0, previous = 0, previousRaw = 0;
    qsizetype index = 0;
    while (index < chunks.size()) {
        const quint32 timestamp = chunks[index].timeMs;
        const double time = double(timestamp) - chunks.front().timeMs;
        while (nextPaint < time) {
            const double presented = clock.position(nextPaint);
            QVERIFY(presented >= previous - 1e-6);
            QVERIFY(presented <= frames + 1e-6);
            if (nextPaint >= 3000) {
                raw.push_back((frames - previousRaw) / 8.0);
                smooth.push_back((presented - previous) / 8.0);
            }
            previous = presented; previousRaw = double(frames);
            nextPaint += 8; // 125 Hz，固定间隔采样显示位置，直接量“忽快忽慢”。
        }
        now = time;
        QByteArray batch;
        while (index < chunks.size() && chunks[index].timeMs == timestamp && batch.size() < 65536)
            batch += chunks[index++].data;
        decoder.feed(batch);
    }
    QVERIFY(smooth.size() > 100);
    std::sort(raw.begin(), raw.end()); std::sort(smooth.begin(), smooth.end());
    auto low = [](const auto &v) { return v[v.size()/20]; };
    auto high = [](const auto &v) { return v[v.size()*19/20]; };
    qInfo() << "录制帧数" << frames << "原滚动速度p05/p95(帧/ms)" << low(raw) << high(raw)
        << "显示时钟速度p05/p95" << low(smooth) << high(smooth);
    QVERIFY2(high(smooth) - low(smooth) < (high(raw) - low(raw)) * .15,
        "真实录制的刷新周期速度波动应明显降低，不能只检查平均回放时长");
}

void TestRecording::replayKeepsTiming()
{
    // 先把录制文件做好再开始计时：makeRecording 录的时候自己就要等 200 ms，还要写文件
    // (Windows 上新文件还要过一遍杀毒软件)，这些都不是回放的时间。以前计时包含了它们，Windows 上超过 600 ms 失败过
    const QString path = makeRecording("timing.vxrec");
    QVERIFY(!path.isEmpty());

    ReplaySource source;
    QSignalSpy closed(&source, &DataSource::closed);
    QElapsedTimer clock;
    clock.start();
    QVERIFY(source.open(path, 2.0, false));  // 2 倍速：约 100 ms 放完
    QVERIFY(closed.wait(2000));
    QVERIFY2(clock.elapsed() >= 70 && clock.elapsed() < 600, qPrintable(QString::number(clock.elapsed())));
}

// 精确时间戳，避免测试文件本身受录制时的定时器和机器负载影响。
static bool writeTimedRecording(const QString &path, const QList<quint32> &times)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write("VXREC1\n");
    for (int i = 0; i < times.size(); ++i) {
        const QByteArray data = QByteArray::number(i) + '\n';
        char header[8];
        qToLittleEndian<quint32>(times[i], header);
        qToLittleEndian<quint32>(quint32(data.size()), header + 4);
        file.write(header, 8); file.write(data);
    }
    return file.flush();
}

void TestRecording::replayDoesNotAccumulateConsumerTime()
{
    const auto path = m_dir.filePath("absolute-clock.vxrec");
    QList<quint32> times;
    for (quint32 i = 0; i < 48; ++i) times.append(1000 + i * 10);
    QVERIFY(writeTimedRecording(path, times));
    ReplaySource source;
    QSignalSpy closed(&source, &DataSource::closed);
    QByteArray all;
    QList<double> timestamps;
    qint64 processingNs = 0;
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &data) {
        all += data; timestamps.append(source.timestampSeconds());
        QElapsedTimer work; work.start();
        QThread::msleep(8); // 模拟解码、函数及界面处理，每段耗时必须计入已经过去的播放时间。
        processingNs += work.nsecsElapsed();
    });
    QElapsedTimer clock; clock.start();
    QVERIFY(source.open(path, 1, false));
    // 等待上限放宽：CI 的 Mac 很忙时 msleep(8) 可能睡几十毫秒，48 段加起来会超过 3 秒(v0.9.0 打包时遇到)。
    // 是否多等了由下面按实测处理耗时的检查判断，不靠这个上限
    QVERIFY(closed.wait(30000));
    // Windows 的 sleep 可能按较粗粒度唤醒；处理速度若已低于数据速度，允许按实际处理耗时播放。
    // 但不能在处理耗时之外再累加整段 470 ms，旧实现会多等约 400 ms。
    const qint64 processingMs = (processingNs + 999999) / 1000000;
    const qint64 elapsed = clock.elapsed();
    qInfo() << "回放原始跨度(ms)" << 470 << "处理耗时(ms)" << processingMs << "实际耗时(ms)" << elapsed;
    QVERIFY2(elapsed >= 450 && elapsed < qMax<qint64>(470, processingMs) + 200,
        qPrintable(QString::number(elapsed)));
    QCOMPARE(timestamps.size(), times.size());
    QByteArray expected;
    for (int i = 0; i < times.size(); ++i) {
        expected += QByteArray::number(i) + '\n';
        QCOMPARE(timestamps[i], times[i] / 1000.0); // 不合并不同时间戳，保留虚拟通道的录制时钟。
    }
    QCOMPARE(all, expected);
}

void TestRecording::overdueChunksDrainBetweenSlowFrames()
{
    const auto path = m_dir.filePath("small-packets.vxrec");
    QList<quint32> times;
    for (quint32 t = 0; t < 200; ++t) times.append(t);
    QVERIFY(writeTimedRecording(path, times));
    ReplaySource source;
    int count = 0;
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &) {
        QCOMPARE(source.timestampSeconds(), count / 1000.0);
        ++count;
    });
    QTimer painting;
    painting.setTimerType(Qt::PreciseTimer);
    connect(&painting, &QTimer::timeout, this, [] { QThread::msleep(12); });
    QSignalSpy closed(&source, &DataSource::closed);
    QElapsedTimer clock; clock.start();
    painting.start(6); // 高刷绘制超出预算，事件循环每轮很忙，但解码本身足够快。
    QVERIFY(source.open(path, 1, false));
    QVERIFY(closed.wait(5000)); painting.stop();
    QCOMPARE(count, 200);
    qInfo() << "199 ms 小包录制在繁忙事件循环中耗时(ms)" << clock.elapsed();
    QVERIFY2(clock.elapsed() < 700, qPrintable(QString::number(clock.elapsed())));
}

void TestRecording::receiverCanCloseDuringDrain()
{
    const auto path = m_dir.filePath("close-in-receiver.vxrec");
    QVERIFY(writeTimedRecording(path, {0, 1, 2, 3}));
    ReplaySource source;
    int count = 0;
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &) { ++count; source.close(); });
    QSignalSpy closed(&source, &DataSource::closed);
    QVERIFY(source.open(path, 0, false));
    QVERIFY(closed.wait(1000));
    QTest::qWait(10);
    QCOMPARE(count, 1); QVERIFY(!source.isOpen());
}

void TestRecording::finishNoticeCanOpenAnotherRecording()
{
    const auto first = m_dir.filePath("first-in-notice.vxrec");
    const auto second = m_dir.filePath("second-in-notice.vxrec");
    QVERIFY(writeTimedRecording(first, {0, 1}));
    QVERIFY(writeTimedRecording(second, {0, 1, 2}));
    ReplaySource source; QByteArray bytes; bool reopened = false;
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &data) { bytes += data; });
    connect(&source, &DataSource::notice, this, [&](const QString &) {
        if (reopened) return;
        reopened = true; QVERIFY(source.open(second, 0, false));
    });
    QSignalSpy closed(&source, &DataSource::closed);
    QVERIFY(source.open(first, 0, false));
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 2, 1000);
    QCOMPARE(bytes, QByteArray("0\n1\n0\n1\n2\n"));
}

void TestRecording::replayResumesSeekFromTargetTime()
{
    const auto path = m_dir.filePath("seek-clock.vxrec");
    QVERIFY(writeTimedRecording(path, {1000, 1100, 1300}));
    ReplaySource source;
    QElapsedTimer resumed;
    QByteArray rebuilt, after;
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &bytes) {
        if (source.isSeeking()) rebuilt += bytes;
        else after += bytes;
    });
    connect(&source, &ReplaySource::seekFinished, this, [&](quint32) { resumed.start(); });
    QSignalSpy closed(&source, &DataSource::closed);
    QVERIFY(source.open(path, 1, false));
    QVERIFY(source.seekToMs(1150));
    QVERIFY(closed.wait(2000));
    QCOMPARE(rebuilt, QByteArray("0\n1\n"));
    QCOMPARE(after, QByteArray("2\n"));
    QVERIFY(resumed.isValid());
    QVERIFY2(resumed.elapsed() >= 130 && resumed.elapsed() < 400, qPrintable(QString::number(resumed.elapsed())));
}

void TestRecording::replayLoops()
{
    ReplaySource source;
    QSignalSpy received(&source, &DataSource::bytesReceived);
    QVERIFY(source.open(makeRecording("loop.vxrec"), 10.0, true));
    QTRY_VERIFY_WITH_TIMEOUT(received.size() >= 6, 3000);  // 至少放了两遍
    QVERIFY(source.isOpen());                                // 循环：一直开着
    source.close();
    QVERIFY(!source.isOpen());
}

void TestRecording::replayPreservesVirtualTime()
{
    const QString path = m_dir.filePath("virtual-time.vxrec");
    Recorder recorder;
    QString error;
    QVERIFY(recorder.start(path, QJsonObject{{"virtualTimeOrigin", 3.0}}, &error));
    recorder.record("1\n");
    QTest::qWait(40);
    recorder.record("2\n");
    QTest::qWait(40);
    recorder.record("3\n");
    recorder.stop();
    QList<Recording::Chunk> chunks;
    QVERIFY(Recording::load(path, &chunks, &error));
    for (double speed : {0.0, 2.0}) {
        ChannelStore store(100);
        FunctionManager manager(&store);
        QVERIFY(addSingle(manager, "time", "s", Qt::red, "function tick(ctx) { return ctx.time; }"));
        manager.setInputTimestamp(0.0);
        StreamDecoder decoder;
        ReplaySource source;
        connect(&decoder, &StreamDecoder::framesDecoded, &store, &ChannelStore::appendFrames);
        connect(&decoder, &StreamDecoder::framesDecoded, &manager, &FunctionManager::processFrames);
        connect(&source, &DataSource::bytesReceived, &decoder, [&](const QByteArray &bytes) {
            manager.setInputTimestamp(source.timestampSeconds());
            decoder.feed(bytes);
        });
        QSignalSpy closed(&source, &DataSource::closed);
        QVERIFY(source.open(path, speed, false));
        QVERIFY(closed.wait(2000));
        QCOMPARE(store.totalFrames(), 3);
        for (int i = 0; i < 3; ++i)
            QVERIFY(std::abs(store.valueAt(0, i) - (3.0 + chunks[i].timeMs / 1000.0)) < 1e-6);
    }
}

void TestRecording::truncatedFile()
{
    const QString path = makeRecording("cut.vxrec");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    file.resize(file.size() - 2);  // 最后一段少两个字节，像录制时断电
    file.close();

    QList<Recording::Chunk> chunks;
    QString error;
    QVERIFY(!Recording::load(path, &chunks, &error));
    QCOMPARE(chunks.size(), 2);  // 坏的那段之前的照样读出来
    QVERIFY(!error.isEmpty());

    ReplaySource source;
    QSignalSpy notice(&source, &DataSource::notice);
    QVERIFY(source.open(path, 0.0, false));  // 能放，提示一下
    QVERIFY(!notice.isEmpty());
}

void TestRecording::notARecording()
{
    const QString path = m_dir.filePath("plain.txt");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("hello");
    file.close();

    ReplaySource source;
    QSignalSpy error(&source, &DataSource::errorOccurred);
    QVERIFY(!source.open(path, 1.0, false));
    QCOMPARE(error.size(), 1);
    QVERIFY(!source.isOpen());
}

void TestRecording::markersRemainSeparateFromData()
{
    Recorder recorder;
    QString error;
    const auto path = m_dir.filePath("events.vxrec");
    QVERIFY(recorder.start(path, QJsonObject{{"frameIntervalUs", 1000}}, &error));
    QVERIFY(!recorder.addMarker("  "));
    recorder.record("1\n");
    QVERIFY(recorder.addMarker("开始负载", "manual"));
    QTest::qWait(10);
    recorder.record("2\n");
    QVERIFY(recorder.addMarker("[WARN] 温度偏高", "warning"));
    recorder.stop();
    QVERIFY(!recorder.addMarker("已停止"));
    QList<Recording::Chunk> chunks;
    QList<Recording::Marker> markers;
    QJsonObject metadata;
    QVERIFY(Recording::load(path, &chunks, &error, &metadata, &markers));
    QCOMPARE(chunks.size(), 2);
    QCOMPARE(chunks[0].data + chunks[1].data, QByteArray("1\n2\n"));
    QCOMPARE(markers.size(), 2);
    QCOMPARE(markers[0].text, QStringLiteral("开始负载"));
    QCOMPARE(markers[1].kind, QStringLiteral("warning"));
    QVERIFY(markers[1].timeMs >= markers[0].timeMs);
    QCOMPARE(metadata.value("frameIntervalUs").toDouble(), 1000.0);
}

void TestRecording::oldVersionsRemainReadable()
{
    for (int version : {1, 2}) {
        const auto path = m_dir.filePath(QString("v%1.vxrec").arg(version));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(version == 1 ? "VXREC1\n" : "VXREC2\n");
        char header[8];
        if (version == 2) { qToLittleEndian<quint32>(2, header); file.write(header, 4); file.write("{}"); }
        qToLittleEndian<quint32>(23, header); qToLittleEndian<quint32>(3, header + 4);
        file.write(header, 8); file.write("abc"); file.close();
        QList<Recording::Chunk> chunks; QList<Recording::Marker> events;
        QString error;
        QVERIFY(Recording::load(path, &chunks, &error, nullptr, &events));
        QCOMPARE(chunks.size(), 1); QCOMPARE(chunks[0].data, QByteArray("abc"));
        QCOMPARE(chunks[0].timeMs, quint32(23)); QVERIFY(events.isEmpty());
    }
}

void TestRecording::seekRebuildsDataToEvent()
{
    Recorder recorder; QString error;
    const auto path = m_dir.filePath("seek.vxrec");
    QVERIFY(recorder.start(path, &error));
    recorder.record("1\n"); QTest::qWait(10); recorder.record("2\n");
    QVERIFY(recorder.addMarker("故障点")); QTest::qWait(30); recorder.record("3\n"); recorder.stop();
    ChannelStore store(100); StreamDecoder decoder; ReplaySource source;
    connect(&source, &DataSource::opened, this, [&] { store.clear(); decoder.reset(); });
    connect(&source, &DataSource::bytesReceived, this, [&](const QByteArray &bytes) { decoder.feed(bytes); });
    connect(&decoder, &StreamDecoder::framesDecoded, &store, &ChannelStore::appendFrames);
    QSignalSpy closed(&source, &DataSource::closed);
    QVERIFY(source.open(path, 0, false));
    QVERIFY(closed.wait(2000)); QCOMPARE(store.totalFrames(), qint64(3));
    QCOMPARE(source.markers().size(), 1);
    connect(&source, &ReplaySource::seekFinished, this, [&](quint32) { source.close(); });
    QSignalSpy reached(&source, &ReplaySource::seekFinished);
    QVERIFY(source.seekToMs(source.markers()[0].timeMs));
    QVERIFY(reached.wait(2000));
    QCOMPARE(store.totalFrames(), qint64(2));
    QCOMPARE(store.valueAt(0, 1), 2.0f);
    QVERIFY(!source.isSeeking());
}

void TestRecording::truncatedMarkerKeepsEarlierData()
{
    Recorder recorder; QString error;
    const auto path = m_dir.filePath("bad-event.vxrec");
    QVERIFY(recorder.start(path, &error)); recorder.record("abc");
    QVERIFY(recorder.addMarker("事件")); recorder.stop();
    QFile file(path); QVERIFY(file.open(QIODevice::ReadWrite)); file.resize(file.size() - 2); file.close();
    QList<Recording::Chunk> chunks; QList<Recording::Marker> events;
    QVERIFY(!Recording::load(path, &chunks, &error, nullptr, &events));
    QCOMPARE(chunks.size(), 1); QCOMPARE(chunks.first().data, QByteArray("abc")); QVERIFY(events.isEmpty());
}

QTEST_GUILESS_MAIN(TestRecording)
// 录制文件直接当参考波形：按录制时的协议重新解析出一帧帧数据
void TestRecording::decodeFramesForReference()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    {
        // 自动识别：设备先发 #CH、#DT，再发 FireWater 数字行，中间夹一行文字
        const QString path = dir.filePath("auto.vxrec");
        Recorder recorder;
        QString error;
        QVERIFY2(recorder.start(path, RecordingFrames::protocolMetadata(QStringLiteral("auto"), {}), &error), qPrintable(error));
        recorder.record("#CH Speed[rpm],Iq[A]\n#DT 1ms\n");
        recorder.record("1500,2.5\nhello\n1510,");  // 一行拆在两段里
        recorder.record("2.6\n");
        recorder.stop();
        RecordingFrames::Result result;
        QVERIFY2(RecordingFrames::decode(path, &result, &error), qPrintable(error));
        QCOMPARE(result.frames.size(), 2);
        QCOMPARE(result.frames.at(1), (QList<float>{1510.0f, 2.6f}));
        QCOMPARE(result.channels.size(), 2);
        QCOMPARE(result.channels.at(0).name, QStringLiteral("Speed"));
        QCOMPARE(result.channels.at(1).unit, QStringLiteral("A"));
        QCOMPARE(result.intervalUs, 1000.0);
    }
    {
        // 录制时选的是自定义协议：元数据里带着定义，按它拆，通道名也用定义里的
        const CustomProtocolExamples::Example example = CustomProtocolExamples::all().first();
        const QString path = dir.filePath("custom.vxrec");
        Recorder recorder;
        QString error;
        QJsonObject metadata = RecordingFrames::protocolMetadata(QStringLiteral("custom:x"), example.definition.toJson());
        metadata.insert("frameIntervalUs", 500.0);
        QVERIFY(recorder.start(path, metadata, &error));
        recorder.record(example.sample + example.sample);
        recorder.stop();
        RecordingFrames::Result result;
        QVERIFY2(RecordingFrames::decode(path, &result, &error), qPrintable(error));
        QCOMPARE(result.frames.size(), 2);
        QVERIFY(qAbs(result.frames.at(0).at(0) - example.expected.at(0)) < 1e-3);
        QCOMPARE(result.channels.at(0).name, example.definition.channels().at(0).name);
        QCOMPARE(result.intervalUs, 500.0);
    }
    {
        // 老录制没有协议、也没有 #CH：自动识别，通道名 CH0、CH1
        const QString path = dir.filePath("old.vxrec");
        Recorder recorder;
        QString error;
        QVERIFY(recorder.start(path, &error));
        recorder.record("1,2,3\n4,5,6\n");
        recorder.stop();
        RecordingFrames::Result result;
        QVERIFY2(RecordingFrames::decode(path, &result, &error), qPrintable(error));
        QCOMPARE(result.frames.size(), 2);
        QCOMPARE(result.channels.size(), 3);
        QCOMPARE(result.channels.at(2).name, QStringLiteral("CH2"));
    }
    {
        // 只有文字：说清楚为什么用不了
        const QString path = dir.filePath("text.vxrec");
        Recorder recorder;
        QString error;
        QVERIFY(recorder.start(path, &error));
        recorder.record("hello\nworld\n");
        recorder.stop();
        RecordingFrames::Result result;
        QVERIFY(!RecordingFrames::decode(path, &result, &error));
        QVERIFY(!error.isEmpty());
    }
}

#include "tst_recording.moc"
