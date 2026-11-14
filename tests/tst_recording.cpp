// 录制(.vxrec)和回放：录进去的字节和时间读得回来，回放按原来的间隔放、倍速、循环、坏文件
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <QtEndian>

#include "scripttimeout.h"
#include "comm/recording.h"
#include "comm/replaysource.h"
#include "comm/streamdecoder.h"
#include "data/channelstore.h"
#include "testfunctions.h"

class TestRecording : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void recordAndLoad();
    void recordAndLoadMetadata();
    void replayFastest();
    void replayKeepsTiming();
    void replayLoops();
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
#include "tst_recording.moc"
