#include <QSignalSpy>
#include <QTest>
#include <cmath>
#include <limits>

#include "scripttimeout.h"
#include "comm/datasource.h"
#include "data/channelsender.h"
#include "data/channelstore.h"
#include "data/commandstore.h"
#include "data/functionmanager.h"
#include "testfunctions.h"

class TestSource : public DataSource
{
    Q_OBJECT
public:
    using DataSource::DataSource;
    void close() override { m_open = false; emit closed(); }
    bool isOpen() const override { return m_open; }
    qint64 write(const QByteArray &bytes) override { writes.append(bytes); return bytes.size(); }
    QString description() const override { return QStringLiteral("测试"); }
    QList<QByteArray> writes;
    bool m_open = true;
};

class TestChannelSender : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void echoChannelCannotBeSent();
    void echoChannelShowsSentValues();
    void intervalSkipsValuesBeforeStart();
    void sendsActualAndFunctionOutputs();
    void stopsOnFailedWrite();
    void followsPresetCommand();
    void followsEveryReadyFrame();
    void followsGeneratedFrames();
    void followsActualFramesWithoutFunctions();
    void independentNamedSenders();
};

void TestChannelSender::sendsActualAndFunctionOutputs()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    const int virtualIndex = store.addVirtualChannel("功率", "W", Qt::red);
    TestSource source;
    ChannelSender sender(&store);
    QString error;
    sender.setConfig({"电压", "V={value}\\n", 10, {}, ChannelSender::Config::Mode::Interval});
    QVERIFY(sender.start(&source, &error));
    QTest::qWait(25);
    QVERIFY(source.writes.isEmpty());
    store.appendFrames({{12.5f}});
    store.setSampleAtFrame(virtualIndex, 0, 25.0f);
    QTRY_COMPARE(source.writes.size(), 1);
    QCOMPARE(source.writes.first(), QByteArray("V=12.5\n"));
    store.appendVirtualFrame({{virtualIndex, 26.0f}});
    QTest::qWait(25);
    QCOMPARE(source.writes.size(), 1); // 虚拟帧的实际通道为空，不能重发旧值
    store.appendFrames({{13.0f}});
    store.appendVirtualFrame({{virtualIndex, 27.0f}});
    QTRY_COMPARE(source.writes.size(), 2);
    QCOMPARE(source.writes.last(), QByteArray("V=13\n"));
    QTest::qWait(30);
    QCOMPARE(source.writes.size(), 2); // 不能重发旧样本
    sender.stop();
    sender.setConfig({"功率", "P={value}\\n", 10, {}, ChannelSender::Config::Mode::Interval});
    QVERIFY(sender.sendOnce(&source, &error));
    QCOMPARE(source.writes.last(), QByteArray("P=27\n"));
    source.close();
    QVERIFY(!sender.start(&source, &error));
}

void TestChannelSender::stopsOnFailedWrite()
{
    ChannelStore store;
    store.applyMeta({{"A", ""}});
    store.appendFrames({{1}});
    TestSource source;
    ChannelSender sender(&store);
    sender.setConfig({"A", "{value}", 10, {}, ChannelSender::Config::Mode::Interval});
    QSignalSpy failed(&sender, &ChannelSender::failed);
    QVERIFY(sender.start(&source));
    source.m_open = false;
    QTRY_COMPARE(failed.size(), 1);
    QVERIFY(!sender.isRunning());
}

void TestChannelSender::followsPresetCommand()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    store.appendFrames({{12.5f}});
    CommandStore commands;
    Command command;
    command.name = QStringLiteral("设置电压");
    command.content = QStringLiteral("SET,{value}");
    command.lineEnding = "\r\n";
    const QString id = commands.add(command);
    TestSource source;
    ChannelSender sender(&store);
    sender.setCommandStore(&commands);
    sender.setConfig({"电压", "IGNORED,{value}", 20, id, ChannelSender::Config::Mode::Interval});
    QString error;
    QVERIFY2(sender.sendOnce(&source, &error), qPrintable(error));
    QCOMPARE(source.writes.last(), QByteArray("SET,12.5\r\n"));

    command.content = QStringLiteral("V={value};{name}");
    command.lineEnding = "\n";
    commands.update(0, command);
    QVERIFY2(sender.sendOnce(&source, &error), qPrintable(error));
    QCOMPARE(source.writes.last(), QByteArray("V=12.5;电压\n"));

    // 十六进制：要写 ${value:类型}，按类型编成字节，校验在填完后算
    command.format = Command::Format::Hex;
    commands.update(0, command);
    QVERIFY(!sender.sendOnce(&source, &error));
    QVERIFY(error.contains(QStringLiteral("${value:")));
    command.content = QStringLiteral("AA 55 ${value:i16le*10}");
    command.checksum = Checksum::Type::Sum8;
    command.checksumFrom = 2;
    commands.update(0, command);
    QVERIFY2(sender.sendOnce(&source, &error), qPrintable(error));
    QCOMPARE(source.writes.last().toHex(' '), QByteArray("aa 55 7d 00 7d"));  // 12.5 × 10 = 125 = 0x7D
    command.content = QStringLiteral("AA ${value:int16}");
    commands.update(0, command);
    QVERIFY(!sender.sendOnce(&source, &error));
    QVERIFY(error.contains(QStringLiteral("int16")));
    command.format = Command::Format::Text;
    commands.update(0, command);
    commands.remove(0);
    QVERIFY(!sender.sendOnce(&source, &error));
    QVERIFY(error.contains(QStringLiteral("找不到")));
}

void TestChannelSender::followsEveryReadyFrame()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    FunctionManager functions(&store);
    QVERIFY(addSingle(functions, "两倍", "V", Qt::red,
                      "function tick(ctx) { return ctx.value('电压') * 2; }", nullptr,
                      FunctionDefinition::RunMode::FollowInput));
    TestSource source;
    ChannelSender sender(&store);
    QObject::connect(&functions, &FunctionManager::framesReady, &sender, &ChannelSender::onFramesReady);
    sender.setConfig({"两倍", "{value}\\n", 1, {}, ChannelSender::Config::Mode::FollowData});
    QString error;
    QVERIFY2(sender.start(&source, &error), qPrintable(error)); // 跟随模式不受手动间隔下限影响
    const QList<QList<float>> frames{{1.0f}, {2.0f}, {3.0f}};
    store.appendFrames(frames);
    QVERIFY(source.writes.isEmpty()); // function 还没写好输出
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(source.writes, (QList<QByteArray>{"2\n", "4\n", "6\n"}));
    functions.advanceIdleTo(2.0);
    QCOMPARE(source.writes.size(), 3); // 跟随输入的 function 在空闲时不补样本
    sender.stop();
    const QList<QList<float>> more{{4.0f}};
    store.appendFrames(more);
    functions.processFramesAt(more, 2.1);
    QCOMPARE(source.writes.size(), 3);
}

void TestChannelSender::followsGeneratedFrames()
{
    ChannelStore store;
    FunctionManager functions(&store);
    QVERIFY(addSingle(functions, "生成", "V", Qt::blue,
                      "function tick(ctx) { return ctx.frame; } tick.sampleRate = 10;"));
    TestSource source;
    ChannelSender sender(&store);
    QObject::connect(&functions, &FunctionManager::framesReady, &sender, &ChannelSender::onFramesReady);
    sender.setConfig({"生成", "{value}\\n", 20, {}, ChannelSender::Config::Mode::FollowData});
    QVERIFY(sender.start(&source));
    functions.advanceIdleTo(0.35);
    QCOMPARE(source.writes, (QList<QByteArray>{"0\n", "1\n", "2\n"}));
}

void TestChannelSender::followsActualFramesWithoutFunctions()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    FunctionManager functions(&store);
    TestSource source;
    ChannelSender sender(&store);
    QObject::connect(&functions, &FunctionManager::framesReady, &sender, &ChannelSender::onFramesReady);
    sender.setConfig({"电压", "{value}\\n", 20, {}, ChannelSender::Config::Mode::FollowData});
    QVERIFY(sender.start(&source));
    const float invalid = std::numeric_limits<float>::quiet_NaN();
    const QList<QList<float>> frames{{1.0f}, {invalid}, {3.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(source.writes, (QList<QByteArray>{"1\n", "3\n"}));
}

void TestChannelSender::independentNamedSenders()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    FunctionManager functions(&store);
    TestSource source;
    ChannelSender first(&store), second(&store);
    first.setEchoLabel(QStringLiteral("控制 A"));
    second.setEchoLabel(QStringLiteral("控制 B"));
    first.setConfig({"电压", "A={value}\\n", 20, {}, ChannelSender::Config::Mode::FollowData});
    second.setConfig({"电压", "B={value}\\n", 20, {}, ChannelSender::Config::Mode::FollowData});
    QObject::connect(&functions, &FunctionManager::framesReady, &first, &ChannelSender::onFramesReady);
    QObject::connect(&functions, &FunctionManager::framesReady, &second, &ChannelSender::onFramesReady);
    QVERIFY(first.start(&source));
    QVERIFY(second.start(&source));
    QVERIFY(first.echoChannelName() != second.echoChannelName());
    const QList<QList<float>> frames{{2.0f}};
    store.appendFrames(frames);
    functions.processFramesAt(frames, 1.0);
    QCOMPARE(source.writes, (QList<QByteArray>{"A=2\n", "B=2\n"}));
    first.stop();
    const QList<QList<float>> next{{3.0f}};
    store.appendFrames(next);
    functions.processFramesAt(next, 2.0);
    QCOMPARE(source.writes.last(), QByteArray("B=3\n"));
    QCOMPARE(source.writes.size(), 3);

    // 删掉配置 A：只删它自己的「已发送」通道
    auto hasChannel = [&store](const QString &name) {
        for (int i = 0; i < store.count(); ++i)
            if (store.channel(i).name == name) return true;
        return false;
    };
    QVERIFY(hasChannel(first.echoChannelName()));
    first.removeEchoChannel();
    QVERIFY(!hasChannel(first.echoChannelName()));
    QVERIFY(hasChannel(second.echoChannelName()));
}

// 手动间隔：启动前缓冲区里的旧值不发(设备早就停了的话，那是个过时的值)，只发启动以后来的点
void TestChannelSender::intervalSkipsValuesBeforeStart()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    store.appendFrames({{5.0f}});  // 启动前就有的值
    TestSource source;
    ChannelSender sender(&store);
    sender.setConfig({"电压", "V={value}", 10, {}, ChannelSender::Config::Mode::Interval});
    QString error;
    QVERIFY(sender.start(&source, &error));
    QTest::qWait(40);
    QVERIFY(source.writes.isEmpty());
    store.appendFrames({{6.0f}});
    QTRY_COMPARE(source.writes.size(), 1);
    QCOMPARE(source.writes.first(), QByteArray("V=6"));
    QVERIFY(sender.sendOnce(&source, &error));  // 「发送一次」照旧发当前最新值
    QCOMPARE(source.writes.last(), QByteArray("V=6"));
}

// 「电压 · 已发送」：开始时自动建；发出一个值后每一帧都记它，直到下一次发送(阶梯线)；停了不再往后记
void TestChannelSender::echoChannelShowsSentValues()
{
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    store.appendFrames({{1.0f}});
    FunctionManager functions(&store);
    TestSource source;
    ChannelSender sender(&store);
    QObject::connect(&functions, &FunctionManager::framesReady, &sender, &ChannelSender::onFramesReady);
    auto echo = [&store]() -> int {
        for (int i = 0; i < store.count(); ++i)
            if (store.channel(i).name == QStringLiteral("电压 · 已发送")) return i;
        return -1;
    };
    auto feed = [&](float value) {
        const QList<QList<float>> frames{{value}};
        store.appendFrames(frames);
        functions.processFramesAt(frames, double(store.totalFrames()) * 0.01);
    };

    // 跟随模式：每一帧发出去的就是那一帧的值；没值的帧保持上一个
    sender.setConfig({"电压", "{value}", 10, {}, ChannelSender::Config::Mode::FollowData});
    QString error;
    QVERIFY2(sender.start(&source, &error), qPrintable(error));
    const int index = echo();
    QVERIFY(index >= 0);
    QVERIFY(store.channel(index).virtualChannel);
    QCOMPARE(store.channel(index).unit, QStringLiteral("V"));
    QVERIFY(std::isnan(store.valueAt(index, 0)));  // 开始前的帧留空
    feed(2.0f);
    feed(std::numeric_limits<float>::quiet_NaN());
    feed(4.0f);
    QCOMPARE(store.valueAt(index, 1), 2.0f);
    QCOMPARE(store.valueAt(index, 2), 2.0f);  // 这一帧没发，下位机还是 2
    QCOMPARE(store.valueAt(index, 3), 4.0f);
    sender.stop();
    feed(5.0f);
    QVERIFY(std::isnan(store.valueAt(index, 4)));  // 停了不再往后记
    QCOMPARE(store.valueAt(index, 3), 4.0f);       // 已经记下的留着

    // 手动间隔：两次发送之间一直是上一次发的值；再开始用的还是同一个通道
    sender.setConfig({"电压", "{value}", 10, {}, ChannelSender::Config::Mode::Interval});
    QVERIFY(sender.start(&source, &error));
    QCOMPARE(echo(), index);
    feed(6.0f);
    QTRY_COMPARE(source.writes.last(), QByteArray("6"));
    feed(7.0f);
    feed(8.0f);
    const qint64 frame = store.totalFrames() - 1;
    if (source.writes.last() == QByteArray("6"))   // 还没到下一次检查：保持 6
        QCOMPARE(store.valueAt(index, frame), 6.0f);
    QTRY_COMPARE(source.writes.last(), QByteArray("8"));
    QCOMPARE(store.valueAt(index, frame), 8.0f);  // 发出 8 后，从取值那帧起记成 8
    sender.stop();
}

// 「… · 已发送」不能再拿来发送：不然会一层层生成「已发送 · 已发送」
void TestChannelSender::echoChannelCannotBeSent()
{
    QVERIFY(ChannelSender::isEchoChannelName(QStringLiteral("电压 · 已发送")));
    QVERIFY(!ChannelSender::isEchoChannelName(QStringLiteral("电压")));
    ChannelStore store;
    store.applyMeta({{"电压", "V"}});
    store.addVirtualChannel(QStringLiteral("电压 · 已发送"), "V", Qt::blue);
    TestSource source;
    ChannelSender sender(&store);
    sender.setConfig({"电压 · 已发送", "{value}", 10, {}, ChannelSender::Config::Mode::Interval});
    QString error;
    QVERIFY(!sender.start(&source, &error));
    QVERIFY2(error.contains(QStringLiteral("不能再拿来发送")), qPrintable(error));
    QCOMPARE(store.count(), 2);  // 没有多出「已发送 · 已发送」
}

QTEST_GUILESS_MAIN(TestChannelSender)
#include "tst_channelsender.moc"
