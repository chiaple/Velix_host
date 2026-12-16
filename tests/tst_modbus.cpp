// Modbus 主站：报文拼装 / 解析(含 CRC、异常、错位重新同步)、点合并成段、数值换算，
// 以及 ModbusSource 跟一个假设备一轮一轮地读、写命令、超时提示
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <cmath>
#include <cstring>

#include "comm/checksum.h"
#include "data/channelstore.h"
#include "comm/modbus.h"
#include "comm/modbuscommand.h"
#include "comm/modbussource.h"

using namespace Modbus;

namespace {

// 假的 RTU 设备：收到请求按寄存器表回应答(也可以不回、回异常)
class FakeDevice : public DataSource
{
public:
    QHash<int, quint16> holding;
    QHash<int, bool> coils;
    bool silent = false;
    int exception = 0;
    int exceptionFunction = 0;
    QList<QByteArray> requests;

    void close() override { emit closed(); }
    bool isOpen() const override { return true; }
    QString description() const override { return QStringLiteral("假设备"); }
    qint64 write(const QByteArray &frame) override
    {
        requests.append(frame);
        if (silent)
            return frame.size();
        const quint8 slave = quint8(frame[0]);
        const quint8 function = quint8(frame[1]);
        const int address = (quint8(frame[2]) << 8) | quint8(frame[3]);
        const int count = (quint8(frame[4]) << 8) | quint8(frame[5]);
        QByteArray pdu;
        if (exception && (!exceptionFunction || function == exceptionFunction)) {
            pdu.append(char(function | 0x80));
            pdu.append(char(exception));
        } else if (function == 3 || function == 4) {
            pdu.append(char(function));
            pdu.append(char(count * 2));
            for (int i = 0; i < count; ++i) {
                const quint16 value = holding.value(address + i);
                pdu.append(char(value >> 8));
                pdu.append(char(value & 0xFF));
            }
        } else if (function == 1 || function == 2) {
            pdu.append(char(function));
            QByteArray bits((count + 7) / 8, '\0');
            for (int i = 0; i < count; ++i) {
                if (coils.value(address + i))
                    bits[i / 8] = char(quint8(bits[i / 8]) | (1 << (i % 8)));
            }
            pdu.append(char(bits.size()));
            pdu.append(bits);
        } else {
            if (function == 16)
                for (int i = 0; i < count; ++i)
                    holding[address + i] = quint16((quint8(frame[7 + 2 * i]) << 8) | quint8(frame[8 + 2 * i]));
            if (function == 15)
                for (int i = 0; i < count; ++i)
                    coils[address + i] = (quint8(frame[7 + i / 8]) >> (i % 8)) & 1;
            if (function == 6)
                holding[address] = quint16(count);
            if (function == 5)
                coils[address] = count == 0xFF00;
            pdu = frame.mid(1, 5);  // 写：回显
        }
        const QByteArray reply = rtuFrame(slave, pdu);
        // 分两半到，测一下拼包
        QTimer::singleShot(1, this, [this, reply] {
            emit bytesReceived(reply.left(3));
            emit bytesReceived(reply.mid(3));
        });
        return frame.size();
    }
};

// 从一帧 JustFloat 取出 float
QList<float> floatsOf(const QByteArray &frame)
{
    QList<float> values;
    for (qsizetype i = 0; i + 4 <= frame.size() - 4; i += 4) {
        float f = 0;
        std::memcpy(&f, frame.constData() + i, 4);
        values.append(f);
    }
    return values;
}

ModbusConfig config()
{
    ModbusConfig config;
    config.slave = 1;
    config.intervalMs = 20;
    config.timeoutMs = 60;
    Point speed;
    speed.name = QStringLiteral("转速");
    speed.unit = QStringLiteral("rpm");
    speed.address = 0;
    Point temp;
    temp.name = QStringLiteral("温度");
    temp.address = 2;
    temp.type = ValueType::Int16;
    temp.scale = 0.1;
    Point run;
    run.name = QStringLiteral("运行");
    run.function = Function::Coils;
    run.address = 3;
    config.points = {speed, temp, run};
    return config;
}

}  // namespace

class TestModbus : public QObject
{
    Q_OBJECT

private slots:
    void buildsFrames();
    void deviceState();
    void diagnostics();
    void tcpDeviceState();
    void trafficStatistics();
    void resetDuringRequest();
    void parsesCommands();
    void addressBase();
    void channelAddressBase();
    void writeCommandForPoint();
    void sourceRunsCommands();
    void rangePointsLikeModscan();
    void parsesResponses();
    void plansBlocks();
    void decodesAndEncodes();
    void configRoundTrip();
    void sourcePollsAndEmitsFrames();
    void waitForFirstSample();
    void sourceWritesAndReportsErrors();
};

void TestModbus::diagnostics()
{
    FakeDevice device;
    device.exception = 2;
    device.exceptionFunction = 3;
    ModbusSource source;
    auto cfg = config();
    cfg.addressBase = 1;
    source.openWithTransport(cfg, &device);
    QTRY_COMPARE_WITH_TIMEOUT(source.checkedPoints(), 3, 2000);
    QCOMPARE(source.deviceState(), ModbusSource::DeviceState::Online);
    QCOMPARE(source.failedPoints(), 2);
    QVERIFY(source.pointErrors().value(0).contains("1~3"));
    QVERIFY(source.pointErrors().value(0).contains("02"));
    QCOMPARE(source.pointErrors().value(1), source.pointErrors().value(0));
    QVERIFY(source.pointErrors().value(2).isEmpty());
    QVERIFY(source.diagnosticDetails().contains("地址不存在"));
    device.exceptionFunction = 0;
    device.exception = 8;
    QTRY_COMPARE_WITH_TIMEOUT(source.failedPoints(), 3, 2000);
    QTRY_VERIFY_WITH_TIMEOUT(source.pointErrors().value(0).contains("08"), 2000);
    QVERIFY(source.diagnosticDetails().contains("奇偶校验"));
    device.exceptionFunction = 6;
    device.exception = 11;
    QTRY_COMPARE_WITH_TIMEOUT(source.failedPoints(), 0, 2000);
    QVERIFY(source.pointErrors().isEmpty());
    source.write("W 40001 8\n");
    QTRY_VERIFY_WITH_TIMEOUT(source.commandError().contains("0B"), 2000);
    QCOMPARE(source.failedPoints(), 0);
    device.exception = 0;
    source.write("W 40001 8\n");
    QTRY_VERIFY_WITH_TIMEOUT(source.commandError().isEmpty(), 2000);
    QCOMPARE(source.deviceState(), ModbusSource::DeviceState::Online);
}

void TestModbus::deviceState()
{
    using State = ModbusSource::DeviceState;
    FakeDevice device;
    device.silent = true;
    ModbusSource source;
    QCOMPARE(source.deviceState(), State::Disconnected);
    int requestsAtTimeout = 0;
    connect(&source, &ModbusSource::deviceStateChanged, this, [&] {
        if (source.deviceState() == State::Unresponsive)
            requestsAtTimeout = device.requests.size();
    });
    source.openWithTransport(config(), &device);
    QCOMPARE(source.deviceState(), State::Waiting);
    QTRY_COMPARE_WITH_TIMEOUT(source.deviceState(), State::Unresponsive, 2000);
    QCOMPARE(requestsAtTimeout, 3);
    QVERIFY(source.isOpen());

    // 广播不等待应答，其他站的超时或成功也不能改变本站状态。
    QSignalSpy results(&source, &ModbusSource::writeResult);
    source.write("W @0 40001 1\n");
    QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty(), 2000);
    QCOMPARE(source.deviceState(), State::Unresponsive);
    device.silent = false;
    device.exception = 2;
    QTRY_COMPARE_WITH_TIMEOUT(source.deviceState(), State::Online, 2000);
    device.exception = 0;
    device.silent = true;
    QTRY_COMPARE_WITH_TIMEOUT(source.deviceState(), State::Unresponsive, 2000);
    device.silent = false;
    QTRY_COMPARE_WITH_TIMEOUT(source.deviceState(), State::Online, 2000);
    source.close();
    QCOMPARE(source.deviceState(), State::Disconnected);
    source.openWithTransport(config(), &device);
    QCOMPARE(source.deviceState(), State::Waiting);
    QTRY_COMPARE_WITH_TIMEOUT(source.deviceState(), State::Online, 2000);
}

void TestModbus::tcpDeviceState()
{
    using State = ModbusSource::DeviceState;
    FakeDevice device;
    device.silent = true;
    ModbusSource source;
    auto cfg = config();
    cfg.mode = ModbusConfig::Mode::Tcp;
    cfg.points.resize(1);
    cfg.intervalMs = 5000;
    cfg.timeoutMs = 500;
    source.openWithTransport(cfg, &device);
    QCOMPARE(source.deviceState(), State::Waiting);
    const auto data = QByteArray::fromHex("03020001");
    QCOMPARE(source.statistics().tx, 1u);
    QCOMPARE(source.statistics().txBytes, 12u);
    emit device.bytesReceived(tcpFrame(1, 2, data));
    QCOMPARE(source.statistics().rx, 0u);
    QCOMPARE(source.deviceState(), State::Waiting);
    emit device.bytesReceived(tcpFrame(1, 1, data));
    QCOMPARE(source.statistics().rx, 1u);
    QCOMPARE(source.statistics().rxBytes, 22u);
    QCOMPARE(source.deviceState(), State::Online);
    source.write("R @2 40001\n");
    source.write("R @2 40001\n");
    source.write("R @2 40001\n");
    QSignalSpy results(&source, &ModbusSource::writeResult);
    QTRY_COMPARE_WITH_TIMEOUT(results.size(), 3, 3000);
    QCOMPARE(source.deviceState(), State::Online);
}

void TestModbus::trafficStatistics()
{
    FakeDevice device;
    ModbusSource source;
    auto cfg = config();
    cfg.intervalMs = 30000;
    cfg.timeoutMs = 250;
    source.openWithTransport(cfg, &device);
    const auto &stats = source.statistics();
    // 一轮包含两段请求，每个应答分两包到达。
    QTRY_COMPARE_WITH_TIMEOUT(stats.rx, 2u, 2000);
    QCOMPARE(stats.tx, 2u);
    QCOMPARE(stats.txBytes, 16u);
    QCOMPARE(stats.successPercent(), 100.0);
    QVERIFY(stats.averageResponseMs() > 0);
    QVERIFY(stats.maxResponseMs >= stats.averageResponseMs());

    source.write("W 40001 7\n");
    QTRY_COMPARE_WITH_TIMEOUT(stats.rx, 3u, 2000);
    device.exception = 2;
    source.write("R @2 40001\n");
    QTRY_COMPARE_WITH_TIMEOUT(stats.exceptions, 1u, 2000);
    QCOMPARE(stats.rx, 4u);
    QCOMPARE(stats.successPercent(), 75.0);

    device.silent = true;
    source.write("W @0 40001 1\n");
    QTRY_COMPARE_WITH_TIMEOUT(stats.broadcasts, 1u, 2000);
    source.write("R 40001\n");
    QTRY_COMPARE_WITH_TIMEOUT(stats.tx, 6u, 2000);
    QCOMPARE(stats.completed(), 4u);
    QCOMPARE(stats.successPercent(), 75.0);
    QTRY_COMPARE_WITH_TIMEOUT(stats.timeouts, 1u, 2000);
    QCOMPARE(stats.rx, 4u);
    QCOMPARE(stats.successPercent(), 60.0);
    QCOMPARE(stats.txBytes, 48u);
    source.close();
    QCOMPARE(stats.tx, 6u);
    QCOMPARE(stats.timeouts, 1u);
    source.openWithTransport(cfg, &device);
    QCOMPARE(stats.tx, 1u);
    QCOMPARE(stats.rx, 0u);
    QCOMPARE(stats.completed(), 0u);
    QCOMPARE(stats.broadcasts, 0u);
    QCOMPARE(stats.rxBytes, 0u);
    QCOMPARE(stats.maxResponseMs, 0.0);
}

void TestModbus::resetDuringRequest()
{
    FakeDevice device;
    device.silent = true;
    ModbusSource source;
    auto cfg = config();
    cfg.points.resize(1);
    cfg.intervalMs = 30000;
    source.openWithTransport(cfg, &device);
    const auto &stats = source.statistics();
    QCOMPARE(stats.tx, 1u);
    source.resetStatistics();
    emit device.bytesReceived(rtuFrame(1, QByteArray::fromHex("03020001")));
    QCOMPARE(source.deviceState(), ModbusSource::DeviceState::Online);
    QCOMPARE(stats.tx, 0u);
    QCOMPARE(stats.completed(), 0u);
    QCOMPARE(stats.txBytes, 0u);
    source.write("R 40001\n");
    QTRY_COMPARE_WITH_TIMEOUT(stats.timeouts, 1u, 2000);
    QCOMPARE(stats.tx, 1u);
    QCOMPARE(stats.successPercent(), 0.0);
    source.resetStatistics();
    QCOMPARE(stats.rxBytes, 0u);
    QCOMPARE(stats.timeouts, 0u);
}

void TestModbus::buildsFrames()
{
    QCOMPARE(rtuFrame(1, readRequest(Function::HoldingRegisters, 0, 10)).toHex(' '),
             QByteArray("01 03 00 00 00 0a c5 cd"));
    QCOMPARE(tcpFrame(7, 1, readRequest(Function::InputRegisters, 0x10, 2)).toHex(' '),
             QByteArray("00 07 00 00 00 06 01 04 00 10 00 02"));
    QCOMPARE(writeSingleCoil(3, true).toHex(' '), QByteArray("05 00 03 ff 00"));
    QCOMPARE(writeMultipleRegisters(1, {0x1234, 0x5678}).toHex(' '), QByteArray("10 00 01 00 02 04 12 34 56 78"));
}

void TestModbus::parsesResponses()
{
    const QByteArray ok = rtuFrame(1, QByteArray::fromHex("03 04 00 2a 00 01"));
    // 没收全
    QCOMPARE(parseRtu(ok.left(5), 1, 3).result, Parse::Incomplete);
    Response response = parseRtu(ok, 1, 3);
    QCOMPARE(response.result, Parse::Ok);
    QCOMPARE(response.consumed, ok.size());
    QCOMPARE(response.data.toHex(' '), QByteArray("00 2a 00 01"));
    // 前面有一个垃圾字节：丢掉一个再找
    response = parseRtu(QByteArray("\x07", 1) + ok, 1, 3);
    QCOMPARE(response.result, Parse::Bad);
    QCOMPARE(response.consumed, 1);
    // CRC 错
    QByteArray broken = ok;
    broken[broken.size() - 1] = char(broken.at(broken.size() - 1) ^ 0x55);
    QCOMPARE(parseRtu(broken, 1, 3).result, Parse::Bad);
    // 异常应答
    response = parseRtu(rtuFrame(1, QByteArray::fromHex("83 02")), 1, 3);
    QCOMPARE(response.result, Parse::Exception);
    QCOMPARE(response.exceptionCode, 2);
    QCOMPARE(exceptionText(2), QStringLiteral("地址不存在"));
    // 写的应答是回显
    response = parseRtu(rtuFrame(1, writeSingleRegister(5, 100)), 1, 6);
    QCOMPARE(response.result, Parse::Ok);
    // TCP：事务号对不上整条丢掉
    const QByteArray tcp = tcpFrame(3, 1, QByteArray::fromHex("03 02 01 00"));
    QCOMPARE(parseTcp(tcp, 3, 3).data.toHex(), QByteArray("0100"));
    response = parseTcp(tcp, 4, 3);
    QCOMPARE(response.result, Parse::Bad);
    QCOMPARE(response.consumed, tcp.size());
}

void TestModbus::plansBlocks()
{
    QList<Point> points(4);
    points[0].address = 0;
    points[1].address = 5;
    points[1].type = ValueType::Float32;  // 5、6 两个寄存器
    points[2].address = 100;              // 离太远：单独一段
    points[3].function = Function::InputRegisters;
    points[3].address = 1;
    const QList<Block> blocks = planBlocks(points);
    QCOMPARE(blocks.size(), 3);
    QCOMPARE(blocks[0].start, 0);
    QCOMPARE(blocks[0].count, 7);
    QCOMPARE(blocks[0].points, QList<int>({0, 1}));
    QCOMPARE(blocks[1].start, 100);
    QCOMPARE(blocks[2].function, Function::InputRegisters);
    // 一次最多 125 个寄存器
    QList<Point> many(2);
    many[1].address = 124;
    many[1].type = ValueType::UInt32;
    QCOMPARE(planBlocks(many, 200).size(), 2);
}

void TestModbus::decodesAndEncodes()
{
    Block block;
    block.start = 10;
    block.count = 4;
    Point point;
    point.address = 10;
    point.type = ValueType::Int16;
    const QByteArray data = QByteArray::fromHex("ff 9c 41 48 00 00 12 34");
    QCOMPARE(decode(point, block, data), -100.0);
    // float 12.5 = 0x41480000，ABCD
    point.address = 11;
    point.type = ValueType::Float32;
    QCOMPARE(decode(point, block, data), 12.5);
    // CDAB：0x00004148 换个顺序
    point.address = 12;
    point.type = ValueType::UInt32;
    point.order = WordOrder::CDAB;
    QCOMPARE(decode(point, block, data), double(0x12340000));
    // 越界：NaN
    point.address = 13;
    QVERIFY(std::isnan(decode(point, block, data)));
    // 缩放
    point.address = 10;
    point.type = ValueType::UInt16;
    point.scale = 0.1;
    point.offset = -10;
    QCOMPARE(qRound(decode(point, block, data) * 10), qRound((0xff9c * 0.1 - 10) * 10));
    // 写：工程值 -> 寄存器
    QCOMPARE(encode(point, 0), QList<quint16>({100}));
    point.type = ValueType::Float32;
    point.scale = 1;
    point.offset = 0;
    point.order = WordOrder::ABCD;
    QCOMPARE(encode(point, 12.5), QList<quint16>({0x4148, 0x0000}));
    point.order = WordOrder::CDAB;
    QCOMPARE(encode(point, 12.5), QList<quint16>({0x0000, 0x4148}));
    // 线圈
    Point coil;
    coil.function = Function::Coils;
    coil.address = 9;
    Block bits;
    bits.function = Function::Coils;
    bits.start = 0;
    bits.count = 10;
    QCOMPARE(decode(coil, bits, QByteArray::fromHex("00 02")), 1.0);
}

void TestModbus::configRoundTrip()
{
    ModbusConfig original = config();
    original.mode = ModbusConfig::Mode::Tcp;
    original.points[0].order = WordOrder::CDAB;
    const ModbusConfig loaded = ModbusConfig::fromJson(original.toJson());
    QCOMPARE(loaded.mode, ModbusConfig::Mode::Tcp);
    QCOMPARE(loaded.points.size(), 3);
    QCOMPARE(loaded.points[1].name, QStringLiteral("温度"));
    QCOMPARE(loaded.points[1].scale, 0.1);
    QCOMPARE(loaded.points[2].function, Function::Coils);
    QCOMPARE(loaded.points[0].order, WordOrder::CDAB);
}

void TestModbus::waitForFirstSample()
{
    FakeDevice device;
    device.silent = true;
    ModbusSource source;
    QSignalSpy bytes(&source, &DataSource::bytesReceived);
    source.openWithTransport(config(), &device);
    QTRY_VERIFY_WITH_TIMEOUT(source.statistics().timeouts >= 3, 2000);
    QCOMPARE(bytes.size(), 1); // 只有 #CH / #DT，尚未采集

    device.silent = false;
    device.exception = 2;
    QTRY_VERIFY_WITH_TIMEOUT(source.statistics().exceptions >= 3, 2000);
    QCOMPARE(bytes.size(), 1);
    // 仅线圈读到有效的 0，保持寄存器仍然异常，也应启动采集。
    device.exceptionFunction = 3;
    QTRY_VERIFY_WITH_TIMEOUT(bytes.size() >= 2, 2000);
    const auto first = floatsOf(bytes.at(1).first().toByteArray());
    QCOMPARE(first.size(), 3);
    QVERIFY(std::isnan(first.at(0)));
    QCOMPARE(first.at(2), 0.f);

    device.silent = true;
    const auto count = bytes.size();
    QTRY_VERIFY_WITH_TIMEOUT(bytes.size() >= count + 2, 2000);
    QVERIFY(std::isnan(floatsOf(bytes.last().first().toByteArray()).at(2)));
    source.close();
    bytes.clear();
    source.openWithTransport(config(), &device);
    QTRY_VERIFY_WITH_TIMEOUT(source.statistics().timeouts >= 3, 2000);
    QCOMPARE(bytes.size(), 1);
}

void TestModbus::sourcePollsAndEmitsFrames()
{
    FakeDevice device;
    device.holding = {{0, 1500}, {2, quint16(qint16(-123))}};
    device.coils = {{3, true}};
    ModbusSource source;
    QSignalSpy bytes(&source, &DataSource::bytesReceived);
    source.openWithTransport(config(), &device);
    QVERIFY(source.isOpen());
    // 第一条是通道名、间隔
    QVERIFY(bytes.size() >= 1);
    QCOMPARE(bytes.at(0).at(0).toByteArray(), QStringLiteral("#CH 转速[rpm],温度,运行\r\n#DT 20ms\r\n").toUtf8());
    // 等两轮
    QTRY_VERIFY_WITH_TIMEOUT(bytes.size() >= 3, 2000);
    const QList<float> values = floatsOf(bytes.at(1).at(0).toByteArray());
    QCOMPARE(values.size(), 3);
    QCOMPARE(values[0], 1500.0f);
    QCOMPARE(qRound(values[1] * 10), -123);
    QCOMPARE(values[2], 1.0f);
    // 按功能码排：先读线圈 3，再一次读保持寄存器 0~2
    QCOMPARE(device.requests.at(0).toHex(' ').left(17), QByteArray("01 01 00 03 00 01"));
    QCOMPARE(device.requests.at(1).toHex(' ').left(17), QByteArray("01 03 00 00 00 03"));
}

void TestModbus::sourceWritesAndReportsErrors()
{
    FakeDevice device;
    ModbusSource source;
    QSignalSpy notices(&source, &DataSource::notice);
    QSignalSpy bytes(&source, &DataSource::bytesReceived);
    QSignalSpy results(&source, &ModbusSource::writeResult);
    source.openWithTransport(config(), &device);

    // 按名字写：转速是 uint16 保持寄存器 -> 06
    source.write("W 转速 1200\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.holding.value(0) == 1200, 2000);
    // 给自动化的结果：固定格式一行
    QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty(), 2000);
    QCOMPARE(results.last().at(0).toString(), QStringLiteral("MODBUS OK 转速 1200"));
    QTRY_VERIFY_WITH_TIMEOUT(notices.last().at(0).toString().contains(QStringLiteral("已写入 转速 = 1200")), 2000);
    // 不在读取列表里的地址：Modscan 写法 40101 = 第 100 号保持寄存器，00005 = 第 4 号线圈；只写编号是从 0 数的
    source.write("W 40101 7\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.holding.value(100) == 7, 2000);
    QTRY_VERIFY_WITH_TIMEOUT(notices.last().at(0).toString().contains(QStringLiteral("40101")), 2000);
    source.write("W 00005 1\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.coils.value(4), 2000);
    source.write("W 99 3\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.holding.value(99) == 3, 2000);
    QTRY_COMPARE_WITH_TIMEOUT(results.last().at(0).toString(), QStringLiteral("MODBUS OK 99 3"), 2000);
    source.write("W 40101 1.5\n");  // 按地址写不了小数
    QVERIFY(notices.last().at(0).toString().contains(QStringLiteral("整数")));
    QVERIFY(results.last().at(0).toString().startsWith(QStringLiteral("MODBUS FAIL W 40101 1.5 ")));
    // 看不懂的、只读的
    source.write("hello");
    QVERIFY(notices.last().at(0).toString().contains(QStringLiteral("无法识别")));

    // 轮询异常由底栏诊断展示，采样仍为空，终端不刷屏。
    device.silent = true;
    const int before = int(bytes.size());
    const auto noticeCount = notices.size();
    QTRY_VERIFY_WITH_TIMEOUT(bytes.size() >= before + 2, 3000);
    QVERIFY(std::isnan(floatsOf(bytes.last().at(0).toByteArray()).at(0)));
    QVERIFY(source.pointErrors().value(0).contains(QStringLiteral("超时")));
    device.silent = false;
    QTRY_COMPARE_WITH_TIMEOUT(source.failedPoints(), 0, 3000);
    device.exception = 2;
    QTRY_VERIFY_WITH_TIMEOUT(source.pointErrors().value(0).contains(QStringLiteral("地址不存在")), 3000);
    QCOMPARE(notices.size(), noticeCount);
    // 写的时候设备回异常码：给自动化 MODBUS FAIL，带上原因
    source.write("W 40101 8\n");
    QTRY_VERIFY_WITH_TIMEOUT(results.last().at(0).toString().startsWith(QStringLiteral("MODBUS FAIL 40101 8 ")), 3000);
    QVERIFY(results.last().at(0).toString().contains(QStringLiteral("地址不存在")));
}

// 按地址范围添加：名字跟 Modscan 一样(40001 ……)，32 位类型每两个地址一个点，超出 65535 的不要
void TestModbus::rangePointsLikeModscan()
{
    QCOMPARE(Modbus::modscanName(Modbus::Function::HoldingRegisters, 0), QStringLiteral("40001"));
    QCOMPARE(Modbus::modscanName(Modbus::Function::InputRegisters, 9), QStringLiteral("30010"));
    QCOMPARE(Modbus::modscanName(Modbus::Function::Coils, 0), QStringLiteral("00001"));
    QCOMPARE(Modbus::modscanName(Modbus::Function::DiscreteInputs, 99), QStringLiteral("10100"));
    QCOMPARE(Modbus::modscanName(Modbus::Function::HoldingRegisters, 9999), QStringLiteral("410000"));

    QList<Modbus::Point> points = Modbus::rangePoints(Modbus::Function::HoldingRegisters, 100, 3, Modbus::ValueType::Int16);
    QCOMPARE(points.size(), 3);
    QCOMPARE(points.at(0).name, QStringLiteral("40101"));
    QCOMPARE(points.at(2).address, 102);
    QCOMPARE(points.at(2).type, Modbus::ValueType::Int16);
    points = Modbus::rangePoints(Modbus::Function::HoldingRegisters, 0, 3, Modbus::ValueType::Float32);
    QCOMPARE(points.at(1).address, 2);
    QCOMPARE(points.at(1).name, QStringLiteral("40003"));
    // 开关量没有数据类型
    points = Modbus::rangePoints(Modbus::Function::Coils, 0, 2, Modbus::ValueType::Float32);
    QCOMPARE(points.at(0).type, Modbus::ValueType::UInt16);
    // 到头了：只给放得下的
    QCOMPARE(Modbus::rangePoints(Modbus::Function::HoldingRegisters, 65534, 5, Modbus::ValueType::UInt16).size(), 2);
    QCOMPARE(Modbus::rangePoints(Modbus::Function::HoldingRegisters, 65535, 2, Modbus::ValueType::UInt32).size(), 0);
}

// 通道右键「写入值…」：点名能当目标就写点名；带空格的写 Modscan 地址并带上类型、字节序；只读的表不能写
void TestModbus::writeCommandForPoint()
{
    Modbus::Point speed;
    speed.name = QStringLiteral("转速");
    speed.address = 100;
    speed.type = Modbus::ValueType::Float32;
    speed.order = Modbus::WordOrder::CDAB;
    QCOMPARE(Modbus::writeCommand(speed, QStringLiteral("12.5")), QStringLiteral("W 转速 12.5"));
    Modbus::CommandRequest request;
    QString error;
    QVERIFY2(Modbus::parseCommand(Modbus::writeCommand(speed, QStringLiteral("12.5")), {speed}, &request, &error), qPrintable(error));
    QCOMPARE(request.function, quint8(16));

    Modbus::Point spaced = speed;
    spaced.name = QStringLiteral("电机 转速");
    QCOMPARE(Modbus::writeCommand(spaced, QStringLiteral("1.5")), QStringLiteral("W 40101 1.5 float cdab"));
    QVERIFY2(Modbus::parseCommand(Modbus::writeCommand(spaced, QStringLiteral("1.5")), {spaced}, &request, &error), qPrintable(error));

    Modbus::Point coil;
    coil.function = Modbus::Function::Coils;
    coil.address = 4;
    coil.name = QString();
    QCOMPARE(Modbus::writeCommand(coil, QStringLiteral("1")), QStringLiteral("W 00005 1"));
    QVERIFY(Modbus::isWritable(coil) && Modbus::isWritable(speed));
    Modbus::Point input;
    input.function = Modbus::Function::InputRegisters;
    QVERIFY(!Modbus::isWritable(input));
    input.function = Modbus::Function::DiscreteInputs;
    QVERIFY(!Modbus::isWritable(input));
}

QTEST_GUILESS_MAIN(TestModbus)
// 命令解析(#15)：功能码、站号、地址写法、类型、多值、原始帧
void TestModbus::channelAddressBase()
{
    ChannelStore store(100);
    Point speed;
    speed.address = 5403;
    speed.name = "转速";
    QCOMPARE(speed.displayName(1), speed.name);
    QCOMPARE(speed.displayName(0), speed.name);
    Point generated = speed;
    generated.name = "保持寄存器 5404";
    QCOMPARE(Point::fromJson(generated.toJson()).displayName(0), generated.name);
    auto legacy = generated.toJson();
    legacy.remove("generatedName");
    QCOMPARE(Point::fromJson(legacy).displayName(0), QString("保持寄存器 5403"));
    const auto key = modscanName(speed.function, speed.address);
    store.setAddresses({key, "45405"});
    store.setAddressLabels({{key, "5404"}, {"45405", "5405"}});
    store.applyMeta({{"RPM", "rpm"}, {"温度", "C"}});
    store.setAlias(0, "转速");
    store.appendFrames({{1500, 25}});
    const auto color = store.channel(0).color;
    QCOMPARE(store.channel(0).displayAddress(), QString("5404"));
    store.setAddressLabels({{key, "5403"}, {"45405", "5404"}});
    QCOMPARE(store.channel(0).displayAddress(), QString("5403"));
    QCOMPARE(store.channel(1).displayAddress(), QString("5404"));
    QCOMPARE(store.channel(0).name, QString("转速"));
    QCOMPARE(store.channel(0).unit, QString("rpm"));
    QCOMPARE(store.channel(0).color, color);
    QCOMPARE(store.latestValue(0), 1500.f);
    store.setAddressLabels({{key, "5403"}}, {"保持寄存器 5403"});
    QCOMPARE(store.channel(0).name, QString("转速"));
    store.setAlias(0, {});
    QCOMPARE(store.channel(0).name, QString("保持寄存器 5403"));
    QCOMPARE(store.findChannel(key), 0);
    QCOMPARE(store.channel(0).address, key);
    CommandRequest r;
    QString error;
    for (int base : {0, 1}) {
        QVERIFY(parseCommand(writeCommand(speed, "1500"), {speed}, &r, &error, base));
        QCOMPARE(r.pdu, QByteArray::fromHex("06151b05dc"));
    }
}

void TestModbus::addressBase()
{
    auto cfg = config();
    QCOMPARE(ModbusConfig::fromJson({}).addressBase, 0);
    cfg.addressBase = 1;
    const auto loaded = ModbusConfig::fromJson(cfg.toJson());
    QCOMPARE(loaded.addressBase, 1);
    QCOMPARE(loaded.points.first().address, cfg.points.first().address);

    CommandRequest r;
    QString error;
    const auto parse = [&](const QString &line, int base = 1) {
        return parseCommand(line, loaded.points, &r, &error, base);
    };
    QVERIFY(parse("R03 5409 1", 0));
    QCOMPARE(r.what, QString("5409"));
    const auto readPdu = r.pdu;
    QVERIFY(parse("R03 5410 1", 1));
    QCOMPARE(r.what, QString("5410"));
    QCOMPARE(r.pdu, readPdu);
    QVERIFY(parse("W06 @1 5410 1", 1));
    QVERIFY(r.what.contains("5410"));
    QVERIFY(parse("W06 @1 6403 1", 0));
    const auto expected = QByteArray::fromHex("0619030001");
    QCOMPARE(r.pdu, expected);
    for (const auto *line : {"W06 @1 6404 1", "W06 46404 1", "W06 0x1903 1", "RAW 06 19 03 00 01"}) {
        QVERIFY2(parse(line), qPrintable(error));
        QCOMPARE(r.pdu, expected);
    }
    QVERIFY(parse("W 转速 1"));
    QCOMPARE(r.pdu, QByteArray::fromHex("0600000001"));
    QVERIFY(parse("W05 1 1"));
    QCOMPARE(r.pdu, QByteArray::fromHex("050000ff00"));
    QVERIFY(!parse("R03 0 1"));
    QVERIFY(parse("R03 65536 1"));
    QCOMPARE(r.pdu, QByteArray::fromHex("03ffff0001"));
    QVERIFY(!parse("R03 65537 1"));
    QCOMPARE(rebaseCommand("W @1 6403 ${value}", {}, 0, 1), QString("W @1 6404 ${value}"));
    QCOMPARE(rebaseCommand("R03 6404 2", {}, 1, 0), QString("R03 6403 2"));
    QCOMPARE(rebaseCommand("W 46404 1", {}, 0, 1), QString("W 46404 1"));
    QVERIFY(parse(rebaseCommand("W 9999 1", {}, 0, 1)));
    QCOMPARE(r.pdu, QByteArray::fromHex("06270f0001"));

    FakeDevice device;
    ModbusSource source;
    source.openWithTransport(loaded, &device);
    source.write("W06 @1 6404 1\n");
    QTRY_COMPARE_WITH_TIMEOUT(device.holding.value(6403), 1, 2000);
    QCOMPARE(device.holding.value(6404), 0);
}

void TestModbus::parsesCommands()
{
    const QList<Point> points = config().points;
    CommandRequest r;
    QString error;
    const auto parse = [&](const char *line) { return parseCommand(QString::fromUtf8(line), points, &r, &error); };
    QVERIFY(parse("W 转速 1200"));
    QCOMPARE(r.function, quint8(6));
    QVERIFY(parse("W16 转速 1200"));  // 强制 16
    QCOMPARE(r.pdu.toHex(' '), QByteArray("10 00 00 00 01 02 04 b0"));
    QVERIFY(parse("W @3 40101 1,2,3"));  // 多值 -> 16，独立站号
    QCOMPARE(r.function, quint8(16));
    QCOMPARE(r.slave, 3);
    QCOMPARE(r.pdu.toHex(' '), QByteArray("10 00 64 00 03 06 00 01 00 02 00 03"));
    QVERIFY(parse("W 0x0100 0x1234"));  // 十六进制地址和值
    QCOMPARE(r.pdu.toHex(' '), QByteArray("06 01 00 12 34"));
    QVERIFY(parse("W 40001 1.5 float32 cdab"));
    QCOMPARE(r.pdu.toHex(' '), QByteArray("10 00 00 00 02 04 00 00 3f c0"));
    QVERIFY(parse("W 00001 1,0,1"));  // 多个线圈 -> 15
    QCOMPARE(r.pdu.toHex(' '), QByteArray("0f 00 00 00 03 01 05"));
    QVERIFY(parse("W15 运行 1"));
    QCOMPARE(r.function, quint8(15));
    QVERIFY(parse("W05 5 1"));  // 编号 + 功能码 05 = 第 5 号线圈
    QCOMPARE(r.pdu.toHex(' '), QByteArray("05 00 05 ff 00"));
    QVERIFY(parse("R 30001 2"));
    QCOMPARE(r.pdu.toHex(' '), QByteArray("04 00 00 00 02"));
    QVERIFY(parse("R03 @2 0x10 2 float32"));
    QCOMPARE(r.pdu.toHex(' '), QByteArray("03 00 10 00 04"));
    QVERIFY(parse("R 温度"));
    QCOMPARE(decodeRead(r, QByteArray::fromHex("ff 85")), QStringList{QStringLiteral("-12.3")});
    QVERIFY(parse("R 40001 2 hex"));
    QCOMPARE(decodeRead(r, QByteArray::fromHex("00 0a ab cd")), (QStringList{QStringLiteral("0x000A"), QStringLiteral("0xABCD")}));
    QVERIFY(parse("RAW 03 00 00 00 02"));
    QCOMPARE(r.kind, CommandRequest::Kind::Raw);
    QCOMPARE(r.function, quint8(3));

    QVERIFY(!parse("W 30001 5"));        // 输入寄存器只读
    QVERIFY(!parse("W06 40001 1,2"));    // 06 只能一个
    QVERIFY(!parse("W05 40001 1"));      // 地址和功能码不符
    QVERIFY(!parse("W 40001 70000"));    // 超出 uint16
    QVERIFY(!parse("W 40001 1.5"));      // 按地址写整数类型不能有小数
    QVERIFY(!parse("R @0 40001"));       // 广播不能读
    QVERIFY(!parse("R 40001 200"));      // 超过 125 个寄存器
    QVERIFY(!parse("W @300 40001 1"));
    QVERIFY(!parse("RAW 0"));
    QVERIFY(!parse("W 不存在 1"));
    QVERIFY(parse("W 40001 -5"));       // 负数按 int16
    QCOMPARE(r.pdu.toHex(' '), QByteArray("06 00 00 ff fb"));
}

void TestModbus::sourceRunsCommands()
{
    FakeDevice device;
    device.holding = {{4, 0x3fc0}, {5, 0x0000}, {6, 7}};
    ModbusSource source;
    QSignalSpy results(&source, &ModbusSource::writeResult);
    source.openWithTransport(config(), &device);

    source.write("R 40005 float32\n");
    QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty() && results.last().at(0).toString().startsWith("MODBUS READ"), 2000);
    QCOMPARE(results.last().at(0).toString(), QStringLiteral("MODBUS READ 40005 1.5"));
    source.write("R 40007 hex\n");
    QTRY_COMPARE_WITH_TIMEOUT(results.last().at(0).toString(), QStringLiteral("MODBUS READ 40007 0x0007"), 2000);
    source.write("W 00011 1,1\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.coils.value(10) && device.coils.value(11), 2000);
    source.write("W @7 40021 1,2\n");
    QTRY_VERIFY_WITH_TIMEOUT(device.holding.value(21) == 2, 2000);
    bool sawSlave7 = false;
    for (const QByteArray &frame : std::as_const(device.requests))
        sawSlave7 = sawSlave7 || (quint8(frame[0]) == 7 && quint8(frame[1]) == 16);
    QVERIFY(sawSlave7);
    QTRY_COMPARE_WITH_TIMEOUT(results.last().at(0).toString(), QStringLiteral("MODBUS OK 40021 1,2"), 2000);
    source.write("RAW 03 00 06 00 01\n");
    QTRY_COMPARE_WITH_TIMEOUT(results.last().at(0).toString(), QStringLiteral("MODBUS RAW 03 02 00 07"), 2000);
    // 广播：不等应答
    const int count = int(results.size());
    source.write("W @0 40031 9\n");
    QTRY_VERIFY_WITH_TIMEOUT(results.size() > count, 2000);
    QCOMPARE(results.last().at(0).toString(), QStringLiteral("MODBUS OK 40031 9"));
}

#include "tst_modbus.moc"
