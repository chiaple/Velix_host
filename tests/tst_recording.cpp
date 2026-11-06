// 录制(.vxrec)和回放：录进去的字节和时间读得回来，回放按原来的间隔放、倍速、循环、坏文件
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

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

QTEST_GUILESS_MAIN(TestRecording)
#include "tst_recording.moc"
