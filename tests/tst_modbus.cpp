// Modbus 主站：报文拼装 / 解析(含 CRC、异常、错位重新同步)、点合并成段、数值换算，
// 以及 ModbusSource 跟一个假设备一轮一轮地读、写命令、超时提示
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <cmath>
#include <cstring>

#include "comm/checksum.h"
#include "comm/modbus.h"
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
        if (exception) {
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
    void rangePointsLikeModscan();
    void parsesResponses();
    void plansBlocks();
    void decodesAndEncodes();
    void configRoundTrip();
    void sourcePollsAndEmitsFrames();
    void sourceWritesAndReportsErrors();
};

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
    QVERIFY(notices.last().at(0).toString().contains(QStringLiteral("看不懂")));

    // 设备不回：提示一次超时，值是空的
    device.silent = true;
    const int before = int(bytes.size());
    QTRY_VERIFY_WITH_TIMEOUT(bytes.size() >= before + 2, 3000);
    QVERIFY(std::isnan(floatsOf(bytes.last().at(0).toByteArray()).at(0)));
    int timeouts = 0;
    for (const QList<QVariant> &n : std::as_const(notices))
        timeouts += n.at(0).toString().contains(QStringLiteral("超时")) ? 1 : 0;
    QCOMPARE(timeouts, 2);  // 两段各一次，不重复刷
    // 恢复：提示恢复正常
    device.silent = false;
    QTRY_VERIFY_WITH_TIMEOUT(notices.last().at(0).toString().contains(QStringLiteral("恢复正常")), 3000);
    // 异常码
    device.exception = 2;
    QTRY_VERIFY_WITH_TIMEOUT(notices.last().at(0).toString().contains(QStringLiteral("地址不存在")), 3000);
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

QTEST_GUILESS_MAIN(TestModbus)
#include "tst_modbus.moc"
