// CAN：SLCAN 文字协议、「123#DEADBEEF」写法、.dbc 解析和换算(Intel / Motorola、有符号、系数偏移、复用)，
// SLCAN 字节经 CanDecoder 交给解码器后变成通道
#include <QSignalSpy>
#include <QtTest>

#include <cmath>

#include "comm/candecoder.h"
#include "comm/canbus.h"
#include "comm/canprotocols.h"
#include "comm/dbc.h"
#include "comm/slcansource.h"
#include "comm/streamdecoder.h"
#ifdef VELIX_HAS_SERIALBUS
#include <QCanBus>
#include <QCanBusDevice>
#include "comm/canbussource.h"
#endif

class TestCan : public QObject
{
    Q_OBJECT

private slots:
    void slcanFrames();
    void textFrames();
    void dbcDecode();
    void dbcErrors();
    void decoderThroughStream();
    void sendLines();
    void canOpenDescribe();
    void j1939Describe();
    void canBusVirtual();
};

void TestCan::slcanFrames()
{
    auto f = Can::parseSlcan("t1238DEADBEEF01020304");
    QVERIFY(f);
    QCOMPARE(f->id, 0x123u);
    QVERIFY(!f->extended);
    QCOMPARE(f->data, QByteArray::fromHex("DEADBEEF01020304"));
    f = Can::parseSlcan("T18FF50E5201021234");  // 带 4 位时间戳
    QVERIFY(f);
    QVERIFY(f->extended);
    QCOMPARE(f->id, 0x18FF50E5u);
    QCOMPARE(f->data, QByteArray::fromHex("0102"));
    f = Can::parseSlcan("r7DF8");
    QVERIFY(f && f->remote && f->remoteLength == 8);
    QVERIFY(!Can::parseSlcan("V1013"));       // 版本号应答
    QVERIFY(!Can::parseSlcan("t12"));          // 不完整
    QVERIFY(!Can::parseSlcan("t1233AABB"));    // 说 3 字节只有 2
    QVERIFY(!Can::parseSlcan("t8001AA"));      // 标准帧 ID 超过 7FF
    Can::Frame frame;
    frame.id = 0x7DF;
    frame.data = QByteArray::fromHex("0201");
    QCOMPARE(Can::toSlcan(frame), QByteArray("t7DF20201\r"));
    frame.extended = true;
    frame.id = 0x1ABCDEF;
    QCOMPARE(Can::toSlcan(frame), QByteArray("T01ABCDEF20201\r"));
    QCOMPARE(Can::bitrateCommand(500), QByteArray("S6\r"));
    QCOMPARE(Can::bitrateCommand(1000), QByteArray("S8\r"));
    QVERIFY(Can::bitrateCommand(333).isEmpty());
}

void TestCan::textFrames()
{
    auto f = Can::parseText(QStringLiteral(" 123#DE AD be ef "));
    QVERIFY(f);
    QCOMPARE(f->id, 0x123u);
    QCOMPARE(f->data, QByteArray::fromHex("DEADBEEF"));
    QCOMPARE(Can::toText(*f), QStringLiteral("123#DEADBEEF"));
    f = Can::parseText(QStringLiteral("18FF50E5#"));
    QVERIFY(f && f->extended && f->data.isEmpty());
    f = Can::parseText(QStringLiteral("0123#01"));  // 4 位 ID：扩展帧
    QVERIFY(f && f->extended);
    f = Can::parseText(QStringLiteral("7DF#R8"));
    QVERIFY(f && f->remote && f->remoteLength == 8);
    QCOMPARE(Can::toText(*f), QStringLiteral("7DF#R8"));
    QString error;
    QVERIFY(!Can::parseText(QStringLiteral("DEADBEEF"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!Can::parseText(QStringLiteral("123#ABC"), &error));
    QVERIFY(!Can::parseText(QStringLiteral("123#001122334455667788"), &error));
    QVERIFY(!Can::parseText(QStringLiteral("XYZ#00"), &error));
}

static const char *const kDbc = R"DBC(
VERSION ""

BU_: ECU

BO_ 291 Motor: 8 ECU
 SG_ Speed : 0|16@1+ (0.5,0) [0|32767] "rpm" Vector__XXX
 SG_ Current : 16|16@1- (0.01,0) [-327|327] "A" Vector__XXX
 SG_ Temp : 39|8@0+ (1,-40) [-40|215] "°C" Vector__XXX

BO_ 2566869221 Status: 8 ECU
 SG_ Mode M : 0|8@1+ (1,0) [0|255] "" Vector__XXX
 SG_ Volt m1 : 8|16@1+ (0.1,0) [0|6553] "V" Vector__XXX
 SG_ Temp m2 : 8|8@1- (1,0) [-128|127] "°C" Vector__XXX

BO_ 3221225472 VECTOR__INDEPENDENT_SIG_MSG: 0 Vector__XXX

CM_ SG_ 291 Speed "电机转速";
)DBC";

void TestCan::dbcDecode()
{
    Dbc dbc;
    QString error;
    QVERIFY2(dbc.parse(QString::fromUtf8(kDbc), &error), qPrintable(error));
    QCOMPARE(dbc.messages().size(), 2);
    QCOMPARE(dbc.messages().at(1).id, 0x18FF50E5u);
    QVERIFY(dbc.messages().at(1).extended);
    // 两条报文都有 Temp：写成「报文.信号」
    QCOMPARE(dbc.channels().size(), 6);
    QCOMPARE(dbc.channels().at(0).name, QStringLiteral("Speed"));
    QCOMPARE(dbc.channels().at(2).name, QStringLiteral("Motor.Temp"));
    QCOMPARE(dbc.channels().at(5).name, QStringLiteral("Status.Temp"));
    QCOMPARE(dbc.channels().at(2).unit, QStringLiteral("°C"));

    // Speed = 0x0BB8 × 0.5 = 1500；Current = -250 × 0.01 = -2.5；Temp(Motorola，从第 4 字节的 bit 7 开始 8 位)= 0x5A - 40 = 50
    Can::Frame frame;
    frame.id = 0x123;
    frame.data = QByteArray::fromHex("B80B06FF5A000000");
    QHash<int, double> values;
    QVERIFY(dbc.decode(frame, [&](int channel, double value) { values.insert(channel, value); }));
    QCOMPARE(values.value(0), 1500.0);
    QVERIFY(std::abs(values.value(1) + 2.5) < 1e-9);
    QCOMPARE(values.value(2), 50.0);

    // Motorola 跨字节：起始位 7、16 位 = 第 0 字节高位开始的 0x1234
    Dbc::Signal motorola;
    motorola.intel = false;
    motorola.startBit = 7;
    motorola.length = 16;
    QCOMPARE(Dbc::rawValue(motorola, QByteArray::fromHex("1234")), double(0x1234));
    motorola.startBit = 3;
    motorola.length = 4;
    QCOMPARE(Dbc::rawValue(motorola, QByteArray::fromHex("0F")), 15.0);
    bool ok = true;
    motorola.startBit = 7;
    motorola.length = 16;
    Dbc::rawValue(motorola, QByteArray::fromHex("12"), &ok);  // 数据不够长
    QVERIFY(!ok);

    // 复用：Mode = 1 时只有 Volt，Mode = 2 时只有 Status.Temp
    frame.id = 0x18FF50E5;
    frame.extended = true;
    frame.data = QByteArray::fromHex("01E803");
    values.clear();
    QVERIFY(dbc.decode(frame, [&](int channel, double value) { values.insert(channel, value); }));
    QCOMPARE(values.value(3), 1.0);
    QVERIFY(std::abs(values.value(4) - 100.0) < 1e-9);
    QVERIFY(!values.contains(5));
    frame.data = QByteArray::fromHex("02F6");
    values.clear();
    dbc.decode(frame, [&](int channel, double value) { values.insert(channel, value); });
    QCOMPARE(values.value(5), -10.0);
    QVERIFY(!values.contains(4));
    // 不认识的 ID、标准 / 扩展搞错
    frame.extended = false;
    QVERIFY(!dbc.decode(frame, [](int, double) {}));
}

void TestCan::dbcErrors()
{
    Dbc dbc;
    QString error;
    QVERIFY(!dbc.parse(QStringLiteral("hello"), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!dbc.load(QStringLiteral("/no/such/file.dbc"), &error));
}

// SLCAN 字节 → CanDecoder → StreamDecoder：#CH 设好通道，每帧认识的报文出一帧(别的信号沿用上次的值)；
// 没有 .dbc 时每帧一行「123#…」
void TestCan::decoderThroughStream()
{
    auto dbc = std::make_shared<Dbc>();
    QVERIFY(dbc->parse(QString::fromUtf8(kDbc)));
    CanDecoder can;
    can.setDatabase(dbc);
    StreamDecoder decoder;
    QSignalSpy info(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    decoder.feed(can.start());
    QCOMPARE(info.count(), 1);
    QCOMPARE(info.at(0).at(0).value<QList<ChannelMeta>>().size(), 6);
    decoder.feed(can.feed("t1238B80B06FF5A000000\rt12"));
    decoder.feed(can.feed("38B80B06FF5A000000\r\aT18FF50E5301E803\r"));
    QList<QList<float>> got;
    for (const auto &args : frames)
        got += args.at(0).value<QList<QList<float>>>();
    QCOMPARE(got.size(), 3);
    QCOMPARE(got.at(0).at(0), 1500.0f);
    QVERIFY(std::isnan(got.at(0).at(3)));
    QCOMPARE(got.at(2).at(0), 1500.0f);  // 沿用
    QCOMPARE(got.at(2).at(4), 100.0f);
    QCOMPARE(can.frameCount(), 3);
    QCOMPARE(text.count(), 1);  // \a：适配器报错那一行

    CanDecoder raw;
    QVERIFY(raw.start().isEmpty());
    QCOMPARE(raw.feed("t7DF20201\rV1013\r"), QByteArray("7DF#0201\r\n"));
}

// 命令行里写的「123#…」(一行一帧)换成发给适配器的 SLCAN；写错的行报出来、其余照发
void TestCan::sendLines()
{
    QStringList errors;
    QCOMPARE(SlcanSource::encodeLines("123#0102\r\n18FF50E5#AA\n", &errors), QByteArray("t12320102\rT18FF50E51AA\r"));
    QVERIFY(errors.isEmpty());
    QCOMPARE(SlcanSource::encodeLines("hello\n7DF#R\n", &errors), QByteArray("r7DF0\r"));
    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.at(0).contains(QStringLiteral("hello")));
}

QTEST_MAIN(TestCan)
static Can::Frame frame(const char *text)
{
    QString error;
    const auto f = Can::parseText(QString::fromLatin1(text), &error);
    if (!f)
        qFatal("%s: %s", text, qPrintable(error));
    return *f;
}

void TestCan::canOpenDescribe()
{
    using CanProtocols::describeCanOpen;
    QCOMPARE(describeCanOpen(frame("000#0105")), QStringLiteral("NMT · 启动 · 节点 5"));
    QCOMPARE(describeCanOpen(frame("000#8100")), QStringLiteral("NMT · 复位节点 · 所有节点"));
    QCOMPARE(describeCanOpen(frame("080#")), QStringLiteral("SYNC"));
    QCOMPARE(describeCanOpen(frame("085#10230100")), QStringLiteral("EMCY · 节点 5 · 故障码 0x2310，错误寄存器 0x01"));
    QCOMPARE(describeCanOpen(frame("185#0102")), QStringLiteral("TPDO1 · 节点 5"));
    QCOMPARE(describeCanOpen(frame("305#0102")), QStringLiteral("RPDO2 · 节点 5"));
    QCOMPARE(describeCanOpen(frame("705#05")), QStringLiteral("心跳 · 节点 5 · 运行"));
    QCOMPARE(describeCanOpen(frame("77F#00")), QStringLiteral("心跳 · 节点 127 · 启动(boot-up)"));
    // SDO：写 0x6040:00 = 1000(加速传输，2 字节)、读 0x6041:00、读到的值、中止
    QCOMPARE(describeCanOpen(frame("605#2B406000E8030000")),
             QStringLiteral("SDO 请求 → 节点 5 · 写 0x6040:0x00 = 0x03E8 (1000)"));
    QCOMPARE(describeCanOpen(frame("605#4041600000000000")), QStringLiteral("SDO 请求 → 节点 5 · 读 0x6041:0x00"));
    QCOMPARE(describeCanOpen(frame("585#4B41600037060000")),
             QStringLiteral("SDO 应答 ← 节点 5 · 读到 0x6041:0x00 = 0x0637 (1591)"));
    QCOMPARE(describeCanOpen(frame("585#6040600000000000")), QStringLiteral("SDO 应答 ← 节点 5 · 写成功 0x6040:0x00"));
    QCOMPARE(describeCanOpen(frame("585#8000100002000106")),
             QStringLiteral("SDO 应答 ← 节点 5 · 中止 0x1000:0x00 · 只读，不能写"));
    // 扩展帧不归 CANopen 管
    QVERIFY(describeCanOpen(frame("18FF50E5#01")).isEmpty());
}

void TestCan::j1939Describe()
{
    // EEC1：优先级 3、源地址 0x00，转速 1500 rpm(12000 × 0.125)，实际扭矩 0 %
    const CanProtocols::J1939Id eec1 = CanProtocols::splitJ1939(0x0CF00400);
    QCOMPARE(eec1.priority, 3);
    QCOMPARE(eec1.pgn, quint32(61444));
    QCOMPARE(eec1.source, 0);
    QCOMPARE(eec1.destination, 0xFF);
    QCOMPARE(CanProtocols::describeJ1939(frame("0CF00400#FFFF7DE02EFFFFFF")),
             QStringLiteral("PGN 61444 EEC1 · 源 0x00 · 优先级 3 · 转速 1500.0 rpm，实际扭矩 0 %"));
    // PDU1：请求发给 0x21，要地址声明(PGN 60928)
    const CanProtocols::J1939Id request = CanProtocols::splitJ1939(0x18EA2100);
    QCOMPARE(request.pgn, quint32(59904));
    QCOMPARE(request.destination, 0x21);
    QCOMPARE(CanProtocols::describeJ1939(frame("18EA2100#00EE00")),
             QStringLiteral("PGN 59904 请求(Request) · 源 0x00 → 0x21 · 优先级 6 · 要 PGN 60928"));
    // 水温 90 °C(130 − 40)；车速 0xFF 表示没有，不写
    QVERIFY(CanProtocols::describeJ1939(frame("18FEEE00#82FFFFFFFFFFFFFF")).endsWith(QStringLiteral("水温 90 °C")));
    QVERIFY(!CanProtocols::describeJ1939(frame("18FEF100#FFFFFFFFFFFFFFFF")).contains(QStringLiteral("km/h")));
    // 标准帧不归 J1939 管
    QVERIFY(CanProtocols::describeJ1939(frame("123#01")).isEmpty());

    // 经解码器：命令行那一行后面跟着解读
    CanDecoder decoder;
    decoder.setLayer(CanProtocols::Layer::CanOpen);
    const QByteArray out = decoder.feed("t7051" "05\r");
    QCOMPARE(QString::fromUtf8(out), QStringLiteral("705#05  · 心跳 · 节点 5 · 运行\r\n"));
    QCOMPARE(CanProtocols::layerFromKey(CanProtocols::layerKey(CanProtocols::Layer::J1939)), CanProtocols::Layer::J1939);
    QCOMPARE(CanProtocols::layerFromKey(QStringLiteral("乱写")), CanProtocols::Layer::None);
}

// CAN 卡(Qt SerialBus)：用 Qt 自带的「虚拟 CAN」，一个 CanBusSource 和一个普通的设备在同一个通道上互发
void TestCan::canBusVirtual()
{
#ifndef VELIX_HAS_SERIALBUS
    QSKIP("没装 Qt SerialBus");
#else
    if (!CanBusSource::plugins().contains(QStringLiteral("virtualcan")))
        QSKIP("没有虚拟 CAN 插件");
    CanBusSource source;
    CanBusSource::Config config;
    config.plugin = QStringLiteral("virtualcan");
    config.interfaceName = QStringLiteral("can3");
    config.layer = QStringLiteral("canopen");
    QSignalSpy opened(&source, &DataSource::opened);
    QSignalSpy bytes(&source, &DataSource::bytesReceived);
    QString error;
    QVERIFY2(source.open(config, &error), qPrintable(error));
    QTRY_COMPARE(opened.size(), 1);
    QVERIFY(source.isOpen());

    std::unique_ptr<QCanBusDevice> peer(QCanBus::instance()->createDevice(QStringLiteral("virtualcan"), QStringLiteral("can3")));
    QVERIFY(peer);
    QVERIFY(peer->connectDevice());
    QTRY_COMPARE(peer->state(), QCanBusDevice::ConnectedState);
    QCanBusFrame heartbeat(0x705, QByteArray("\x05", 1));
    QVERIFY(peer->writeFrame(heartbeat));
    QTRY_VERIFY(!bytes.isEmpty());
    QByteArray all;
    for (const QList<QVariant> &signal : bytes)
        all += signal.first().toByteArray();
    QCOMPARE(QString::fromUtf8(all), QStringLiteral("705#05  · 心跳 · 节点 5 · 运行\r\n"));

    // 反过来：命令行写「18FF50E5#0102」，对面收到扩展帧
    QCOMPARE(source.write("18FF50E5#0102\n"), qint64(14));
    QTRY_VERIFY(peer->framesAvailable() > 0);
    const QCanBusFrame got = peer->readFrame();
    QCOMPARE(got.frameId(), quint32(0x18FF50E5));
    QVERIFY(got.hasExtendedFrameFormat());
    QCOMPARE(got.payload(), QByteArray("\x01\x02", 2));
    // 写错的行：报错，不发
    QSignalSpy errors(&source, &DataSource::errorOccurred);
    QCOMPARE(source.write("XYZ\n"), qint64(-1));
    QCOMPARE(errors.size(), 1);

    QSignalSpy closed(&source, &DataSource::closed);
    source.close();
    QVERIFY(!source.isOpen());
    QCOMPARE(closed.size(), 1);
    // 配置存取
    const CanBusSource::Config back = CanBusSource::Config::fromJson(config.toJson());
    QCOMPARE(back.interfaceName, config.interfaceName);
    QCOMPARE(back.layer, config.layer);
#endif
}

#include "tst_can.moc"
