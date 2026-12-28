// 核心库 velixcore 的单元测试：混合流分离、通道数据中心、频谱计算、自定义指令。
// 运行：构建后执行 ctest，或者直接运行 tst_streamdecoder 这个程序
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <cmath>
#include <cstring>
#include <limits>

#include <QElapsedTimer>

#include "scripttimeout.h"
#include "analysis/spectrum.h"
#include "comm/simulatedsource.h"
#include "comm/streamdecoder.h"
#include "comm/textlineparser.h"
#include "data/channelstore.h"
#include "data/channelprofiles.h"
#include "data/commandstore.h"
#include "data/frameratemeter.h"
#include "data/gridplacement.h"
#include "data/ringbuffer.h"
#include "data/timewindow.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "testfunctions.h"

#include <QJsonArray>

namespace {

// 按 JustFloat 格式打包一帧：N 个小端 float + 00 00 80 7F
QByteArray justFloat(const QList<float> &values)
{
    QByteArray bytes(values.size() * 4, Qt::Uninitialized);
    std::memcpy(bytes.data(), values.constData(), size_t(bytes.size()));
    bytes.append("\x00\x00\x80\x7f", 4);
    return bytes;
}

// 把 framesDecoded 信号收到的所有帧拼成一个列表
QList<QList<float>> collectFrames(const QSignalSpy &spy)
{
    QList<QList<float>> all;
    for (const QList<QVariant> &args : spy)
        all += args.at(0).value<QList<QList<float>>>();
    return all;
}

} // namespace

class TestStreamDecoder : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    // 每个以 private slot 声明的函数都是一个测试用例，QTest 会逐个调用
    void justFloatDetectsChannelCount();
    void frameIntervalLine();
    void dataLinesAlsoShown();
    void garbageLinesHidden();
    void justFloatLocksAfterRepeats();
    void textBetweenFrames();
    void textWithFrameAlignedLength();
    void fireWaterLines();
    void carriageReturnLines();
    void channelInfoLine();
    void bytesSplitAcrossFeeds();
    void garbageIsSkipped();
    void channelCountChangeRelocks();
    void strayFrameKeepsChannelCount();
    void justFloatOnlyIgnoresText();
    void discardPendingKeepsLock();
    void discardPendingDuringTextReceived();
    void idleTextWithoutNewline();
    void idleFlushConfigurable();
    void junkByteDoesNotHoldText();
    void justFloatOnlySkipsLongJunkQuickly();

    void ringBufferWrapsAround();
    void storeAlignsChannels();
    void storeKeepsUserNames();
    void storeKeepsUserUnits();
    void virtualChannelComputes();
    void staticChannels();
    void staticDeviceLifecycle();
    void staticModeSwitch();
    void lateIdleTimerKeepsPartialFrame();
    void damagedDescriptorLinesRejected();
    void framesBeforeDescriptorComeFirst();
    void functionDefinitionRoundTrip();
    void functionManagerWritesMultipleOutputs();
    void functionRemoveKeepsOtherIndices();
    void functionUpdateWithBadCodeKeepsOld();
    void functionSetDefinitionsReplaces();
    void functionReadsDeviceValuesAfterOutputs();
    void functionGeneratesWithoutDevice();
    void functionRestoreKeepsSlots();
    void legacyVirtualChannelsBecomeFunctions();
    void functionRunModes();
    void functionReadsAutomationVariables();
    void functionsWithoutSlotsDontPad();
    void functionRunModeSavedAndInferred();
    void virtualChannelsKeepSlots();
    void virtualChannelsRestoreWithoutDevice();
    void virtualChannelsUseElapsedTime();
    void virtualChannelsUseActualTiming();
    void virtualScriptsAreBounded();
    void virtualScriptErrorsPauseAndRecover();
    void timeWindowFollowsAndPauses();
    void timeWindowZoomAndScroll();
    void timeWindowScrollsBySubFrames();
    void timeWindowResumesSmoothly();
    void storeValueAtFrame();
    void timeWindowCursors();
    void simulatedSourceThroughDecoder();
    void simulatedSourceWithArray();
    void frequencyResponseDemoIsPaired();
    void slowPerformanceSource();
    void performanceSourceThroughDecoder_data();
    void performanceSourceThroughDecoder();
    void gridPlacementFindsFreeSpots();
    void gridPlacementSnapsToNeighbors();
    void terminalPassthroughSkipsFrames();
    void terminalPassthroughKeepsEveryByte();
    void frameRateMeterAverages();

    void spectrumFindsSinePeaks();
    void spectrumHandlesEdgeCases();

    void commandPayloads();
    void commandStoreKeepsIdsAndSaves();
};

void TestStreamDecoder::justFloatDetectsChannelCount()
{
    StreamDecoder decoder;
    QSignalSpy spy(&decoder, &StreamDecoder::framesDecoded);

    decoder.feed(justFloat({1.0f, 2.0f, 3.0f}) + justFloat({4.0f, 5.0f, 6.0f}));

    const auto frames = collectFrames(spy);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames[0], (QList<float>{1.0f, 2.0f, 3.0f}));
    QCOMPARE(frames[1], (QList<float>{4.0f, 5.0f, 6.0f}));
    QCOMPARE(decoder.stats().unknownBytes, 0);
}

void TestStreamDecoder::justFloatLocksAfterRepeats()
{
    StreamDecoder decoder;
    decoder.feed(justFloat({1, 2}) + justFloat({3, 4}));
    QCOMPARE(decoder.lockedChannels(), 0);  // 才出现 2 次，还没锁定
    decoder.feed(justFloat({5, 6}));
    QCOMPARE(decoder.lockedChannels(), 2);
}

// Velix 固件的情况：文字回复夹在波形帧中间
void TestStreamDecoder::textBetweenFrames()
{
    StreamDecoder decoder;
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);

    QByteArray stream;
    for (int i = 0; i < 5; ++i)
        stream += justFloat({float(i), 0.5f, -1.0f});
    stream += "IDENT Rs=0.123 Ls=45uH ok\r\n";
    for (int i = 0; i < 5; ++i)
        stream += justFloat({float(i), 0.5f, -1.0f});
    decoder.feed(stream);

    QCOMPARE(collectFrames(frameSpy).size(), 10);
    QCOMPARE(textSpy.size(), 1);
    QCOMPARE(textSpy[0][0].toString(), QStringLiteral("IDENT Rs=0.123 Ls=45uH ok"));
    QCOMPARE(decoder.stats().unknownBytes, 0);
}

// 文字长度刚好是 4 的倍数时，"文字 + 后面一帧"整体看起来也像一个 JustFloat 帧，
// 必须靠"选最短的"规则把文字先切出来
void TestStreamDecoder::textWithFrameAlignedLength()
{
    StreamDecoder decoder;
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);

    decoder.feed(QByteArray("ok\r\n") + justFloat({1, 2, 3}));

    QCOMPARE(textSpy.size(), 1);
    QCOMPARE(textSpy[0][0].toString(), QStringLiteral("ok"));
    const auto frames = collectFrames(frameSpy);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames[0], (QList<float>{1, 2, 3}));
}

void TestStreamDecoder::fireWaterLines()
{
    StreamDecoder decoder;
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);

    decoder.feed("1.5,2,-3\n"
                 "data: 4, 5\r\n"
                 "LDQ START\r\n");

    const auto frames = collectFrames(frameSpy);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames[0], (QList<float>{1.5f, 2.0f, -3.0f}));
    QCOMPARE(frames[1], (QList<float>{4.0f, 5.0f}));
    QCOMPARE(textSpy.size(), 1);
    QCOMPARE(textSpy[0][0].toString(), QStringLiteral("LDQ START"));
}

// 只用 \r 换行的设备，以及 \r\n 被拆成两批收到
void TestStreamDecoder::carriageReturnLines()
{
    StreamDecoder decoder;
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);

    decoder.feed(QByteArray("OK\rREADY\rdata:1,2\r"));
    decoder.feed(QByteArray("HELLO\r"));          // \r 是这一批最后一个字节：不等下一批
    decoder.feed(QByteArray("\nWORLD\r\nEND\n"));  // 开头的 \n 跟上一批的 \r 是一对，不多出空行

    QStringList lines;
    for (const QList<QVariant> &args : textSpy)
        lines.append(args.at(0).toString());
    QCOMPARE(lines, (QStringList{"OK", "READY", "HELLO", "WORLD", "END"}));
    QCOMPARE(collectFrames(frameSpy), (QList<QList<float>>{{1, 2}}));
    QCOMPARE(decoder.stats().lines, 5);  // 空行不算
    QCOMPARE(decoder.stats().unknownBytes, 0);
}

void TestStreamDecoder::channelInfoLine()
{
    StreamDecoder decoder;
    QSignalSpy spy(&decoder, &StreamDecoder::channelInfoReceived);

    decoder.feed("#CH Ia[A], Speed[rpm], Mode\r\n");

    QCOMPARE(spy.size(), 1);
    const auto channels = spy[0][0].value<QList<ChannelMeta>>();
    QCOMPARE(channels.size(), 3);
    QCOMPARE(channels[0].name, QStringLiteral("Ia"));
    QCOMPARE(channels[0].unit, QStringLiteral("A"));
    QCOMPARE(channels[1].name, QStringLiteral("Speed"));
    QCOMPARE(channels[1].unit, QStringLiteral("rpm"));
    QCOMPARE(channels[2].name, QStringLiteral("Mode"));
    QVERIFY(channels[2].unit.isEmpty());
}

// "#DT 100us"：设备告诉上位机每帧间隔。单位 us / µs / ms / s，不写按 µs；写错了当普通文字显示
void TestStreamDecoder::frameIntervalLine()
{
    const QList<QPair<QString, double>> good = {
        {"100us", 100}, {"100 us", 100}, {"0.5ms", 500}, {"1 MS", 1000}, {"2s", 2e6}, {"250", 250}, {"80µs", 80}, {"0", 0},
    };
    for (const auto &[spec, expected] : good) {
        double us = -1;
        QVERIFY2(TextLineParser::parseInterval(spec, &us), qPrintable(spec));
        QCOMPARE(us, expected);
    }
    for (const QString bad : {"abc", "-5us", "10 min", "", "1e3us", "10us extra"})
        QVERIFY2(!TextLineParser::parseInterval(bad, nullptr), qPrintable(bad));

    StreamDecoder decoder;
    QSignalSpy interval(&decoder, &StreamDecoder::frameIntervalReceived);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    decoder.feed("#DT 100us\r\n#DT abc\r\n");
    QCOMPARE(interval.size(), 1);
    QCOMPARE(interval[0][0].toDouble(), 100.0);
    QCOMPARE(text.size(), 1);  // 写错的那行显示在命令行里
    QCOMPARE(text[0][0].toString(), QStringLiteral("#DT abc"));
}

// 数字行("1.0,0.5"、"Version: 4.1")拆成数据的同时，原文也交给命令行显示、交给流程判断；
// #CH、#DT 也显示。只有文字行算进"未读"(textReceived)
void TestStreamDecoder::dataLinesAlsoShown()
{
    StreamDecoder decoder;
    QSignalSpy shown(&decoder, &StreamDecoder::textDisplayed);
    QSignalSpy data(&decoder, &StreamDecoder::dataLineReceived);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    decoder.feed("#CH Ia[A]\r\n1.0,0.5\r\nVersion: 4.1\r\nhello\r\n");

    QStringList shownLines;
    for (const QList<QVariant> &args : shown)
        shownLines.append(args.at(0).toString());
    QCOMPARE(shownLines, (QStringList{"#CH Ia[A]", "1.0,0.5", "Version: 4.1", "hello"}));
    QCOMPARE(data.size(), 2);
    QCOMPARE(data.at(1).at(0).toString(), QStringLiteral("Version: 4.1"));
    QCOMPARE(text.size(), 1);  // 只有 hello 是普通文字
    QCOMPARE(collectFrames(frames), (QList<QList<float>>{{1.0f, 0.5f}, {4.1f}}));  // 照样拆成数据
}

// 乱码行(凑不成 UTF-8 的字节占四分之一以上)不显示、不算一行，算进「未识别」；
// 正常的英文、中文，以及夹着一个怪字节的长行照常显示
void TestStreamDecoder::garbageLinesHidden()
{
    StreamDecoder decoder;
    QSignalSpy shown(&decoder, &StreamDecoder::textDisplayed);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    decoder.feed("\xff\xfe\xab Z\xcd\n");                      // 乱码
    decoder.feed(QStringLiteral("中文 OK\n").toUtf8());           // 正常
    decoder.feed("temperature is 36.5 degrees \xff today\n");     // 长行里一个怪字节：照常显示
    QStringList lines;
    for (const QList<QVariant> &args : shown)
        lines.append(args.at(0).toString());
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(0), QStringLiteral("中文 OK"));
    QVERIFY(lines.at(1).startsWith(QStringLiteral("temperature")));
    QCOMPARE(text.size(), 2);
    QCOMPARE(decoder.stats().lines, 2);
    QCOMPARE(decoder.stats().unknownBytes, 7);  // 乱码那行的 6 个字节 + 换行

    // 协议选错的样子：「仅文字」收 JustFloat 波形(测试数据)，命令行不应该被乱码刷屏
    StreamDecoder textOnly;
    textOnly.setMode(StreamDecoder::Mode::TextOnly);
    SimulatedSource source;
    connect(&source, &DataSource::bytesReceived, &textOnly, [&textOnly](const QByteArray &data) { textOnly.feed(data); });
    QSignalSpy wrongShown(&textOnly, &StreamDecoder::textDisplayed);
    source.open();
    QTest::qWait(500);
    source.close();
    int garbage = 0;
    for (const QList<QVariant> &args : wrongShown)
        garbage += args.at(0).toString().contains(QChar(QChar::ReplacementCharacter)) ? 1 : 0;
    QVERIFY2(garbage <= 2, qPrintable(QString::number(garbage)));
}

// 串口一次到达的字节数是随机的，一帧可能被拆成好几批
void TestStreamDecoder::bytesSplitAcrossFeeds()
{
    QByteArray stream;
    for (int i = 0; i < 4; ++i)
        stream += justFloat({float(i), 2.0f});
    stream += "hello\r\n";
    stream += justFloat({9.0f, 8.0f});

    StreamDecoder decoder;
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);
    for (char byte : stream)
        decoder.feed(QByteArrayView(&byte, 1));  // 最坏情况：一个字节一个字节地来

    const auto frames = collectFrames(frameSpy);
    QCOMPARE(frames.size(), 5);
    QCOMPARE(frames.last(), (QList<float>{9.0f, 8.0f}));
    QCOMPARE(textSpy.size(), 1);
    QCOMPARE(textSpy[0][0].toString(), QStringLiteral("hello"));
}

// 刚连上时经常从一帧的中间开始收，前面是半截数据
void TestStreamDecoder::garbageIsSkipped()
{
    StreamDecoder decoder;
    QSignalSpy spy(&decoder, &StreamDecoder::framesDecoded);

    QByteArray stream("\x01\x02\x03", 3);
    for (int i = 0; i < 4; ++i)
        stream += justFloat({1, 2, 3});
    decoder.feed(stream);

    // 开头 3 个字节跳过，4 帧一帧不丢
    const auto frames = collectFrames(spy);
    QCOMPARE(frames.size(), 4);
    QCOMPARE(frames.first(), (QList<float>{1, 2, 3}));
    QCOMPARE(decoder.stats().unknownBytes, 3);
}

void TestStreamDecoder::channelCountChangeRelocks()
{
    StreamDecoder decoder;
    QByteArray stream;
    for (int i = 0; i < 3; ++i)
        stream += justFloat({1, 2, 3});
    decoder.feed(stream);
    QCOMPARE(decoder.lockedChannels(), 3);

    stream.clear();
    for (int i = 0; i < 3; ++i)
        stream += justFloat({1, 2, 3, 4, 5});
    decoder.feed(stream);
    QCOMPARE(decoder.lockedChannels(), 5);
}

// 锁定 7 通道以后，夹进一行带控制字节的文字(测试数据回显十六进制命令时就是这样)：
// 文字解析器不认它，解码器逐字节跳过，JustFloat 会把剩下的半截文字和下一帧拼成一个 12 通道的"帧"。
// 这一帧不能交出去，不然通道列表会多出 5 个、波形里冒出 1e22 这种怪值
void TestStreamDecoder::strayFrameKeepsChannelCount()
{
    StreamDecoder decoder;
    QSignalSpy spy(&decoder, &StreamDecoder::framesDecoded);
    const QList<float> values = {1, 2, 3, 4, 5, 6, 7};

    QByteArray stream;
    for (int i = 0; i < 3; ++i)
        stream += justFloat(values);
    // 收到命令：�U 加一个 0x01 控制字节，再加 \r\n
    stream += QByteArray("\xe6\x94\xb6\xe5\x88\xb0\xe5\x91\xbd\xe4\xbb\xa4\xef\xbc\x9a\xef\xbf\xbd" "U\x01\r\n");
    for (int i = 0; i < 4; ++i)
        stream += justFloat(values);
    decoder.feed(stream);

    const auto frames = collectFrames(spy);
    QVERIFY(frames.size() >= 6);  // 夹着垃圾的那一帧可能跟着丢掉，其余都在
    for (const QList<float> &frame : frames)
        QCOMPARE(frame, values);
    QCOMPARE(decoder.lockedChannels(), 7);
    QVERIFY(decoder.stats().unknownBytes > 0);
}

// 传文件前：设备一直发的 "CCC" 没有换行，攒在缓冲区里。扔掉它，但锁定的通道数留着，
// 传完以后波形帧接着正常解，不会因为重新识别把头几帧当成乱码文字
// 没有换行的文字(Bootloader 一直发的 C、提示符 "> ")：停 100 ms 后当成一行交出去
void TestStreamDecoder::idleTextWithoutNewline()
{
    StreamDecoder decoder;
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);

    decoder.feed("CCC");
    QCOMPARE(text.size(), 0);  // 还不知道后面有没有，先不交
    QVERIFY(text.wait(1000));
    QCOMPARE(text.first().at(0).toString(), QString("CCC"));

    // 中间停顿没超过 100 ms：还是一整行
    text.clear();
    decoder.feed("abc");
    QTest::qWait(20);
    decoder.feed("def\r\n");
    QCOMPARE(text.size(), 1);
    QCOMPARE(text.first().at(0).toString(), QString("abcdef"));
    QTest::qWait(StreamDecoder::kIdleFlushMs * 2);
    QCOMPARE(text.size(), 1);  // 后面没有剩下的，不会多出一行

    // 命令行显示：先显示半截(没结束)，后面的字接着同一行，换行才结束。一直发的 C 显示成 "CCC"
    QSignalSpy shown(&decoder, &StreamDecoder::textDisplayed);
    decoder.feed("CC");
    QVERIFY(shown.wait(1000));
    decoder.feed("C");
    QVERIFY(shown.wait(1000));
    decoder.feed("Inverter Driver\r\n");
    decoder.feed("OK");
    QVERIFY(shown.wait(1000));
    decoder.feed("\r\n");  // 单独来的换行：只是把那半截行结束掉
    QCOMPARE(shown.size(), 5);
    QCOMPARE(shown[0], (QList<QVariant>{"CC", false}));
    QCOMPARE(shown[1], (QList<QVariant>{"C", false}));
    QCOMPARE(shown[2], (QList<QVariant>{"Inverter Driver", true}));  // 接在 CCC 后面，这一行结束
    QCOMPARE(shown[3], (QList<QVariant>{"OK", false}));
    QCOMPARE(shown[4], (QList<QVariant>{"", true}));

    // 半截的波形帧不是文字，不交出去
    text.clear();
    decoder.feed(justFloat({1, 2, 3}).left(7));
    QTest::qWait(StreamDecoder::kIdleFlushMs * 2);
    QCOMPARE(text.size(), 0);

    // 只收 JustFloat 时也不交
    StreamDecoder floatsOnly;
    floatsOnly.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy floatText(&floatsOnly, &StreamDecoder::textReceived);
    floatsOnly.feed("CCC");
    QTest::qWait(StreamDecoder::kIdleFlushMs * 2);
    QCOMPARE(floatText.size(), 0);
}

// 「没换行的文字多久先显示」可以改：改长了要等更久，0 = 一直等换行
// 用户实测的 bug：板子复位时 TX 线上冒出一个 0x00，后面紧跟着菜单(不到 260 字节)。
// JustFloat 说"这可能是一帧波形的开头，还没收全"，解码器就停下来等，整个菜单都扣着不显示，
// 等下一次菜单来了凑够一帧最长的长度，上一次的菜单才一下冒出来。
// 数据停了一会儿还没等到帧尾，就不是波形帧(一帧是一口气发完的)：跳过开头认不出的字节，后面的文字照常交出去
void TestStreamDecoder::justFloatOnlySkipsLongJunkQuickly()
{
    // 只认 JustFloat 时收到一大段别的数据(比如图像帧)：一段一段跳过，不是每个字节都往后找一遍帧尾。
    // 跳过去的字节数要跟一个一个跳完全一样，前后的波形帧一帧不少
    QByteArray junk;
    quint32 seed = 5;
    for (int i = 0; i < 200000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        junk.append(char(0x20 + (seed >> 24) % 0x50));  // 不会凑出帧尾 00 00 80 7F
    }
    QByteArray stream;
    for (int i = 0; i < 5; ++i)
        stream += justFloat({float(i), 1.0f, 2.0f});
    stream += junk;
    for (int i = 5; i < 10; ++i)
        stream += justFloat({float(i), 1.0f, 2.0f});

    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy spy(&decoder, &StreamDecoder::framesDecoded);
    QElapsedTimer timer;
    timer.start();
    for (qsizetype i = 0; i < stream.size(); i += 4096)  // 分批到，跟串口一样
        decoder.feed(QByteArrayView(stream).mid(i, 4096));
    const double ms = timer.nsecsElapsed() / 1e6;
    const auto frames = collectFrames(spy);
    // 乱码后面紧跟的第一帧会跟它前面的乱码凑成一个通道数不对的"帧"被丢掉(一个字节一个字节跳也一样)，
    // 其余九帧一帧不少
    QCOMPARE(frames.size(), 9);
    for (int i = 0; i < 9; ++i)
        QCOMPARE(frames[i], (QList<float>{float(i < 5 ? i : i + 1), 1.0f, 2.0f}));
    QCOMPARE(decoder.stats().unknownBytes, junk.size() + 16);
    qInfo() << "只认 JustFloat 跳过" << junk.size() << "字节乱码耗时(ms)" << ms;
    QVERIFY2(ms < 200, "跳过乱码太慢");  // 一个字节一个字节地往后找帧尾时要上百毫秒(慢的机器上更久)

    // 乱码比一帧还短、后面就是帧：跳的时候不能把真帧跳过去
    StreamDecoder near;
    near.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy nearSpy(&near, &StreamDecoder::framesDecoded);
    QByteArray nearStream = junk.left(100);
    for (int i = 0; i < 20; ++i)
        nearStream += justFloat({float(i), 5.0f});
    near.feed(nearStream);
    const auto nearFrames = collectFrames(nearSpy);
    // 第一帧跟它前面的一截乱码凑成了一帧(还没锁定通道数时照样交出去，一个字节一个字节跳也一样)，后面的帧一帧不少
    QCOMPARE(nearFrames.size(), 20);
    for (int i = 1; i < 20; ++i)
        QCOMPARE(nearFrames[i], (QList<float>{float(i), 5.0f}));
}

void TestStreamDecoder::junkByteDoesNotHoldText()
{
    const QByteArray menu = "Inverter Driver\r\n"
                            "INV Bootloader   :v4.1\r\n"
                            "INV HW           :v08020002(Nof)\r\n"
                            "INV Flash CRC    :0x7583\r\n"
                            "INV EEPROM CRC   :0xde14\r\n"
                            "1.Normal               (n)\r\n"
                            "2.INV Flash Upgrade    (f)\r\n"
                            "3.EEPROM Upgrade       (e)\r\n"
                            "> ";
    QVERIFY(menu.size() + 1 < JustFloatParser::kMaxChannels * 4 + 4);  // 比一帧最长的还短：就是会卡住的情况

    StreamDecoder decoder;
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    decoder.feed(QByteArray(1, '\0') + menu);
    // 停一会儿(idleFlushMs)以内：8 行菜单 + 不换行的提示符 ">"，都要出来
    QTRY_COMPARE_WITH_TIMEOUT(text.size(), 9, 1000);
    QCOMPARE(text.first().at(0).toString(), QString("Inverter Driver"));
    QCOMPARE(text.at(7).at(0).toString(), QString("3.EEPROM Upgrade       (e)"));
    QCOMPARE(text.last().at(0).toString(), QString("> "));  // 没换行的提示符原样交出去(后面的空格也在)
    QCOMPARE(decoder.stats().unknownBytes, 1);  // 那个 0x00 计入未识别

    // 「没换行的文字多久先显示」设成 0(一直等换行)：开头的垃圾字节照样会被跳过，有换行的几行照样出来
    StreamDecoder waiting;
    waiting.setIdleFlushMs(0);
    QSignalSpy lines(&waiting, &StreamDecoder::textReceived);
    waiting.feed(QByteArray(1, '\0') + menu);
    QTRY_COMPARE_WITH_TIMEOUT(lines.size(), 8, 1000);  // 提示符 ">" 没换行，等换行才交
    QTest::qWait(StreamDecoder::kIdleFlushMs * 2);
    QCOMPARE(lines.size(), 8);
}

void TestStreamDecoder::idleFlushConfigurable()
{
    StreamDecoder decoder;
    QCOMPARE(decoder.idleFlushMs(), StreamDecoder::kIdleFlushMs);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);

    decoder.setIdleFlushMs(300);
    decoder.feed("CCC");
    QTest::qWait(150);
    QCOMPARE(text.size(), 0);  // 默认的 100 ms 过了，但现在要等 300 ms
    QVERIFY(text.wait(1000));
    QCOMPARE(text.first().at(0).toString(), QString("CCC"));

    // 0：不提前交出去，等到换行才算一行
    text.clear();
    decoder.setIdleFlushMs(0);
    QCOMPARE(decoder.idleFlushMs(), 0);
    decoder.feed("Password:");
    QTest::qWait(StreamDecoder::kIdleFlushMs * 3);
    QCOMPARE(text.size(), 0);
    decoder.feed(" ok\r\n");
    QCOMPARE(text.size(), 1);
    QCOMPARE(text.first().at(0).toString(), QString("Password: ok"));

    // 正在计时的时候改成 0：这次也不交
    text.clear();
    decoder.setIdleFlushMs(100);
    decoder.feed("abc");
    decoder.setIdleFlushMs(0);
    QTest::qWait(250);
    QCOMPARE(text.size(), 0);

    decoder.setIdleFlushMs(-5);  // 负数当 0
    QCOMPARE(decoder.idleFlushMs(), 0);
}

void TestStreamDecoder::discardPendingKeepsLock()
{
    StreamDecoder decoder;
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    const QList<float> values = {1, 2, 3};
    decoder.feed(justFloat(values) + justFloat(values) + justFloat(values));
    QCOMPARE(decoder.lockedChannels(), 3);

    decoder.feed("CCCC");
    decoder.discardPending();
    QCOMPARE(decoder.lockedChannels(), 3);

    decoder.feed(QByteArray("done\r\n") + justFloat(values));
    QCOMPARE(text.size(), 1);
    QCOMPARE(text.first().at(0).toString(), QString("done"));  // 没跟 CCCC 粘在一起
    QCOMPARE(collectFrames(frames).size(), 4);
}

void TestStreamDecoder::discardPendingDuringTextReceived()
{
    StreamDecoder decoder;
    decoder.setTerminalPassthrough(true);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    QSignalSpy terminal(&decoder, &StreamDecoder::terminalBytes);
    connect(&decoder, &StreamDecoder::textReceived, &decoder, [&decoder](const QString &line) {
        if (line == QStringLiteral("ready"))
            decoder.discardPending();  // 模拟流程匹配后同步启动文件传输
    });
    decoder.feed("ready\nCCC");
    QCOMPARE(text.size(), 1);
    QCOMPARE(terminal.size(), 1);
    QCOMPARE(terminal.first().first().toByteArray(), QByteArray("ready\n"));
    decoder.feed("done\n");
    QCOMPARE(text.size(), 2);
    QCOMPARE(text.last().first().toString(), QStringLiteral("done"));
}

void TestStreamDecoder::justFloatOnlyIgnoresText()
{
    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);

    decoder.feed(QByteArray("abc\n") + justFloat({1, 2}) + justFloat({1, 2}) + justFloat({1, 2}));

    // 只认 JustFloat 时不会有文字输出。"abc\n" 正好 4 个字节，会被当成第一帧里的一个 float，
    // 这是 JustFloat 协议本身没有帧头造成的，自动模式下有文字行解析器先把它认出来
    QCOMPARE(textSpy.size(), 0);
    QCOMPARE(decoder.stats().frames, 3);
}

void TestStreamDecoder::ringBufferWrapsAround()
{
    RingBuffer<int> buffer(3);
    for (int i = 1; i <= 5; ++i)
        buffer.push(i);  // 容量 3，最后留下 3 4 5

    QCOMPARE(buffer.size(), 3);
    QCOMPARE(buffer.at(0), 3);
    QCOMPARE(buffer.last(), 5);

    QList<int> seen;
    buffer.forEach(0, 3, [&seen](int value) { seen.append(value); });
    QCOMPARE(seen, (QList<int>{3, 4, 5}));
}

void TestStreamDecoder::storeAlignsChannels()
{
    ChannelStore store(100);
    store.appendFrames({{1.0f}, {2.0f}});  // 先来两帧单通道
    store.appendFrames({{3.0f, 30.0f}});   // 再来一帧双通道

    QCOMPARE(store.count(), 2);
    QCOMPARE(store.bufferedFrames(), 3);
    QCOMPARE(store.channel(1).samples.size(), 3);  // 新通道前面补了 NaN
    QVERIFY(std::isnan(store.channel(1).samples.at(0)));
    QCOMPARE(store.channel(1).samples.last(), 30.0f);
    QCOMPARE(store.channel(1).name, QStringLiteral("CH1"));

    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")}});
    QCOMPARE(store.channel(0).name, QStringLiteral("Ia"));
    QCOMPARE(store.channel(0).unit, QStringLiteral("A"));

    store.clear();  // 清空数据，通道还在
    QCOMPARE(store.count(), 2);
    QCOMPARE(store.bufferedFrames(), 0);
    store.reset();  // 通道也删掉
    QCOMPARE(store.count(), 0);
    QCOMPARE(store.totalFrames(), 0);
}

// 用户改的通道名：比设备给的优先，设备重新发 #CH、换数据源都不盖掉；清空名字就恢复设备给的
void TestStreamDecoder::storeKeepsUserNames()
{
    ChannelStore store(100);
    store.setAlias(2, QStringLiteral("还没有的通道"));  // 通道还没出来也能先记着
    store.appendFrames({{1.0f, 2.0f, 3.0f}});
    QCOMPARE(store.channel(2).name, QStringLiteral("还没有的通道"));

    store.setAlias(0, QStringLiteral("  电流  "));  // 前后空格去掉
    QCOMPARE(store.channel(0).name, QStringLiteral("电流"));
    QCOMPARE(store.channel(0).deviceName, QStringLiteral("CH0"));

    // 设备发 #CH：只改设备给的名字，用户改过的照样显示用户的
    store.applyMeta({{QStringLiteral("Ia"), QString()}, {QStringLiteral("Ib"), QString()}});
    QCOMPARE(store.channel(0).name, QStringLiteral("电流"));
    QCOMPARE(store.channel(0).deviceName, QStringLiteral("Ia"));
    QCOMPARE(store.channel(1).name, QStringLiteral("Ib"));

    store.setAlias(0, QString());  // 清空：恢复设备给的
    QCOMPARE(store.channel(0).name, QStringLiteral("Ia"));

    // 换数据源(reset)：通道删掉，用户改的名字留着，新通道出来就用上
    store.setAlias(1, QStringLiteral("电压"));
    store.reset();
    store.appendFrames({{1.0f, 2.0f}});
    QCOMPARE(store.channel(1).name, QStringLiteral("电压"));
    QCOMPARE(store.channel(0).name, QStringLiteral("CH0"));

    // 存出来再整个换掉(读布局)
    QHash<int, QString> saved = store.aliases();
    QCOMPARE(saved.size(), 2);
    store.setAliases({{0, QStringLiteral("A")}, {-1, QStringLiteral("无效编号不要")}});
    QCOMPARE(store.channel(0).name, QStringLiteral("A"));
    QCOMPARE(store.channel(1).name, QStringLiteral("CH1"));  // 不在新表里的恢复设备给的
    QCOMPARE(store.aliases().size(), 1);
}

// 用户改的单位：比设备/协议给的优先，换数据源也不丢；清空就恢复设备单位
void TestStreamDecoder::storeKeepsUserUnits()
{
    ChannelStore store(100);
    store.setUnit(2, QStringLiteral("rpm"));  // 通道还没出来也能先记着
    store.appendFrames({{1.0f, 2.0f, 3.0f}});
    QCOMPARE(store.channel(2).unit, QStringLiteral("rpm"));

    store.setUnit(0, QStringLiteral("  mA  "));
    QCOMPARE(store.channel(0).unit, QStringLiteral("mA"));

    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")},
                     {QStringLiteral("Ib"), QStringLiteral("V")}});
    QCOMPARE(store.channel(0).unit, QStringLiteral("mA"));       // 用户的优先
    QCOMPARE(store.channel(0).deviceUnit, QStringLiteral("A"));  // 设备原单位留着，方便恢复
    QCOMPARE(store.channel(1).unit, QStringLiteral("V"));

    store.setUnit(0, QString());  // 清空：恢复设备给的
    QCOMPARE(store.channel(0).unit, QStringLiteral("A"));
    QCOMPARE(store.unitOverride(0), QString());

    store.setUnit(1, QStringLiteral("rpm"));
    store.reset();  // 换数据源，用户单位留着
    store.appendFrames({{1.0f, 2.0f}});
    QCOMPARE(store.channel(1).unit, QStringLiteral("rpm"));
    QCOMPARE(store.channel(0).unit, QString());  // 设备还没给单位

    const QHash<int, QString> saved = store.units();
    QCOMPARE(saved.size(), 2);  // 1 和 2 都改过
    store.setUnits({{0, QStringLiteral("A")}, {-1, QStringLiteral("无效编号不要")}});
    QCOMPARE(store.channel(0).unit, QStringLiteral("A"));
    QCOMPARE(store.channel(1).unit, QString());
    QCOMPARE(store.units().size(), 1);
}

// 收的时候丢了字节，说明行少了一截跟下一行拼在一起(下面几行都是实际收到过的)：
// 有乱码、名字里带 '#'、有一项不对，整行都不当说明行，不建通道、不改通道名，只当普通文字显示
void TestStreamDecoder::damagedDescriptorLinesRejected()
{
    StreamDecoder decoder;
    QSignalSpy statics(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy channels(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy ids(&decoder, &StreamDecoder::deviceIdReceived);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    const QByteArray q = QByteArray("#VAL q") + QByteArray("\xe8\xbd", 2) + "=0.5\r\n";            // 半个汉字(q 轴…)
    decoder.feed(q);
    decoder.feed("#VAL 编码器状态#VAL 观测器=1\r\n");                                              // 换行丢了，下一行接了进来
    decoder.feed("#VAL 起转步骤=2,速度环#VAL 电流限制=20\r\n");                                     // 前面一项是好的也不行
    decoder.feed("#CH Ia[A],Ib[A],编码器#VAL x[rpm]\r\n");
    decoder.feed(QByteArray("#ID Velix-") + QByteArray("\xe8", 1) + "\r\n");
    decoder.feed("#ID Velix-老板子#VAL 模式=1\r\n");
    QCOMPARE(statics.size(), 0);
    QCOMPARE(channels.size(), 0);
    QCOMPARE(ids.size(), 0);
    QCOMPARE(texts.size(), 4);  // 照普通文字显示；带乱码的两行本来就当乱码不显示(算进「未识别」)

    // 好的照常认
    decoder.feed("#VAL 起转步骤=2,观测器=1,q轴电流环Ki[0.5V/(A·s)]=0.5\r\n#CH Ia[A],Ib[A]\r\n#ID Velix-老板子\r\n");
    QCOMPARE(statics.size(), 1);
    QCOMPARE(statics.first().at(0).value<QList<ChannelMeta>>().at(2).unit, QStringLiteral("0.5V/(A·s)"));
    QCOMPARE(channels.size(), 1);
    QCOMPARE(ids.size(), 1);
}

// 一批数据里说明行前后都有帧：说明行之前的帧先交出去，再交说明行，再交后面的帧。
// 主窗口靠这个顺序拿 #CH 跟它后面的帧核对路数(切模式时前面还是旧路数)
void TestStreamDecoder::framesBeforeDescriptorComeFirst()
{
    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    QStringList events;
    connect(&decoder, &StreamDecoder::framesDecoded, this, [&](const QList<QList<float>> &frames) {
        events << QStringLiteral("帧x%1(%2路)").arg(frames.size()).arg(frames.first().size());
    });
    connect(&decoder, &StreamDecoder::channelInfoReceived, this, [&](const QList<ChannelMeta> &channels) {
        events << QStringLiteral("#CH(%1个)").arg(channels.size());
    });
    auto frame = [](int n) {
        QByteArray bytes;
        for (int i = 0; i < n; ++i) {
            const float v = float(i);
            bytes.append(reinterpret_cast<const char *>(&v), 4);
        }
        bytes.append("\x00\x00\x80\x7f", 4);
        return bytes;
    };
    decoder.feed(frame(2) + frame(2) + frame(2) + "#CH a,b,c\r\n" + frame(3) + frame(3) + frame(3));
    // 路数变了要连着 3 帧才认(JustFloat 锁定)，所以后面那批只出来最后一帧；要看的是先后顺序
    QCOMPARE(events.size(), 3);
    QCOMPARE(events.at(0), QStringLiteral("帧x3(2路)"));
    QCOMPARE(events.at(1), QStringLiteral("#CH(3个)"));
    QVERIFY2(events.at(2).endsWith(QStringLiteral("(3路)")), qPrintable(events.at(2)));
}

// 界面线程卡住时，停顿定时器会迟到：那不是设备停了，手里半截的波形帧不能当乱码跳过
// (后面的字节还排着队没交过来，接上就是完整的一帧)
void TestStreamDecoder::lateIdleTimerKeepsPartialFrame()
{
    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    auto frame = [](float a, float b) {
        QByteArray bytes;
        bytes.append(reinterpret_cast<const char *>(&a), 4);
        bytes.append(reinterpret_cast<const char *>(&b), 4);
        bytes.append("\x00\x00\x80\x7f", 4);
        return bytes;
    };
    const QByteArray next = frame(3.0f, 4.0f);
    decoder.feed(frame(1.0f, 2.0f) + next.left(5));  // 第二帧只到了一半
    QThread::msleep(300);                             // 界面线程卡住：定时器到点了没法触发
    QCoreApplication::processEvents();                // 卡完先轮到定时器(迟到 200 ms)
    decoder.feed(next.mid(5));                        // 排队的字节这才交过来
    QCOMPARE(decoder.stats().unknownBytes, 0);
    int count = 0;
    for (const QList<QVariant> &signal : frames)
        count += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(count, 2);

    // 真的停了(定时器准时)：照样按停了处理，半截的跳过
    decoder.feed(next.left(5));
    QTest::qWait(StreamDecoder::kIdleFlushMs * 3);
    QCOMPARE(decoder.stats().unknownBytes, 5);
}

// 一路输出的 function(以前的虚拟通道)：JS 用实际通道当前帧的值算出输出，写回 ChannelStore
// 静态通道 #VAL：解码器认出来(仅 JustFloat 模式、波形帧中间也行)，按名字建 / 更新，每帧补记住的值，
// function 能取到，存进布局再按位置放回，标成「上次的值」
void TestStreamDecoder::staticChannels()
{
    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    QSignalSpy statics(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    auto frame = [](float a) {
        QByteArray bytes(reinterpret_cast<const char *>(&a), 4);
        bytes.append("\x00\x00\x80\x7f", 4);
        return bytes;
    };
    decoder.feed(frame(1) + frame(2) + frame(3) + "#VAL 模式=2, 故障码=0x1F ,目标转速[rpm]=1.5e3,\n" + frame(4));
    // 有一项不对整行都不认(照普通文字显示，看得出写错了)：只跳过坏的那项会留下拼错的名字
    decoder.feed("#VAL 好的=1,坏的=abc\n");
    QCOMPARE(statics.size(), 1);
    const auto names = statics.first().at(0).value<QList<ChannelMeta>>();
    const auto values = statics.first().at(1).value<QList<float>>();
    QCOMPARE(names.size(), 3);
    QCOMPARE(names.at(0).name, QStringLiteral("模式"));
    QCOMPARE(names.at(2).name, QStringLiteral("目标转速"));
    QCOMPARE(names.at(2).unit, QStringLiteral("rpm"));
    QCOMPARE(values, (QList<float>{2, 31, 1500}));
    int frameCount = 0;
    for (const QList<QVariant> &signal : frames)
        frameCount += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(frameCount, 4);  // 波形帧一帧不少
    QCOMPARE(texts.size(), 1);
    QCOMPARE(texts.first().first().toString(), QStringLiteral("#VAL 好的=1,坏的=abc"));

    // 数据中心：按名字建，同名更新；没发波形也看得到值；每来一帧补上记住的值
    ChannelStore store(100);
    store.appendFrames({{1.0f}});
    QCOMPARE(store.setStaticValues(names, values), (QStringList{QStringLiteral("模式"), QStringLiteral("故障码"),
                                                               QStringLiteral("目标转速")}));
    QCOMPARE(store.count(), 4);
    QCOMPARE(store.staticChannelCount(), 3);
    QVERIFY(store.channel(1).staticChannel && store.channel(1).virtualChannel);
    QCOMPARE(store.latestValue(1), 2.0f);
    QCOMPARE(store.valueAt(1, 0), 2.0f);  // 最新那一帧也改成了新值
    QVERIFY(store.setStaticValues({{QStringLiteral("模式"), QString()}}, {3.0f}).isEmpty());  // 同名：只更新
    QCOMPARE(store.staticChannelCount(), 3);
    store.appendFrames({{2.0f}, {3.0f}});
    QCOMPARE(store.valueAt(1, 2), 3.0f);
    QCOMPARE(store.valueAt(2, 2), 31.0f);  // 没再发的保持
    QCOMPARE(store.channel(3).unit, QStringLiteral("rpm"));

    // function 的公式里取得到静态通道「模式」
    FunctionManager manager(&store);
    QString error;
    QVERIFY2(addSingle(manager, QStringLiteral("加倍"), QString(), QColor(Qt::red),
                       channelGraph("模式", {graphStep("*", "10"), graphStep("+", "CH0")}), &error),
             qPrintable(error));
    const int output = store.count() - 1;
    store.appendFrames({{5.0f}});
    manager.processFrames({{5.0f}});
    QCOMPARE(store.channel(output).samples.last(), 35.0f);

    // 存进布局再放回：位置不变，值标成「上次的」，设备再发就不是了
    const QJsonArray saved = store.staticChannelsJson();
    QCOMPARE(saved.size(), 3);
    ChannelStore restored(100);
    restored.restoreStaticChannels(saved);
    QCOMPARE(restored.count(), 4);  // 前面补了一个设备通道占位，位置跟原来一样
    QVERIFY(restored.channel(1).staticChannel);
    QVERIFY(restored.channel(1).stale);
    QCOMPARE(restored.latestValue(1), 3.0f);
    restored.setStaticValues({{QStringLiteral("模式"), QString()}}, {4.0f});
    QVERIFY(!restored.channel(1).stale);
    restored.restoreStaticChannels(saved);  // 已经有的不重复建
    QCOMPARE(restored.staticChannelCount(), 3);

    // 名字一直变也不会刷出一大串：最多 kMaxStaticChannels 个
    ChannelStore many(100);
    for (int i = 0; i < ChannelStore::kMaxStaticChannels + 10; ++i)
        many.setStaticValues({{QStringLiteral("v%1").arg(i), QString()}}, {float(i)});
    QCOMPARE(many.staticChannelCount(), ChannelStore::kMaxStaticChannels);
}

void TestStreamDecoder::staticModeSwitch()
{
    ChannelStore store(100);
    StreamDecoder decoder;
    ChannelProfiles profiles;
    profiles.setAll({{"有感", {{}, {}, "Velix-老板子", 2}}, {"无感", {{}, {}, "Velix-老板子-无感", 3}}}, {}, &store);
    connect(&decoder, &StreamDecoder::deviceIdReceived, &store, [&](const QString &id) {
        store.identifyStaticDevice(id);
        profiles.receiveDeviceId(id, &store);
    });
    connect(&decoder, &StreamDecoder::staticValuesReceived, &store, &ChannelStore::setStaticValues);
    store.beginStaticSession("serial");
    profiles.beginConnection(&store);
    decoder.feed("#ID Velix-老板子\r\n#CH Ia[A],Ib[A]\r\n#DT 800us\r\n"
                 "#VAL 状态=2,极对数=7,Rs[Ω]=0.0700,Ls[µH]=200.0\r\n");
    QCOMPARE(profiles.current(), QString("有感"));
    QCOMPARE(store.staticChannelCount(), 4);
    QSignalSpy removed(&store, &ChannelStore::virtualChannelRemoved);
    decoder.feed("#ID Velix-老板子-无感\r\n#CH Ia[A],Ib[A],角度[rad]\r\n#DT 800us\r\n#VAL 状态=3\r\n");
    QCOMPARE(profiles.current(), QString("无感"));
    QCOMPARE(store.staticChannelCount(), 4);
    QCOMPARE(store.latestValue(0), 3.0f);
    QCOMPARE(store.latestValue(1), 7.0f);
    QCOMPARE(store.latestValue(2), 0.07f);
    decoder.feed("#ID Velix-老板子\r\n#VAL 状态=0\r\n");
    QCOMPARE(profiles.current(), QString("有感"));
    QCOMPARE(store.latestValue(0), 0.0f);
    QCOMPARE(store.latestValue(3), 200.0f);
    QCOMPARE(removed.size(), 0);
}

void TestStreamDecoder::staticDeviceLifecycle()
{
    ChannelStore store(100);
    StreamDecoder decoder;
    decoder.setMode(StreamDecoder::Mode::JustFloatOnly);
    connect(&decoder, &StreamDecoder::deviceIdReceived, &store, &ChannelStore::identifyStaticDevice);
    connect(&decoder, &StreamDecoder::staticValuesReceived, &store, &ChannelStore::setStaticValues);
    store.beginStaticSession("port1");
    store.setAlias(0, "波形");
    decoder.feed("#ID boardA\n#VAL 速度[rpm]=20,故障=0\n");
    QCOMPARE(store.staticChannelCount(), 2);
    QCOMPARE(store.channel(0).name, QString("速度"));
    store.appendFrames({{1}});
    QCOMPARE(store.channel(2).name, QString("波形"));
    store.addVirtualChannel("计算", "V", Qt::red);
    store.endStaticSession();
    QVERIFY(store.channel(0).stale);
    QCOMPARE(store.latestValue(0), 20.0f);
    store.beginStaticSession("port1");
    decoder.feed("#ID boardA\n#VAL 速度=30\n#ID boardA\n");
    QVERIFY(!store.channel(0).stale);
    QVERIFY(store.channel(1).stale);
    QCOMPARE(store.channel(0).unit, QString("rpm"));
    QCOMPARE(store.latestValue(0), 30.0f);
    const auto saved = store.staticChannelsJson();
    store.endStaticSession();
    store.beginStaticSession("port1");
    decoder.feed("#VAL 速度=40,温度=25\n#VAL 速度=41\n#ID boardB\n");
    QCOMPARE(store.staticChannelCount(), 2);
    QCOMPARE(store.actualChannelIndex(0), 0);
    QCOMPARE(store.alias(0), QString("波形"));
    QCOMPARE(store.latestValue(0), 1.0f);
    QCOMPARE(store.channel(1).name, QString("计算"));
    QCOMPARE(store.channel(2).name, QString("速度"));
    QVERIFY(store.channel(2).unit.isEmpty());
    QCOMPARE(store.latestValue(2), 41.0f);
    QCOMPARE(store.channel(3).name, QString("温度"));
    decoder.feed("#ID boardC\n");
    QCOMPARE(store.staticChannelCount(), 2);  // 同一条连接切模式
    store.endStaticSession();
    store.beginStaticSession("port1");
    decoder.feed("#ID boardD\n");  // 重新连接后确认换板
    QCOMPARE(store.staticChannelCount(), 0);
    QCOMPARE(store.count(), 2);

    ChannelStore restored(100);
    restored.restoreStaticChannels(saved);
    restored.beginStaticSession("port1");
    restored.identifyStaticDevice("boardA");
    QCOMPARE(restored.staticChannelCount(), 2);
    restored.endStaticSession();
    restored.beginStaticSession("port2");
    QCOMPARE(restored.staticChannelCount(), 0);
    restored.setStaticValues({{"模式", ""}}, {1});
    restored.endStaticSession();
    restored.beginStaticSession("port2");
    QCOMPARE(restored.staticChannelCount(), 1);
    QVERIFY(restored.channel(0).stale);
}

void TestStreamDecoder::virtualChannelComputes()
{
    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("A相"), QStringLiteral("A")}});

    FunctionManager manager(&store);
    QString error;
    const QJsonObject code = scaledGraph("A相", 2);
    QVERIFY2(addSingle(manager, QStringLiteral("两倍"), QStringLiteral("V"),
                       QColor(QStringLiteral("#3b82f6")), code, &error),
             qPrintable(error));
    QCOMPARE(store.count(), 2);
    QVERIFY(store.channel(1).virtualChannel);

    store.appendFrames({{3.0f}});
    manager.processFrames({{3.0f}});
    QCOMPARE(store.channel(1).samples.last(), 6.0f);

    store.appendFrames({{4.0f}});
    manager.processFrames({{4.0f}});
    QCOMPARE(store.channel(1).samples.last(), 8.0f);

    // 改公式：先编译新的，成功才替换；名字和单位也一起更新
    const QJsonObject triple = scaledGraph("A相", 3);
    QVERIFY2(manager.updateFunction(0, singleFunction(QStringLiteral("三倍"), QStringLiteral("V"),
                                                      QColor(QStringLiteral("#22c55e")), triple), &error),
             qPrintable(error));
    QCOMPARE(store.channel(1).name, QStringLiteral("三倍"));
    store.appendFrames({{5.0f}});
    manager.processFrames({{5.0f}});
    QCOMPARE(store.channel(1).samples.last(), 15.0f);

    // 定义能存出来，换一个 ChannelStore / Manager 恢复后继续算
    const QJsonArray definitions = manager.functions();
    QCOMPARE(definitions.size(), 1);
    ChannelStore restoredStore(100);
    restoredStore.applyMeta({{QStringLiteral("A相"), QStringLiteral("A")}});
    FunctionManager restored(&restoredStore);
    restored.setDefinitions(definitions);
    QCOMPARE(restoredStore.count(), 2);
    QVERIFY(restoredStore.channel(1).virtualChannel);
    restoredStore.appendFrames({{7.0f}});
    restored.processFrames({{7.0f}});
    QCOMPARE(restoredStore.channel(1).samples.last(), 21.0f);

    // 新公式有错：保留旧的，返回值失败
    QVERIFY(!manager.updateFunction(0, singleFunction(QStringLiteral("坏代码"), QStringLiteral("V"), QColor(),
                                                      channelGraph("A相", {graphStep("坏")})), &error));
    store.appendFrames({{6.0f}});
    manager.processFrames({{6.0f}});
    QCOMPARE(store.channel(1).samples.last(), 18.0f);
}

void TestStreamDecoder::virtualChannelsKeepSlots()
{
    ChannelStore store(100);
    store.appendFrames({{1}});
    FunctionManager manager(&store);
    QVERIFY(addSingle(manager, "V", "V", Qt::red, scaledGraph("CH1", 2)));
    store.setAlias(1, "virtual alias");
    const QList<QList<float>> frames{{2, 99}, {3, 100}};
    store.appendFrames(frames);
    manager.processFramesAt(frames, 1.0);
    QCOMPARE(store.actualChannelCount(), 2);
    QCOMPARE(store.actualChannelIndex(1), 2);
    QVERIFY(store.channel(1).virtualChannel);
    QCOMPARE(store.valueAt(2, 1), 99.0f);
    QCOMPARE(store.valueAt(1, 1), 198.0f);
    QCOMPARE(store.valueAt(1, 2), 200.0f);
    QVERIFY(std::isnan(store.valueAt(2, 0)));
    store.applyMeta({{"A", "A"}, {"B", "B"}});
    QCOMPARE(store.channel(2).name, QString("B"));
    QCOMPARE(store.channel(1).name, QString("virtual alias"));

    ChannelStore restored(100);
    FunctionManager other(&restored);
    other.setDefinitions(manager.functions());
    QCOMPARE(restored.actualChannelIndex(1), 2);
    QVERIFY(restored.channel(1).virtualChannel);
    restored.appendFrames({{5, 6}});
    other.processFramesAt({{5, 6}}, 2.0);
    QCOMPARE(restored.channel(2).samples.last(), 6.0f);
    QCOMPARE(restored.channel(1).samples.last(), 12.0f);
}

void TestStreamDecoder::virtualChannelsRestoreWithoutDevice()
{
    ChannelStore store(100);
    FunctionManager manager(&store);
    QVERIFY(addSingle(manager, "V", "", Qt::red, constantGraph(42)));
    ChannelStore restored(100);
    FunctionManager other(&restored);
    other.setDefinitions(manager.functions());
    QCOMPARE(restored.count(), 1);
    other.advanceIdleTo(other.currentTime() + 0.1);
    QVERIFY(restored.totalFrames() > 0);
    QCOMPARE(restored.channel(0).samples.last(), 42.0f);
    // 后接设备也不能占掉已绑定的槽位。
    restored.appendFrames({{99}});
    other.processFramesAt({{99}}, other.currentTime() + 0.2);
    QCOMPARE(restored.actualChannelIndex(0), 1);
    QCOMPARE(restored.channel(1).samples.last(), 99.0f);
    QCOMPARE(restored.channel(0).samples.last(), 42.0f);

    // 没有槽位字段的旧布局也能生成信号，首次输入后沿用旧版编号规则(设备通道在前)。
    auto old = manager.functions().first().toObject();
    QJsonArray outputs = old.value("outputs").toArray();
    QJsonObject output = outputs.first().toObject();
    output.remove("storeIndex");
    outputs.replace(0, output);
    old.insert("outputs", outputs);
    old.remove("actualChannelCount");
    ChannelStore legacy(100);
    FunctionManager oldManager(&legacy);
    oldManager.setDefinitions({old});
    QCOMPARE(legacy.count(), 1);
    QVERIFY(oldManager.functions().first().toObject().value("outputs").toArray().first()
                .toObject().value("storeIndex").toInt() < 0);  // 临时位置不存
    legacy.appendFrames({{5}});
    oldManager.processFramesAt({{5}}, 1.0);
    QCOMPARE(legacy.count(), 2);
    QCOMPARE(legacy.actualChannelIndex(0), 0);
    QVERIFY(legacy.channel(1).virtualChannel);
    QCOMPARE(oldManager.functionForOutputChannel(1), 0);
    QCOMPARE(legacy.channel(1).samples.last(), 42.0f);
}

void TestStreamDecoder::virtualChannelsUseElapsedTime()
{
    ChannelStore store(20000);
    FunctionManager manager(&store);
    QVERIFY(addSingle(manager, "time", "s", Qt::red, timeGraph(), nullptr, FunctionDefinition::RunMode::Generate, 10000));
    QVERIFY(addSingle(manager, "other", "", Qt::blue, constantGraph(1), nullptr, FunctionDefinition::RunMode::Generate, 100));
    manager.advanceIdleTo(1.0);
    const auto start = store.totalFrames();
    // 非整数毫秒的唤醒间隔：余数要保留，不能丢小数帧。
    for (int i = 1; i <= 7; ++i)
        manager.advanceIdleTo(1.0 + double(i) / 7);
    QCOMPARE(store.totalFrames() - start, 10000);  // 共用其中最高的采样率
    const float dt = store.valueAt(0, start + 1) - store.valueAt(0, start);
    QVERIFY(std::abs(dt - 0.0001f) < 1e-6f);
    QVERIFY(std::abs(store.channel(0).samples.last() - 2.0f) < 0.0002f);

    ChannelStore slowStore(200);
    FunctionManager slowManager(&slowStore);
    QVERIFY(addSingle(slowManager, "slow", "s", Qt::red, timeGraph(), nullptr, FunctionDefinition::RunMode::Generate, 100));
    slowManager.advanceIdleTo(10.0);
    QCOMPARE(slowStore.totalFrames(), 100); // 长时间挂起后只补最后一秒
    // 网格起点是创建通道的时刻，最后一帧与目标时间的差应小于一个采样周期。
    QVERIFY(slowStore.channel(0).samples.last() <= 10.0f);
    QVERIFY(slowStore.channel(0).samples.last() > 9.99f);
}

void TestStreamDecoder::virtualChannelsUseActualTiming()
{
    ChannelStore store(100);
    FunctionManager manager(&store);
    QVERIFY(addSingle(manager, "time", "s", Qt::red, timeGraph()));
    // 时间对时间求导：dt 按测得的帧率(1 / rate)算，帧率对时正好是 1
    QVERIFY(addSingle(manager, "rate", "", Qt::blue, timeGraph({graphStep("derivative")})));
    store.appendFrames({{1}});
    manager.processFramesAt({{1}}, 0.0);
    QCOMPARE(store.channel(1).samples.last(), 0.0f); // 第一批帧率未知(求导从 0 开始)
    for (int i = 1; i <= 5; ++i) {
        store.appendFrames({{1}});
        manager.processFramesAt({{1}}, i * 0.1);
    }
    QCOMPARE(store.channel(0).samples.last(), 0.5f);
    QCOMPARE(store.channel(1).samples.last(), 1.0f);  // 测得 10 Hz：dt = 0.1 s
    store.appendFrames({{1}, {2}});
    manager.processFramesAt({{1}, {2}}, 0.7);
    QVERIFY(std::abs(store.valueAt(0, 6) - 0.6f) < 1e-6f);
    QVERIFY(std::abs(store.valueAt(0, 7) - 0.7f) < 1e-6f);
    // 进入生成模式时不能把整个实际接收阶段的时间再加一遍。
    manager.advanceIdleTo(0.9);
    QVERIFY(store.channel(0).samples.last() <= 0.9f);
}

void TestStreamDecoder::virtualScriptsAreBounded()
{
    // 编译不过：不新建，也不留通道；错误写明第几步、什么问题
    ChannelStore store(100);
    FunctionManager manager(&store);
    QString error;
    QVERIFY(!addSingle(manager, "unknown", "", Qt::red, constantGraph(1, {graphStep("+", "1"), graphStep("nofunc")}), &error));
    QVERIFY2(error.contains(QStringLiteral("第 2 步")) && error.contains(QStringLiteral("nofunc")), qPrintable(error));
    QVERIFY(!addSingle(manager, "window", "", Qt::red, constantGraph(1, {graphStep("rms", "n")}), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!manager.addFunction(retiredFunction("javascript", "function tick(ctx) { return 1; }"), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(store.count(), 0);
    QVERIFY(addSingle(manager, "healthy", "", Qt::green, constantGraph(42)));
    store.appendFrames({{1}});
    manager.processFramesAt({{1}}, 1.0);
    QCOMPARE(store.channel(0).samples.last(), 42.0f);
}

void TestStreamDecoder::virtualScriptErrorsPauseAndRecover()
{
    ChannelStore store(100);
    FunctionManager manager(&store);
    QSignalSpy errors(&manager, &FunctionManager::functionStateChanged);
    // 读布局时编译不过的照样留着：出错暂停，通道不消失、绑定不错位
    manager.setDefinitions({singleFunction("broken", "", Qt::red, constantGraph(1, {graphStep("+", "1"), graphStep("坏")})).toJson()});
    QVERIFY(manager.functionError(0).contains(QStringLiteral("第 2 步")));
    QVERIFY(store.channel(0).virtualChannel);
    QCOMPARE(manager.functionForOutputChannel(0), 0);
    store.appendFrames({{1}});
    manager.processFramesAt({{1}}, 0.1);
    QCOMPARE(store.channel(0).samples.last(), store.channel(0).samples.last());  // 不出值也不崩
    QVERIFY(manager.updateFunction(0, singleFunction("fixed", "", Qt::red, counterGraph())));
    QVERIFY(manager.functionError(0).isEmpty());
    QVERIFY(!errors.isEmpty());  // 恢复正常时也通知
    store.appendFrames({{1}});
    manager.processFramesAt({{1}}, 1.0);
    QCOMPARE(store.channel(0).samples.last(), 1.0f);
    QVERIFY(manager.restartFunction(0));
    store.appendFrames({{1}});
    manager.processFramesAt({{1}}, 1.1);
    QCOMPARE(store.channel(0).samples.last(), 1.0f); // 重启后状态从头开始

    // 以前手写的 JavaScript / 公式：读进来停用，原代码留着，暂停并说明要改写
    QJsonObject legacy = manager.functions().at(0).toObject();
    legacy.remove(QStringLiteral("kind"));
    legacy.remove(QStringLiteral("graph"));
    legacy.insert(QStringLiteral("code"), QStringLiteral("function tick(ctx) { return 1; }"));
    manager.setDefinitions({legacy});
    QVERIFY2(manager.functionError(0).contains(QStringLiteral("已停用")), qPrintable(manager.functionError(0)));
    QVERIFY(manager.definition(0).kind == FunctionDefinition::Kind::Retired);
    QCOMPARE(manager.definition(0).code, QStringLiteral("function tick(ctx) { return 1; }"));
    QCOMPARE(manager.functionCount(), 1);  // 定义留着，用户改写后就能运行
    // 存出去再读回来：还是停用，代码不变
    const QJsonArray again = manager.functions();
    manager.setDefinitions(again);
    QVERIFY(manager.definition(0).kind == FunctionDefinition::Kind::Retired);
    QCOMPARE(manager.definition(0).code, QStringLiteral("function tick(ctx) { return 1; }"));
}


void TestStreamDecoder::functionDefinitionRoundTrip()
{
    FunctionDefinition def = passFunction(QStringLiteral("Clarke"), {QStringLiteral("Ia"), QStringLiteral("1")},
                                          {QStringLiteral("Iα"), QStringLiteral("Iβ")});
    def.id = QStringLiteral("clarke");
    def.outputs[1].unit = QStringLiteral("A");
    def.enabled = false;
    def.sampleRate = 2000;

    FunctionDefinition loaded;
    QString error;
    QVERIFY2(FunctionDefinition::fromJson(def.toJson(), &loaded, &error), qPrintable(error));
    QCOMPARE(loaded.id, def.id);
    QCOMPARE(loaded.name, def.name);
    QCOMPARE(loaded.outputs.size(), 2);
    QCOMPARE(loaded.outputs.at(1).key, QStringLiteral("value2"));
    QCOMPARE(loaded.outputs.at(1).unit, QStringLiteral("A"));
    QCOMPARE(loaded.enabled, false);
    QCOMPARE(loaded.sampleRate, 2000);
    QVERIFY(loaded.kind == FunctionDefinition::Kind::Plugin);
    QCOMPARE(loaded.pluginInputs, def.pluginInputs);

    // 内置运算：图形原样读回，只有一路输出
    const FunctionDefinition graph = singleFunction(QStringLiteral("两倍"), QStringLiteral("V"), Qt::red, scaledGraph("Ia", 2));
    QVERIFY(FunctionDefinition::fromJson(graph.toJson(), &loaded));
    QVERIFY(loaded.kind == FunctionDefinition::Kind::Graph);
    QCOMPARE(loaded.graph, graph.graph);

    const FunctionDefinition legacy = FunctionDefinition::fromLegacyVirtualChannel(
        QJsonObject{{QStringLiteral("name"), QStringLiteral("电压")},
                    {QStringLiteral("unit"), QStringLiteral("V")},
                    {QStringLiteral("color"), QStringLiteral("#3b82f6")},
                    {QStringLiteral("code"), QStringLiteral("function tick(ctx) { return 1; }")}});
    QCOMPARE(legacy.outputs.size(), 1);
    QCOMPARE(legacy.outputs.first().key, QStringLiteral("value"));
    QCOMPARE(legacy.outputs.first().name, QStringLiteral("电压"));
    QVERIFY(legacy.kind == FunctionDefinition::Kind::Retired);  // 老版本虚拟通道手写的 JavaScript：停用

    const QJsonArray migrated = FunctionDefinition::migrateLegacyVirtualChannels(
        QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("旧通道")},
                               {QStringLiteral("code"), QStringLiteral("function tick(ctx) { return 1; }")}}});
    QCOMPARE(migrated.size(), 1);
    QCOMPARE(migrated.first().toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("旧通道"));
}

void TestStreamDecoder::functionManagerWritesMultipleOutputs()
{
    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")},
                     {QStringLiteral("Ib"), QStringLiteral("A")}});
    FunctionManager manager(&store);
    FunctionDefinition def = passFunction(QStringLiteral("Clarke"), {QStringLiteral("Ia"), QStringLiteral("Ib")},
                                          {QStringLiteral("Iα"), QStringLiteral("Iβ")});
    QString error;
    QVERIFY2(manager.addFunction(def, &error), qPrintable(error));
    QCOMPARE(store.count(), 4);

    const QList<QList<float>> frames{{3.0f, 4.0f}};
    store.appendFrames(frames);
    manager.processFramesAt(frames, 0.0);
    QCOMPARE(store.channel(2).samples.last(), 3.0f);
    QCOMPARE(store.channel(3).samples.last(), 4.0f);
    QCOMPARE(manager.functionForOutputChannel(2), 0);

    // 编辑：换成一个输出；删除后输出通道也清掉
    FunctionDefinition single = singleFunction(QStringLiteral("单输出"), {}, QColor(),
                                               channelGraph("Ia", {graphStep("+", "1")}));
    single.id = def.id;
    QVERIFY2(manager.updateFunction(0, single, &error), qPrintable(error));
    QCOMPARE(manager.functionCount(), 1);
    QCOMPARE(manager.definition(0).outputs.size(), 1);
    QVERIFY(manager.removeFunction(0));
    QCOMPARE(manager.functionCount(), 0);
    QCOMPARE(manager.functionForOutputChannel(2), -1);
}

void TestStreamDecoder::timeWindowFollowsAndPauses()
{
    ChannelStore store(100);  // 缓冲区只存 100 帧
    TimeWindow window(&store);
    window.setSize(20);

    auto appendFrames = [&store](int n) {
        QList<QList<float>> frames;
        for (int i = 0; i < n; ++i)
            frames.append(QList<float>{float(i)});  // 写明类型：光写 {…} 编译器分不清是一个元素还是一个列表
        store.appendFrames(frames);
    };

    appendFrames(50);
    TimeWindow::Range range = window.currentRange();
    QCOMPARE(range.count, 20);  // 跟着最新的 20 帧
    QCOMPARE(range.first, 30);
    QCOMPARE(range.firstFrameNumber, 30);

    window.setPaused(true);
    appendFrames(10);  // 暂停后又来了 10 帧
    range = window.currentRange();
    QCOMPARE(range.firstFrameNumber, 30);  // 画面不动
    QCOMPARE(range.count, 20);

    appendFrames(100);  // 暂停那段数据已经被新数据覆盖了
    QCOMPARE(window.currentRange().count, 0);

    window.setPaused(false);
    QTRY_VERIFY(!window.isTransitioning());  // 继续后滑回最新
    range = window.currentRange();
    QCOMPARE(range.firstFrameNumber, 160 - 20);
}

// 左右拖动可以挪不到一帧：零头记在 fraction 里，累加够一帧再进位；翻到最老的数据就停住、不留零头
void TestStreamDecoder::timeWindowScrollsBySubFrames()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    QList<QList<float>> frames;
    for (int i = 0; i < 80; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    window.setSize(20);

    window.scrollByFrames(0.4);  // 没暂停：不动
    QCOMPARE(window.currentRange().fraction, 0.0);

    window.setPaused(true);
    window.scrollByFrames(0.4);
    QCOMPARE(window.currentRange().scrolledBack, 0);
    QVERIFY(std::abs(window.currentRange().fraction - 0.4) < 1e-9);
    window.scrollByFrames(0.4);
    window.scrollByFrames(0.4);  // 一共 1.2 帧
    QCOMPARE(window.currentRange().scrolledBack, 1);
    QVERIFY(std::abs(window.currentRange().fraction - 0.2) < 1e-9);
    QCOMPARE(window.currentRange().firstFrameNumber, 59);
    window.scrollByFrames(-0.5);  // 往回拖：借位
    QCOMPARE(window.currentRange().scrolledBack, 0);
    QVERIFY(std::abs(window.currentRange().fraction - 0.7) < 1e-9);
    window.scrollByFrames(-5.0);  // 拖过最新：停在 0
    QCOMPARE(window.currentRange().scrolledBack, 0);
    QCOMPARE(window.currentRange().fraction, 0.0);

    window.scrollByFrames(1000.5);  // 翻到最老的数据：停住，不留零头(前面没有帧可画了)
    QCOMPARE(window.currentRange().scrolledBack, 60);
    QCOMPARE(window.currentRange().fraction, 0.0);

    window.scrollByFrames(-10.3);
    QVERIFY(window.currentRange().fraction > 0.0);
    window.setScrollBack(5);  // 时间轴滑块按整帧跳：零头清掉
    QCOMPARE(window.currentRange().fraction, 0.0);
    window.scrollByFrames(0.5);
    window.setPaused(false);  // 继续：滑回最新，滑完零头也没了
    QTRY_VERIFY(!window.isTransitioning());
    QCOMPARE(window.currentRange().fraction, 0.0);
}

// 继续时不一下跳过去：离最新 3 屏以内滑过去(先快后慢，0.3 秒)；离得更远直接到最新，曲线淡入；
// 滑到一半又暂停，停在当时看到的位置
void TestStreamDecoder::timeWindowResumesSmoothly()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    QList<QList<float>> frames;
    for (int i = 0; i < 800; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);
    window.setSize(20);

    window.setPaused(true);
    window.scrollBy(30);  // 1.5 屏：滑
    window.setPaused(false);
    QVERIFY(!window.isPaused());
    QVERIFY(window.isTransitioning());
    QCOMPARE(window.transitionOpacity(), 1.0);
    QVERIFY(window.currentRange().firstFrameNumber < 780);  // 刚开始还没到最新
    QSignalSpy steps(&window, &TimeWindow::transitionStep);
    QTRY_VERIFY(!window.isTransitioning());
    QVERIFY(steps.size() >= 3);  // 中间一直在发重画
    QCOMPARE(window.currentRange().firstFrameNumber, 780);
    QCOMPARE(window.currentRange().fraction, 0.0);

    window.setPaused(true);
    window.scrollBy(500);  // 25 屏：太远，先放到离最新 2 屏的地方再滑过去，同时淡入
    window.setPaused(false);
    const qint64 start = window.currentRange().firstFrameNumber;
    QVERIFY(start >= 780 - 2 * 20 - 1 && start < 780);  // 不是从 25 屏外滑，也不是直接到最新
    QVERIFY(window.transitionOpacity() < 1.0);
    QTRY_VERIFY(!window.isTransitioning());
    QCOMPARE(window.currentRange().firstFrameNumber, 780);
    QCOMPARE(window.transitionOpacity(), 1.0);

    // 滑到一半又暂停：停在现在看到的位置
    window.setPaused(true);
    window.scrollBy(40);
    window.setPaused(false);
    QTest::qWait(60);
    const qint64 midway = window.currentRange().firstFrameNumber;
    window.setPaused(true);
    QVERIFY(!window.isTransitioning());
    QVERIFY(qAbs(window.currentRange().firstFrameNumber - midway) <= 2);
    QVERIFY(window.currentRange().firstFrameNumber < 780);
}

void TestStreamDecoder::timeWindowZoomAndScroll()
{
    ChannelStore store(100);
    TimeWindow window(&store);
    QList<QList<float>> frames;
    for (int i = 0; i < 80; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);  // 编号 0 ~ 79

    window.setSize(5);
    QCOMPARE(window.size(), TimeWindow::kMinSize);  // 放大有下限
    window.setSize(100000);
    QCOMPARE(window.size(), 100);                   // 缩小不超过缓冲区容量

    window.setSize(20);
    window.scrollBy(10);  // 没暂停，翻不了
    QCOMPARE(window.currentRange().firstFrameNumber, 60);

    window.setPaused(true);
    window.scrollBy(10);  // 往前翻 10 帧
    QCOMPARE(window.currentRange().firstFrameNumber, 50);
    QCOMPARE(window.currentRange().scrolledBack, 10);

    window.scrollBy(1000);  // 翻过头：停在最老的数据
    QCOMPARE(window.currentRange().firstFrameNumber, 0);
    QCOMPARE(window.currentRange().scrolledBack, 60);

    window.scrollBy(-15);  // 翻过头之后往回翻，马上就动(没有把 1000 攒起来)
    QCOMPARE(window.currentRange().firstFrameNumber, 15);

    window.setPaused(false);  // 继续：滑回最新
    QTRY_COMPARE(window.currentRange().firstFrameNumber, 60);
    QCOMPARE(window.currentRange().scrolledBack, 0);

    // 时间轴滑块：直接跳到某个位置
    QCOMPARE(window.maxScrollBack(), 60);  // 80 帧数据、窗口 20 帧，最多往回 60 帧
    window.setScrollBack(30);              // 没暂停，跳不了
    QCOMPARE(window.currentRange().scrolledBack, 0);
    window.setPaused(true);
    window.setScrollBack(30);
    QCOMPARE(window.currentRange().firstFrameNumber, 30);
    window.setScrollBack(999);             // 超出：停在最老的数据
    QCOMPARE(window.currentRange().firstFrameNumber, 0);
    window.setScrollBack(-5);              // 负数：停在最新
    QCOMPARE(window.currentRange().firstFrameNumber, 60);
}

// 测试数据源生成的字节流，交给解码器后应该干干净净地分成通道描述、波形帧、文字
void TestStreamDecoder::storeValueAtFrame()
{
    ChannelStore store(10);  // 只存 10 帧
    QList<QList<float>> frames;
    for (int i = 0; i < 25; ++i)
        frames.append(QList<float>{float(i), float(i * 10)});
    store.appendFrames(frames);  // 编号 0 ~ 24，缓冲区里只剩 15 ~ 24

    QCOMPARE(store.valueAt(0, 15), 15.0f);
    QCOMPARE(store.valueAt(1, 24), 240.0f);
    QVERIFY(std::isnan(store.valueAt(0, 14)));  // 已经被挤出去了
    QVERIFY(std::isnan(store.valueAt(0, 25)));  // 还没收到
    QVERIFY(std::isnan(store.valueAt(2, 20)));  // 没有这个通道
    QVERIFY(std::isnan(store.valueAt(-1, 20)));
}

void TestStreamDecoder::timeWindowCursors()
{
    ChannelStore store(1000);
    TimeWindow window(&store);
    QList<QList<float>> frames;
    for (int i = 0; i < 300; ++i)
        frames.append(QList<float>{float(i)});
    store.appendFrames(frames);  // 编号 0 ~ 299
    window.setSize(90);          // 画面是 210 ~ 299

    QSignalSpy changed(&window, &TimeWindow::changed);
    window.setCursorsShown(true);
    QVERIFY(window.cursorsShown());
    QVERIFY(window.isPaused());  // 还在滚动时打开：先暂停
    QCOMPARE(window.cursorFrame(TimeWindow::CursorA), 240);  // 画面的 1/3
    QCOMPARE(window.cursorFrame(TimeWindow::CursorB), 270);  // 画面的 2/3
    QVERIFY(changed.count() > 0);

    window.setCursorFrame(TimeWindow::CursorA, 100);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorA), 100);
    window.setCursorFrame(TimeWindow::CursorB, 5000);  // 还没收到的帧：停在最新的一帧
    QCOMPARE(window.cursorFrame(TimeWindow::CursorB), 299);
    window.setCursorFrame(TimeWindow::CursorA, -7);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorA), 0);

    // 游标跟着数据走：往回翻，帧编号不变
    window.scrollBy(50);
    QCOMPARE(window.cursorFrame(TimeWindow::CursorB), 299);

    changed.clear();
    window.setCursorFrame(TimeWindow::CursorB, 299);  // 没变：不发信号
    QCOMPARE(changed.count(), 0);

    window.setCursorsShown(false);
    QVERIFY(!window.cursorsShown());
    QVERIFY(window.isPaused());  // 关掉游标不自动继续，用户可能还要接着看
}

// 勾了温度阵列：多 48 路 T1-1 ~ T6-8(°C)，一共 64 路，温度在合理范围
void TestStreamDecoder::simulatedSourceWithArray()
{
    SimulatedSource source;
    source.setArrayEnabled(true);
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, [&decoder](const QByteArray &data) { decoder.feed(data); });
    QSignalSpy infoSpy(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    source.open();
    QTest::qWait(200);
    QCOMPARE(infoSpy.size(), 1);
    const QList<ChannelMeta> channels = infoSpy[0][0].value<QList<ChannelMeta>>();
    QCOMPARE(channels.size(), 64);
    QCOMPARE(channels.at(16).name, QStringLiteral("T1-1"));
    QCOMPARE(channels.at(16).unit, QStringLiteral("°C"));
    QCOMPARE(channels.at(63).name, QStringLiteral("T6-8"));
    const auto frames = collectFrames(frameSpy);
    QVERIFY(!frames.isEmpty());
    QCOMPARE(frames.first().size(), 64);
    for (int i = 16; i < 64; ++i)
        QVERIFY(frames.first().at(i) > 20.0f && frames.first().at(i) < 90.0f);
}

void TestStreamDecoder::slowPerformanceSource()
{
    SimulatedSource source;
    source.setPerformanceTest(true, 1, 8);
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, [&](const QByteArray &data) { decoder.feed(data); });
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy intervals(&decoder, &StreamDecoder::frameIntervalReceived);
    QElapsedTimer clock;
    clock.start();
    source.open();
    for (int n = 1; n <= 3; ++n) {
        QTRY_COMPARE_WITH_TIMEOUT(collectFrames(frames).size(), n, 1800);
        QVERIFY(clock.elapsed() >= n * 1000 - 5);
    }
    source.close();
    QCOMPARE(intervals.size(), 1);
    QCOMPARE(intervals.first().first().toDouble(), 1000000.0);
    const auto rows = collectFrames(frames);
    QCOMPARE(rows[0].size(), 8);
    QVERIFY(rows[0][2] < rows[1][2] && rows[1][2] < rows[2][2]);
}

void TestStreamDecoder::performanceSourceThroughDecoder_data()
{
    QTest::addColumn<int>("rate");
    QTest::addColumn<int>("count");
    QTest::newRow("single-slow") << 100 << 1;
    QTest::newRow("default") << 5000 << 8;
    QTest::newRow("fractional-interval") << 12345 << 32;
    QTest::newRow("maximum") << 20000 << 64;
}

void TestStreamDecoder::performanceSourceThroughDecoder()
{
    QFETCH(int, rate);
    QFETCH(int, count);
    SimulatedSource source;
    source.setPerformanceTest(true, rate, count);
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, [&](const QByteArray &data) { decoder.feed(data); });
    QSignalSpy info(&decoder, &StreamDecoder::channelInfoReceived), frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy intervals(&decoder, &StreamDecoder::frameIntervalReceived);
    // 等到收够 50 ms 的帧为止：以前固定只等 100 ms，慢机器上(macOS 打包)定时器第一拍来得晚，每秒 100 帧时不够 5 帧
    source.open();
    QTRY_VERIFY_WITH_TIMEOUT(collectFrames(frames).size() >= rate / 20, 3000);
    source.close();
    QCOMPARE(info.size(), 1);
    const auto channels = info[0][0].value<QList<ChannelMeta>>();
    QCOMPARE(channels.size(), count);
    QCOMPARE(channels[0].name, QStringLiteral("阶跃 1"));
    if (count >= 8) QCOMPARE(channels[7].name, QStringLiteral("密集跳变 2"));
    QCOMPARE(intervals.size(), 1);
    QVERIFY(std::abs(intervals[0][0].toDouble() - 1e6 / rate) < 1e-7);
    const auto rows = collectFrames(frames);
    QVERIFY(rows.size() >= rate / 20);
    for (qsizetype i = 0; i < rows.size(); ++i) {
        QCOMPARE(rows[i].size(), count);
        for (int c = 0; c < count; ++c)
            QCOMPARE(rows[i][c], SimulatedSource::performanceSample(i, c, rate));
    }
    QCOMPARE(decoder.stats().unknownBytes, 0);
    QVERIFY(SimulatedSource::performanceSample(1250, 1, 5000) == 10000.f);
    QVERIFY(std::abs(SimulatedSource::performanceSample(10001, 2, 5000)) <= 10);
    QVERIFY(std::abs(SimulatedSource::performanceSample(20000 + 178, 2, 5000)) > 9000);
    QCOMPARE(SimulatedSource::performanceSample(178, 2, 5000),
             SimulatedSource::performanceSample(40000 + 178, 2, 5000));
    source.setPerformanceTest(true, 0, 1000);
    QCOMPARE(source.frameRate(), 1);
    QVERIFY(source.description().contains(QStringLiteral("64")));
}

void TestStreamDecoder::frequencyResponseDemoIsPaired()
{
    SimulatedSource source; source.setFrequencyResponseEnabled(true);
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, [&](const QByteArray &bytes) { decoder.feed(bytes); });
    QSignalSpy info(&decoder, &StreamDecoder::channelInfoReceived), frames(&decoder, &StreamDecoder::framesDecoded);
    // 等到收够帧再关，不按固定时间等：CI 的 Mac 慢，100 ms 里定时器跑不满(v0.9.0 打包时失败)
    source.open(); QTRY_VERIFY_WITH_TIMEOUT(collectFrames(frames).size() >= 50, 5000); source.close();
    QCOMPARE(info.size(), 1);
    QCOMPARE(info[0][0].value<QList<ChannelMeta>>()[0].name, QStringLiteral("频响输入"));
    const auto rows = collectFrames(frames);
    double previous = 0;
    for (const auto &row : rows) { previous = 0.9 * previous + 0.1 * row[0]; QVERIFY(std::abs(row[1] - previous) < 1e-7); }
}

void TestStreamDecoder::simulatedSourceThroughDecoder()
{
    SimulatedSource source;
    StreamDecoder decoder;
    connect(&source, &DataSource::bytesReceived, &decoder, [&decoder](const QByteArray &data) {
        decoder.feed(data);
    });
    QSignalSpy infoSpy(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy frameSpy(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy textSpy(&decoder, &StreamDecoder::textReceived);

    source.open();
    QVERIFY(source.isOpen());
    QTest::qWait(200);  // 让事件循环跑 200 ms，定时器才会触发

    QCOMPARE(infoSpy.size(), 1);
    const QList<ChannelMeta> channels = infoSpy[0][0].value<QList<ChannelMeta>>();
    QCOMPARE(channels.size(), 16);
    QCOMPARE(channels.at(13).name, QStringLiteral("状态"));
    QCOMPARE(channels.at(14).name, QStringLiteral("风 X"));
    QCOMPARE(channels.at(15).unit, QStringLiteral("m/s"));
    QCOMPARE(channels.at(7).name, QStringLiteral("横滚"));
    QCOMPARE(channels.at(10).name, QStringLiteral("A相"));
    QCOMPARE(channels.at(12).unit, QStringLiteral("A"));
    QCOMPARE(channels.at(7).unit, QStringLiteral("°"));
    QCOMPARE(channels.at(8).name, QStringLiteral("俯仰"));
    QCOMPARE(channels.at(9).name, QStringLiteral("航向"));
    const auto frames = collectFrames(frameSpy);
    QVERIFY(frames.size() > 100);  // 每秒 1000 帧，200 ms 应该有 200 帧左右
    QCOMPARE(frames.first().size(), 16);
    QCOMPARE(frames.first().at(13), 0.0f);  // 开头 2 秒是「停机」
    QVERIFY(textSpy.size() >= 1);           // 状态一开始就发一行「状态：停机」
    QVERIFY(std::abs(frames.first().at(10)) <= 11.0f);  // 三相电流峰值 10 A
    // 姿态三路在合理范围：横滚 ±55°、俯仰 ±28°、航向 0~360°
    QVERIFY(frames.first().at(7) >= -56.0f && frames.first().at(7) <= 56.0f);
    QVERIFY(frames.first().at(8) >= -29.0f && frames.first().at(8) <= 29.0f);
    QVERIFY(frames.first().at(9) >= 0.0f && frames.first().at(9) < 360.0f);
    QCOMPARE(decoder.stats().unknownBytes, 0);

    // 发命令，下一批数据里回显。等到出现为止(最多 2 秒)：慢机器(macOS 打包机忙的时候)上 60 ms 不一定够
    auto echoed = [&textSpy](const QString &line) {
        for (const QList<QVariant> &args : textSpy)
            if (args.at(0).toString() == line) return true;
        return false;
    };
    source.write("PING\r\n");
    QTRY_VERIFY_WITH_TIMEOUT(echoed(QStringLiteral("收到命令：PING")), 2000);

    // 不是文字的命令按十六进制回显
    source.write(QByteArray("\xAA\x55\x01", 3));
    QTRY_VERIFY_WITH_TIMEOUT(echoed(QStringLiteral("收到命令(十六进制)：AA 55 01")), 2000);

    source.close();
    QVERIFY(!source.isOpen());
}

void TestStreamDecoder::gridPlacementFindsFreeSpots()
{
    using namespace GridPlacement;
    constexpr int kColumns = 12;

    // 空网格：放在左上角
    QCOMPARE(findFreeSpot(QSize(12, 6), {}, kColumns), QPoint(0, 0));

    // 第一行被一个满宽的波形占了：放到它下面
    QList<QRect> occupied = {QRect(0, 0, 12, 6)};
    QCOMPARE(findFreeSpot(QSize(3, 2), occupied, kColumns), QPoint(0, 6));

    // 下面已经有一个按钮：同一行往右挪
    occupied.append(QRect(0, 6, 3, 2));
    QCOMPARE(findFreeSpot(QSize(3, 2), occupied, kColumns), QPoint(3, 6));

    // 超出右边界、在第 0 行上面、跟别的重叠，都不行
    QVERIFY(!isFree(QRect(10, 10, 3, 2), occupied, kColumns));
    QVERIFY(!isFree(QRect(0, -1, 3, 2), occupied, kColumns));
    QVERIFY(!isFree(QRect(2, 5, 3, 2), occupied, kColumns));
    QVERIFY(isFree(QRect(9, 6, 3, 2), occupied, kColumns));

    QCOMPARE(bottomRow({}), 0);
    QCOMPARE(bottomRow(occupied), 8);
}

void TestStreamDecoder::gridPlacementSnapsToNeighbors()
{
    using namespace GridPlacement;
    constexpr int kColumns = 24;
    const QSizeF threshold(0.8, 1.0);
    const QSizeF weight(40, 25);  // 一格 40 像素宽、25 像素高
    // 左边一个 8×10 的波形
    const QList<QRect> occupied = {QRect(0, 0, 8, 10)};

    // 移动：左边离波形右边 0.6 格 → 吸过去紧挨着；离得远就照常四舍五入
    QCOMPARE(snapMove(QPointF(8.6, 0.3), QSize(4, 4), occupied, kColumns, threshold), QPoint(8, 0));
    QCOMPARE(snapMove(QPointF(11.4, 2.4), QSize(4, 4), occupied, kColumns, threshold), QPoint(11, 2));
    // 下边离波形下边 0.7 行 → 下对下(10 - 4 = 6)
    QCOMPARE(snapMove(QPointF(12.0, 5.3), QSize(4, 4), occupied, kColumns, threshold), QPoint(12, 6));
    // 不超出左右边界、不在第 0 行上面
    QCOMPARE(snapMove(QPointF(22.5, -3.0), QSize(4, 4), occupied, kColumns, threshold), QPoint(20, 0));

    // 最近的空位：想放在波形上面 → 挪到最近的不重叠的地方(右边紧挨着，比挪到下面近)
    QCOMPARE(nearestFree(QRect(6, 2, 4, 4), occupied, kColumns, weight), QRect(8, 2, 4, 4));
    QCOMPARE(nearestFree(QRect(12, 2, 4, 4), occupied, kColumns, weight), QRect(12, 2, 4, 4));
    // 满宽的放不到旁边，只能放到下面
    QCOMPARE(nearestFree(QRect(0, 3, 24, 4), occupied, kColumns, weight), QRect(0, 10, 24, 4));

    // 缩放：右边吸到画布右边，下边吸到波形下边
    QCOMPARE(snapResize(QPoint(10, 0), QSizeF(13.5, 9.4), QSize(2, 2), occupied, kColumns, threshold), QSize(14, 10));
    // 不小于最小尺寸
    QCOMPARE(snapResize(QPoint(10, 0), QSizeF(0.5, 0.2), QSize(2, 2), occupied, kColumns, threshold), QSize(2, 2));

    // 撞到邻居就停：左右各一个控件，中间的往右拉，碰到右边那个就停
    const QList<QRect> row = {QRect(0, 0, 8, 10), QRect(16, 0, 8, 10)};
    QCOMPARE(largestFree(QPoint(8, 0), QSize(12, 6), QSize(2, 2), row, kColumns, weight), QSize(8, 6));
    QCOMPARE(largestFree(QPoint(8, 0), QSize(6, 6), QSize(2, 2), row, kColumns, weight), QSize(6, 6));

    // 对齐参考线：上对上、下对下
    const QList<Guide> guides = alignmentGuides(QRect(8, 0, 8, 10), occupied);
    QCOMPARE(guides.size(), 2);
    QCOMPARE(guides.at(0).orientation, Qt::Horizontal);
    QCOMPARE(guides.at(0).position, 0);
    QCOMPARE(guides.at(0).from, 0);
    QCOMPARE(guides.at(0).to, 16);
    QCOMPARE(guides.at(1).position, 10);
    QVERIFY(alignmentGuides(QRect(9, 1, 4, 4), occupied).isEmpty());
}

void TestStreamDecoder::terminalPassthroughSkipsFrames()
{
    StreamDecoder decoder;
    QByteArray terminal;
    connect(&decoder, &StreamDecoder::terminalBytes, &decoder, [&](const QByteArray &bytes) { terminal += bytes; });

    // 没开：不交
    decoder.feed(QByteArray("abc\n"));
    QVERIFY(terminal.isEmpty());

    // 先连发几帧，让 JustFloat 锁定通道数(实际设备一直在发波形，很快就锁定了)
    const QByteArray frame = justFloat({1.0f, 0.0f, 2.5f});
    for (int i = 0; i < 5; ++i)
        decoder.feed(frame);
    QCOMPARE(decoder.lockedChannels(), 3);

    decoder.setTerminalPassthrough(true);
    // 波形帧不交，前后的文字(带颜色控制序列)原样交
    decoder.feed(frame + QByteArray("\x1b[32mmsh />\x1b[0m ") + frame);
    QCOMPARE(terminal, QByteArray("\x1b[32mmsh />\x1b[0m "));

    // 打字的回显：一个字一个字来，没有换行也马上交
    terminal.clear();
    decoder.feed(QByteArray("p"));
    QCOMPARE(terminal, QByteArray("p"));
    decoder.feed(QByteArray("s"));
    QCOMPARE(terminal, QByteArray("ps"));
    // 换行到了，这一行被认成文字：前面已经交过的不再交
    decoder.feed(QByteArray("\r\n"));
    QCOMPARE(terminal, QByteArray("ps\r\n"));

    // 半截波形帧(带 0x00)先留着，认出是帧以后也不交
    terminal.clear();
    decoder.feed(frame.left(5));
    decoder.feed(frame.mid(5) + QByteArray("ok\n"));
    QCOMPARE(terminal, QByteArray("ok\n"));
}

void TestStreamDecoder::terminalPassthroughKeepsEveryByte()
{
    // 像 Claude Code、npm 这类命令行界面那样重画菜单：光标上移、擦掉整行、重新打印，带颜色。
    // 不管字节怎么被切成小块到达，经过解码器交给终端的字节必须一个不少、一个不多、顺序不变
    QByteArray stream;
    for (int frame = 0; frame < 30; ++frame) {
        if (frame > 0)
            stream += QByteArray("\x1b[2K\x1b[1A").repeated(3) + "\x1b[2K\x1b[G";
        stream += QByteArray("\x1b[36m\xe2\x9d\xaf\x1b[39m ") + (frame % 2 ? "No, exit" : "Yes, I trust this folder") + "\r\n";
        stream += "  \x1b[2mother option\x1b[22m\r\n";
        stream += QByteArray("\x1b[?2026l\x1b[?25l") + "Enter to confirm \xc2\xb7 Esc to cancel";
        stream += QByteArray("\x0f\x0e\x0b\x0c\x05", 5);  // 少见的控制字节也要原样交
    }

    quint32 seed = 7;
    auto next = [&seed] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int round = 0; round < 50; ++round) {
        StreamDecoder decoder;
        decoder.setTerminalPassthrough(true);
        QByteArray terminal;
        connect(&decoder, &StreamDecoder::terminalBytes, &decoder, [&](const QByteArray &bytes) { terminal += bytes; });
        for (qsizetype pos = 0; pos < stream.size();) {
            const qsizetype size = qMin<qsizetype>(1 + next() % 300, stream.size() - pos);
            decoder.feed(QByteArrayView(stream).sliced(pos, size));
            pos += size;
        }
        QTest::qWait(decoder.idleFlushMs() + 50);  // 最后半截等空闲定时器
        decoder.feed(QByteArray("\x00", 1) + QByteArray(5000, 'x'));  // 把攒着的挤出来
        QVERIFY2(terminal.startsWith(stream), qPrintable(QStringLiteral("round %1: %2 / %3 bytes")
                                                             .arg(round).arg(terminal.size()).arg(stream.size())));
    }
}

void TestStreamDecoder::frameRateMeterAverages()
{
    ChannelStore store;
    FrameRateMeter meter(&store);  // 自带的定时器要有事件循环才会跑，测试里不会打扰
    QCOMPARE(meter.rate(), 0.0);

    // 1250 帧/秒，但 USB 每 16 ms 才到一包，每 200 ms 看一次：5 秒平均下来误差很小
    qint64 ms = 0;
    qint64 total = 0;
    for (; ms <= 6000; ms += 200) {
        total = (ms / 16 * 16) * 1250 / 1000;
        meter.addSample(ms, total);
    }
    QVERIFY2(std::abs(meter.rate() - 1250.0) < 1250.0 * 0.005, qPrintable(QString::number(meter.rate())));

    QVERIFY(meter.isReceiving());

    // 停了 3 秒：保持最后测到的值，但"不在收数据了"(2 秒没新帧)
    const double before = meter.rate();
    for (; ms <= 9000; ms += 200)
        meter.addSample(ms, total);
    QCOMPARE(meter.rate(), before);
    QVERIFY(!meter.isReceiving());

    // 又来了，变成 500 帧/秒：停的那段不算进去，0.6 秒后就是新的帧率
    const qint64 resumedAt = 9000;
    const qint64 base = total;
    for (; ms <= 9800; ms += 200)
        meter.addSample(ms, base + (ms - resumedAt) * 500 / 1000);
    QVERIFY2(std::abs(meter.rate() - 500.0) < 1.0, qPrintable(QString::number(meter.rate())));
    QVERIFY(meter.isReceiving());  // 又来数据了

    // 数据清空了：重新测
    meter.addSample(ms, 0);
    QCOMPARE(meter.rate(), 0.0);
    QVERIFY(!meter.isReceiving());
}


namespace {
// 一个输出的内置运算 function
FunctionDefinition oneOutput(const QString &name, const QJsonObject &graph)
{
    FunctionDefinition def = singleFunction(name, {}, QColor("#3b82f6"), graph);
    def.runMode = FunctionDefinition::RunMode::Generate;  // 没有设备数据时也出数(有的测试靠它)
    return def;
}

// 旧版(JavaScript 时代)图形编辑器生成的格式：图形 JSON(base64)+ 其余代码的哈希
QString oldGraphCode(const QJsonObject &graph, const QString &body)
{
    const QByteArray json = QJsonDocument(graph).toJson(QJsonDocument::Compact).toBase64();
    const QByteArray hash = QCryptographicHash::hash(body.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("// velix-graph: %1\n// velix-graph-hash: %2\n%3")
        .arg(QString::fromLatin1(json), QString::fromLatin1(hash), body);
}

// 每个通道最后一个值，按名字找
float lastOf(const ChannelStore &store, const QString &name)
{
    for (int i = 0; i < store.count(); ++i) {
        if (store.channel(i).name == name)
            return store.channel(i).samples.last();
    }
    return std::numeric_limits<float>::quiet_NaN();
}
} // namespace

// 删掉一个 function 后，别的 function 还写自己的通道，设备通道不被盖掉
void TestStreamDecoder::functionRemoveKeepsOtherIndices()
{
    ChannelStore store(100);
    FunctionManager functions(&store);
    QString error;
    QVERIFY2(functions.addFunction(oneOutput("A", constantGraph(111)), &error), qPrintable(error));
    QVERIFY2(functions.addFunction(oneOutput("B", constantGraph(222)), &error), qPrintable(error));
    QVERIFY2(addSingle(functions, "V", QString(), QColor("#22c55e"), constantGraph(333), &error),
             qPrintable(error));
    store.appendFrames({{5.0f, 6.0f}});  // 设备两路，排在 A、B、V 后面

    QVERIFY(functions.removeFunction(0));  // 删掉 A：B、V、设备通道的编号都往前挪
    const QList<QList<float>> frames{{7.0f, 8.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(lastOf(store, "B"), 222.0f);
    QCOMPARE(lastOf(store, "V"), 333.0f);
    QCOMPARE(lastOf(store, "CH0"), 7.0f);  // 设备数据没被盖掉
    QCOMPARE(lastOf(store, "CH1"), 8.0f);

    // 再删 V(排在 B 后面、设备前面)，B 和设备通道照样对
    int vIndex = -1;
    for (int i = 0; i < store.count(); ++i) {
        if (store.channel(i).name == QStringLiteral("V"))
            vIndex = i;
    }
    QVERIFY(functions.removeFunction(functions.functionForOutputChannel(vIndex), &error));
    const QList<QList<float>> more{{9.0f, 10.0f}};
    store.appendFrames(more);
    functions.processFramesAt(more, 2.0);
    QCOMPARE(lastOf(store, "B"), 222.0f);
    QCOMPARE(lastOf(store, "CH0"), 9.0f);
    QCOMPARE(lastOf(store, "CH1"), 10.0f);
}

// 编辑时代码写错：原来的照常运行，报错写清楚第几行、什么错
void TestStreamDecoder::functionUpdateWithBadCodeKeepsOld()
{
    ChannelStore store(100);
    FunctionManager functions(&store);
    QString error;
    QVERIFY(functions.addFunction(oneOutput("A", constantGraph(1)), &error));
    QVERIFY(!functions.updateFunction(0, oneOutput("A", constantGraph(1, {graphStep("坏")})), &error));
    QVERIFY2(error.contains(QStringLiteral("第 1 步")), qPrintable(error));
    QCOMPARE(functions.functionCount(), 1);
    QCOMPARE(store.count(), 1);
    store.appendFrames({{0.0f}});
    functions.processFramesAt({{0.0f}}, 1.0);
    QCOMPARE(lastOf(store, "A"), 1.0f);  // 还是原来的代码在跑

    // 改对了：位置、输出通道编号不变，新代码生效
    QVERIFY2(functions.updateFunction(0, oneOutput("A2", constantGraph(2)), &error), qPrintable(error));
    QCOMPARE(store.count(), 2);
    QCOMPARE(store.channel(0).name, QStringLiteral("A2"));
    store.appendFrames({{0.0f}});
    functions.processFramesAt({{0.0f}}, 2.0);
    QCOMPARE(lastOf(store, "A2"), 2.0f);
}

// 重新设一套定义(读布局、回放)：先删旧的输出通道，不会多出重复的
void TestStreamDecoder::functionSetDefinitionsReplaces()
{
    ChannelStore store(100);
    FunctionManager functions(&store);
    const QJsonArray defs{oneOutput("A", constantGraph(1)).toJson(), oneOutput("B", constantGraph(2)).toJson()};
    functions.setDefinitions(defs);
    QCOMPARE(store.count(), 2);
    functions.setDefinitions(defs);
    QCOMPARE(store.count(), 2);
    functions.setDefinitions({});
    QCOMPARE(store.count(), 0);
}

// function 的输出排在设备通道前面(恢复布局时总是这样)：公式照样取到设备的值
void TestStreamDecoder::functionReadsDeviceValuesAfterOutputs()
{
    ChannelStore store(100);
    FunctionManager functions(&store);
    QString error;
    QVERIFY(functions.addFunction(oneOutput("D", scaledGraph("Ia", 2)), &error));
    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")}});
    const QList<QList<float>> frames{{3.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(lastOf(store, "D"), 6.0f);
}

// 没有设备数据：按所有 function 里最高的采样率往同一帧里填值
void TestStreamDecoder::functionGeneratesWithoutDevice()
{
    ChannelStore store(1000);
    FunctionManager functions(&store);
    QString error;
    FunctionDefinition def = oneOutput("F", timeGraph());
    def.sampleRate = 100;
    QVERIFY2(functions.addFunction(def, &error), qPrintable(error));
    QVERIFY(addSingle(functions, "V", "", Qt::red, constantGraph(7), nullptr, FunctionDefinition::RunMode::Generate, 10));

    functions.advanceIdleTo(1.0);  // 先对齐起点(加 function 时空闲时钟会重新从当前时间算)
    const qint64 start = store.totalFrames();
    functions.advanceIdleTo(1.5);
    QCOMPARE(store.totalFrames() - start, qint64(50));  // 按 100 Hz，不是 V 的 10 Hz
    QVERIFY(std::abs(lastOf(store, "F") - 1.5f) <= 0.0101f);  // t 就是这一帧的时间(落在 10 ms 的网格上)
    QCOMPARE(lastOf(store, "V"), 7.0f);

    // 设备在发数据：不再插帧
    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")}});
    const QList<QList<float>> frames{{1.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.6);
    const qint64 afterActual = store.totalFrames();
    functions.advanceIdleTo(1.7);
    QCOMPARE(store.totalFrames(), afterActual);
}

// 保存再恢复(没连设备)：各 function 输出交错的位置跟原来一样，每个 function 往自己的通道里写
void TestStreamDecoder::functionRestoreKeepsSlots()
{
    QJsonArray saved;
    {
        ChannelStore store(100);
        FunctionManager functions(&store);
        store.applyMeta({{QStringLiteral("a"), QString()}, {QStringLiteral("b"), QString()}});
        QString error;
        QVERIFY(addSingle(functions, "V1", "", Qt::red, constantGraph(1)));
        QVERIFY(functions.addFunction(oneOutput("F", constantGraph(5)), &error));
        QVERIFY(addSingle(functions, "V2", "", Qt::red, constantGraph(2)));
        // F 改成两路输出：第二路追加在最后，F 的两路就不挨着了
        FunctionDefinition two = passFunction("F", {"5", "6"}, {"F", "F2"});
        two.id = QStringLiteral("F");
        QVERIFY(functions.updateFunction(1, two, &error));
        QCOMPARE(store.channel(3).name, QStringLiteral("F"));
        QCOMPARE(store.channel(5).name, QStringLiteral("F2"));
        saved = functions.functions();
    }
    ChannelStore store(100);
    FunctionManager functions(&store);
    functions.setDefinitions(saved);
    QCOMPARE(store.count(), 6);
    QCOMPARE(store.channel(2).name, QStringLiteral("V1"));
    QCOMPARE(store.channel(3).name, QStringLiteral("F"));
    QCOMPARE(store.channel(4).name, QStringLiteral("V2"));
    QCOMPARE(store.channel(5).name, QStringLiteral("F2"));
    QCOMPARE(functions.functionForOutputChannel(3), 1);
    QCOMPARE(functions.functionForOutputChannel(5), 1);

    functions.advanceIdleTo(1.0);
    functions.advanceIdleTo(1.01);
    QCOMPARE(store.channel(3).samples.last(), 5.0f);
    QCOMPARE(store.channel(5).samples.last(), 6.0f);
    QCOMPARE(store.channel(2).samples.last(), 1.0f);
    QCOMPARE(store.channel(4).samples.last(), 2.0f);

    // 再恢复一次：不会多出重复通道
    functions.setDefinitions(functions.functions());
    QCOMPARE(store.count(), 6);
    QCOMPARE(store.channel(3).name, QStringLiteral("F"));
}

// 老布局 / 录制里的 virtualChannels 转成一路输出的 function，跟 functions 交错的位置也放回原样；
// 以前自动迁移过的(id 是 legacy-…)就是普通 function
void TestStreamDecoder::legacyVirtualChannelsBecomeFunctions()
{
    const QJsonArray legacyVirtuals{
        QJsonObject{{"name", "电压"}, {"unit", "V"}, {"color", "#ff0000"}, {"storeIndex", 1}, {"actualChannelCount", 2},
                    {"code", oldGraphCode(QJsonObject{{"source", "channel"}, {"channel", "b"},
                                                      {"steps", QJsonArray{QJsonObject{{"op", "+"}, {"value", "1"}}}}},
                                          "function tick(ctx) { return ctx.value('b') + 1; }")}},
        QJsonObject{{"name", "坏的"}, {"unit", ""}, {"color", "#00ff00"}, {"storeIndex", 3}, {"actualChannelCount", 2},
                    {"code", "function tick( {"}}};
    QJsonObject realJson = oneOutput("Real", constantGraph(9)).toJson();
    QJsonArray outputs = realJson.value("outputs").toArray();
    QJsonObject output = outputs.first().toObject();
    output.insert("storeIndex", 4);
    outputs.replace(0, output);
    realJson.insert("outputs", outputs);
    realJson.insert("actualChannelCount", 2);
    const QJsonObject oldMigrated = FunctionDefinition::fromLegacyVirtualChannel(
        QJsonObject{{"name", "旧迁移"}, {"code", "function tick(ctx) { return 3; }"}}).toJson();

    ChannelStore store(100);
    FunctionManager functions(&store);
    functions.setDefinitions({realJson, oldMigrated}, legacyVirtuals);
    // 设备通道 a 在 0；电压原来在 1；设备通道 b 在 2；坏的在 3；Real 在 4；没存位置的放最后
    QCOMPARE(store.count(), 6);
    QCOMPARE(store.channel(1).name, QStringLiteral("电压"));
    QCOMPARE(store.channel(1).unit, QStringLiteral("V"));
    QCOMPARE(store.actualChannelIndex(1), 2);
    QCOMPARE(store.channel(3).name, QStringLiteral("坏的"));
    QCOMPARE(store.channel(4).name, QStringLiteral("Real"));
    QCOMPARE(store.channel(5).name, QStringLiteral("旧迁移"));
    QCOMPARE(functions.functionCount(), 4);
    QVERIFY(!functions.functionError(functions.functionForOutputChannel(3)).isEmpty());  // 手写的旧脚本留着能改
    QVERIFY(!functions.functionError(functions.functionForOutputChannel(5)).isEmpty());
    QVERIFY2(functions.functionError(functions.functionForOutputChannel(1)).isEmpty(),
             qPrintable(functions.functionError(functions.functionForOutputChannel(1))));  // 图形生成的换成公式照常运行

    store.applyMeta({{QStringLiteral("a"), QString()}, {QStringLiteral("b"), QString()}});
    const QList<QList<float>> frames{{10.0f, 20.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(store.channel(1).samples.last(), 21.0f);
    QCOMPARE(store.channel(4).samples.last(), 9.0f);
    QCOMPARE(functions.functions().size(), 4);  // 再存出来只有 functions
}

// 去掉保存的通道位置(CSV 文件的通道跟设备不一样时)：不按设备的通道数补空通道，输出排在现有通道后面
void TestStreamDecoder::functionsWithoutSlotsDontPad()
{
    QJsonArray saved;
    {
        ChannelStore device(100);
        device.ensureActualChannels(10);
        FunctionManager functions(&device);
        QVERIFY(functions.addFunction(oneOutput("F", constantGraph(1))));
        saved = functions.functions();
        QCOMPARE(saved.first().toObject().value("actualChannelCount").toInt(), 10);
    }
    const QJsonArray stripped = FunctionDefinition::withoutChannelSlots(saved);
    QVERIFY(!stripped.first().toObject().contains("actualChannelCount"));
    QVERIFY(!stripped.first().toObject().value("outputs").toArray().first().toObject().contains("storeIndex"));

    ChannelStore csv(100);
    csv.applyMeta({{"a", ""}, {"b", ""}, {"c", ""}});
    FunctionManager functions(&csv);
    functions.setDefinitions(stripped);
    QCOMPARE(csv.count(), 4);  // 3 个 CSV 通道 + F，没有补出 CH3 ~ CH9
    QCOMPARE(csv.channel(3).name, QStringLiteral("F"));

    ChannelStore padded(100);
    padded.applyMeta({{"a", ""}, {"b", ""}, {"c", ""}});
    FunctionManager keepSlots(&padded);
    keepSlots.setDefinitions(saved);
    QCOMPARE(padded.count(), 11);  // 带着位置恢复：按设备的 10 路补齐(设备布局要这样，CSV 不要)
}

// function 里 var("名字") 读自动化的变量：像数的取数值，其他(文字、没有这个变量)是 NaN
void TestStreamDecoder::functionReadsAutomationVariables()
{
    ChannelStore store(100);
    store.applyMeta({{QStringLiteral("温度"), QStringLiteral("C")}});
    FunctionManager functions(&store);
    QHash<QString, QString> vars{{"LIMIT", "80"}, {"MODE", "fast"}};
    functions.setVariableSource([&vars] { return vars; });
    QJsonObject limit = channelGraph("温度");
    limit.insert("condition", QJsonObject{{"enabled", true}, {"op", ">"}, {"value", "${LIMIT}"}, {"true", "1"}, {"false", "0"}});
    QVERIFY(functions.addFunction(oneOutput("超限", limit)));
    const QList<QList<float>> frames{{85.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(lastOf(store, "超限"), 1.0f);
    vars.insert("LIMIT", "90");  // 流程改了阈值：function 下一帧就用新的
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.1);
    QCOMPARE(lastOf(store, "超限"), 0.0f);
}

// 跟随输入：只在设备帧到达时算，设备停了不出数、不推动时间轴；
// 持续生成：没有设备数据时按采样率出数。只要有一个持续生成的，空闲帧就会往前走(跟随输入的输出留空)
void TestStreamDecoder::functionRunModes()
{
    ChannelStore store(1000);
    store.applyMeta({{QStringLiteral("Ia"), QStringLiteral("A")}});
    FunctionManager functions(&store);
    FunctionDefinition follow = oneOutput("跟随", scaledGraph("Ia", 2));
    follow.runMode = FunctionDefinition::RunMode::FollowInput;
    QVERIFY(functions.addFunction(follow));

    functions.advanceIdleTo(1.0);
    functions.advanceIdleTo(2.0);
    QCOMPARE(store.totalFrames(), qint64(0));  // 只有跟随输入的：设备不发，什么都不加

    const QList<QList<float>> frames{{3.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 2.1);
    QCOMPARE(lastOf(store, "跟随"), 6.0f);
    functions.advanceIdleTo(3.0);
    QCOMPARE(store.totalFrames(), qint64(1));  // 设备停了：还是只有那一帧

    FunctionDefinition generate = oneOutput("生成", constantGraph(7));
    generate.sampleRate = 100;
    QVERIFY(functions.addFunction(generate));
    functions.advanceIdleTo(4.0);
    functions.advanceIdleTo(4.5);
    QVERIFY(store.totalFrames() >= 50);  // 有一个持续生成的：时间轴照样往前走
    QCOMPARE(lastOf(store, "生成"), 7.0f);
    QVERIFY(std::isnan(lastOf(store, "跟随")));  // 跟随输入的在空闲帧里留空
}


// 运行方式存进 JSON；v0.7.0 及以前的定义没有这一项：图形选实际通道 → 跟随输入，其他 → 持续生成(以前的行为)
void TestStreamDecoder::functionRunModeSavedAndInferred()
{
    using Mode = FunctionDefinition::RunMode;
    FunctionDefinition def = oneOutput("F", constantGraph(1));
    for (Mode mode : {Mode::FollowInput, Mode::Generate}) {
        def.runMode = mode;
        FunctionDefinition loaded;
        QVERIFY(FunctionDefinition::fromJson(def.toJson(), &loaded));
        QVERIFY(loaded.runMode == mode);
    }
    QVERIFY(FunctionDefinition().runMode == Mode::FollowInput);  // 新建默认跟随输入
    QVERIFY(FunctionDefinition::runModeFor(QJsonObject{{"source", "channel"}}) == Mode::FollowInput);
    QVERIFY(FunctionDefinition::runModeFor(QJsonObject{{"source", "sine"}}) == Mode::Generate);

    // 以前图形编辑器生成的 JavaScript：直接转成内置运算(图形原样)，运行方式按信号源推断
    const QString body = QStringLiteral("function tick(ctx) {\n    let value = ctx.value(\"Ia\");\n    return value;\n}\n");
    const QJsonObject channelSource{{"source", "channel"}, {"channel", "Ia"}};
    const QString fromChannel = oldGraphCode(channelSource, body);
    QCOMPARE(FunctionDefinition::graphOf(fromChannel), channelSource);
    QString edited = fromChannel;
    edited.replace("return value;", "return value + 1;");  // 手改过：哈希对不上，算手写
    QVERIFY(FunctionDefinition::graphOf(edited).isEmpty());

    QJsonObject old = def.toJson();
    old.remove("runMode");
    old.remove("kind");
    old.remove("graph");
    old.insert("code", fromChannel);
    FunctionDefinition loaded;
    QVERIFY(FunctionDefinition::fromJson(old, &loaded));
    QVERIFY(loaded.kind == FunctionDefinition::Kind::Graph);
    QVERIFY(loaded.runMode == Mode::FollowInput);
    QCOMPARE(loaded.graph, channelSource);
    old.insert("code", edited);
    QVERIFY(FunctionDefinition::fromJson(old, &loaded));
    QVERIFY(loaded.kind == FunctionDefinition::Kind::Retired);
    QVERIFY(loaded.runMode == Mode::Generate);  // 以前手写的一直会自己出数

    const QJsonArray migrated = FunctionDefinition::migrateLegacyVirtualChannels(
        {QJsonObject{{"name", "两倍"}, {"code", fromChannel}}, QJsonObject{{"name", "正弦"}, {"code", "function tick(ctx) { return Math.sin(ctx.time); }"}}});
    QCOMPARE(migrated.at(0).toObject().value("runMode").toString(), QStringLiteral("input"));
    QCOMPARE(migrated.at(1).toObject().value("runMode").toString(), QStringLiteral("generate"));
}

// 已知频率和幅值的正弦波叠在一起，频谱里应该在对的位置找到对的高度
void TestStreamDecoder::spectrumFindsSinePeaks()
{
    constexpr double kRate = 1250.0;  // 跟 Velix 固件一样：20 kHz / 16
    constexpr double kTwoPi = 6.283185307179586;
    std::vector<float> samples(5000);  // 不是 2 的整数次方，要补 0
    for (size_t i = 0; i < samples.size(); ++i) {
        const double t = double(i) / kRate;
        samples[i] = float(0.7 + 1.5 * std::sin(kTwoPi * 93.3 * t) + 0.3 * std::sin(kTwoPi * 466.5 * t));
    }

    const Spectrum::Result spectrum = Spectrum::compute(samples, kRate);
    QCOMPARE(spectrum.sampleCount, 5000);
    QCOMPARE(spectrum.amplitude.size(), size_t(8192 / 2 + 1));
    QCOMPARE(spectrum.binHz, kRate / 8192);
    QCOMPARE(spectrum.resolutionHz, kRate / 5000);
    QVERIFY(spectrum.amplitude[0] < 0.01f);  // 直流 0.7 已经减掉了

    // 整个频段最高的是 93.3 Hz、幅值 1.5 的那个
    const Spectrum::Peak main = Spectrum::findPeak(spectrum);
    QVERIFY2(std::abs(main.frequency - 93.3) < 0.05, qPrintable(QString::number(main.frequency)));
    QVERIFY2(std::abs(main.amplitude - 1.5) < 1.5 * 0.02, qPrintable(QString::number(main.amplitude)));

    // 只看 300 ~ 600 Hz：找到小的那个
    const Spectrum::Peak small = Spectrum::findPeak(spectrum, 300.0, 600.0);
    QVERIFY2(std::abs(small.frequency - 466.5) < 0.05, qPrintable(QString::number(small.frequency)));
    QVERIFY2(std::abs(small.amplitude - 0.3) < 0.3 * 0.02, qPrintable(QString::number(small.amplitude)));
}

void TestStreamDecoder::spectrumHandlesEdgeCases()
{
    // FFT 本身：一个脉冲的频谱处处是 1
    std::vector<std::complex<double>> impulse(8);
    impulse[0] = 1.0;
    Spectrum::fft(impulse);
    for (const std::complex<double> &value : impulse) {
        QVERIFY(std::abs(value.real() - 1.0) < 1e-12);
        QVERIFY(std::abs(value.imag()) < 1e-12);
    }

    // 点太少、采样率不知道：算不出来
    QCOMPARE(Spectrum::compute(std::vector<float>(4, 1.0f), 1000.0).sampleCount, 0);
    QCOMPARE(Spectrum::compute(std::vector<float>(100, 1.0f), 0.0).sampleCount, 0);
    QCOMPARE(Spectrum::findPeak(Spectrum::Result{}).amplitude, 0.0);

    // 一条直线：减掉平均值就什么都没有了，找不到峰
    const Spectrum::Result flat = Spectrum::compute(std::vector<float>(100, 3.0f), 1000.0);
    QCOMPARE(flat.sampleCount, 100);
    QCOMPARE(Spectrum::findPeak(flat).amplitude, 0.0);

    // 夹着 NaN(这一帧没带到这个通道)：照样能算，结果是有限的数
    std::vector<float> withGaps(256);
    for (size_t i = 0; i < withGaps.size(); ++i)
        withGaps[i] = (i % 10 == 0) ? std::numeric_limits<float>::quiet_NaN() : float(std::sin(double(i) * 0.5));
    const Spectrum::Result gaps = Spectrum::compute(withGaps, 1000.0);
    QCOMPARE(gaps.sampleCount, 256);
    for (float a : gaps.amplitude)
        QVERIFY(std::isfinite(a));
    QVERIFY(Spectrum::findPeak(gaps).amplitude > 0.5);
}

void TestStreamDecoder::commandPayloads()
{
    // 文本：内容 + 行尾
    Command text;
    text.content = QStringLiteral("STOP");
    QCOMPARE(text.payload(), QByteArray("STOP\r\n"));
    text.lineEnding = QByteArray();
    QCOMPARE(text.payload(), QByteArray("STOP"));

    // 十六进制：几种写法都是同样的字节，行尾不加
    Command hex;
    hex.format = Command::Format::Hex;
    for (const char *written : {"AA 55 01", "aa5501", "0xAA, 0x55, 0x1", "  AA,55  01 "}) {
        hex.content = QString::fromLatin1(written);
        bool ok = false;
        QCOMPARE(hex.payload(&ok), QByteArray("\xAA\x55\x01", 3));
        QVERIFY2(ok, written);
    }

    // 写错了：单数位、不是十六进制的字符、中文
    for (const QString &wrong : {QStringLiteral("ABC"), QStringLiteral("GG"), QStringLiteral("AA 停")}) {
        bool ok = true;
        QVERIFY(Command::parseHex(wrong, &ok).isEmpty());
        QVERIFY2(!ok, qPrintable(wrong));
    }

    // 空的不算错，只是没有字节
    bool ok = false;
    QVERIFY(Command::parseHex(QString(), &ok).isEmpty());
    QVERIFY(ok);
}

void TestStreamDecoder::commandStoreKeepsIdsAndSaves()
{
    CommandStore store;
    QSignalSpy changed(&store, &CommandStore::changed);

    Command stop;
    stop.name = QStringLiteral("停止");
    stop.content = QStringLiteral("STOP");
    const QString stopId = store.add(stop);
    Command hello;
    hello.name = QStringLiteral("握手");
    hello.content = QStringLiteral("AA 55");
    hello.format = Command::Format::Hex;
    const QString helloId = store.add(hello);

    QVERIFY(!stopId.isEmpty());
    QVERIFY(stopId != helloId);
    QCOMPARE(store.count(), 2);
    QCOMPARE(store.indexOf(helloId), 1);
    QCOMPARE(store.indexOf(QStringLiteral("没有这个")), -1);

    // 改内容、改名：编号不变(以后绑定在按钮上的指令靠编号找)
    Command renamed = store.at(0);
    renamed.name = QStringLiteral("急停");
    renamed.id = QStringLiteral("想改编号也改不了");
    store.update(0, renamed);
    QCOMPARE(store.at(0).id, stopId);
    QCOMPARE(store.at(0).name, QStringLiteral("急停"));

    // 存成 JSON 再读回来，内容、格式、行尾、编号都一样
    Command withNewline = store.at(0);
    withNewline.lineEnding = "\n";
    store.update(0, withNewline);
    CommandStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.count(), 2);
    QCOMPARE(copy.at(0).id, stopId);
    QCOMPARE(copy.at(0).lineEnding, QByteArray("\n"));
    QCOMPARE(copy.at(1).format, Command::Format::Hex);
    QCOMPARE(copy.at(1).payload(), QByteArray("\xAA\x55", 2));

    // 手改坏的文件：缺编号、编号重复，都补上新的
    copy.loadJson(QJsonArray{QJsonObject{{"name", "a"}}, QJsonObject{{"id", "x"}}, QJsonObject{{"id", "x"}}});
    QCOMPARE(copy.count(), 3);
    QVERIFY(!copy.at(0).id.isEmpty());
    QVERIFY(copy.at(1).id != copy.at(2).id);
    QCOMPARE(copy.at(0).lineEnding, QByteArray("\r\n"));  // 缺了就用默认

    store.remove(0);
    QCOMPARE(store.count(), 1);
    QCOMPARE(store.at(0).id, helloId);
    QCOMPARE(changed.size(), 5);  // 加 2 次、改 2 次、删 1 次
}

QTEST_GUILESS_MAIN(TestStreamDecoder)
#include "tst_streamdecoder.moc"
