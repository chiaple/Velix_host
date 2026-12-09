// 指令台：分组、拖动排序(moveTo)、组改名、存取 JSON(老文件兼容)、循环发送的定时器
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include "data/commandloop.h"
#include "data/commandstore.h"
#include "data/hexvalue.h"

class TestCommands : public QObject
{
    Q_OBJECT
private slots:
    void groupsInFirstAppearanceOrder();
    void moveWithinAndAcrossGroups();
    void moveToNewGroupGoesLast();
    void renameGroup();
    void jsonRoundTripAndOldFiles();
    void loopSendsImmediatelyThenRepeats();
    void loopStopsWhenCommandRemoved();
    void loopFollowsIntervalChange();
    void stopAll();
    void unescape();
    void escapeForDisplay();
    void appendsChecksum();
    void checksumJsonRoundTrip();
    void hexValueEncoding();
    void hexValueFill();
    void commandFillsValue();
    void modbusFormat();
};

static QString addCommand(CommandStore &store, const QString &name, const QString &group = {}, int intervalMs = 1000)
{
    Command command;
    command.name = name;
    command.content = name;
    command.group = group;
    command.intervalMs = intervalMs;
    return store.add(command);
}

// 现在的顺序，写成 "名字/组" 方便比较
static QStringList order(const CommandStore &store)
{
    QStringList result;
    for (int i = 0; i < store.count(); ++i)
        result.append(store.at(i).name + QLatin1Char('/') + store.at(i).group);
    return result;
}

void TestCommands::groupsInFirstAppearanceOrder()
{
    CommandStore store;
    addCommand(store, "a", "电机");
    addCommand(store, "b");
    addCommand(store, "c", "电机");
    addCommand(store, "d", "电源");
    QCOMPARE(store.groups(), (QStringList{"电机", "", "电源"}));
}

void TestCommands::moveWithinAndAcrossGroups()
{
    CommandStore store;
    const QString a = addCommand(store, "a", "g1");
    const QString b = addCommand(store, "b", "g1");
    const QString c = addCommand(store, "c", "g2");
    const QString d = addCommand(store, "d", "g2");

    QSignalSpy changed(&store, &CommandStore::changed);
    store.moveTo(b, "g1", a);  // b 挪到 a 前面
    QCOMPARE(order(store), (QStringList{"b/g1", "a/g1", "c/g2", "d/g2"}));
    QCOMPARE(changed.size(), 1);

    store.moveTo(b, "g2", d);  // b 挪进 g2，放在 d 前面
    QCOMPARE(order(store), (QStringList{"a/g1", "c/g2", "b/g2", "d/g2"}));

    store.moveTo(c, "g1");  // c 挪到 g1 最后
    QCOMPARE(order(store), (QStringList{"a/g1", "c/g1", "b/g2", "d/g2"}));

    store.moveTo(a, "g1", a);  // 放在自己前面：不动，也不发 changed
    QCOMPARE(changed.size(), 3);
}

void TestCommands::moveToNewGroupGoesLast()
{
    CommandStore store;
    const QString a = addCommand(store, "a");
    addCommand(store, "b");
    store.moveTo(a, "新组");
    QCOMPARE(order(store), (QStringList{"b/", "a/新组"}));
}

void TestCommands::renameGroup()
{
    CommandStore store;
    addCommand(store, "a", "旧");
    addCommand(store, "b", "其他");
    addCommand(store, "c", "旧");
    store.renameGroup("旧", "新");
    QCOMPARE(order(store), (QStringList{"a/新", "b/其他", "c/新"}));
    store.renameGroup("新", "");  // 空 = 解散，变成未分组
    QCOMPARE(order(store), (QStringList{"a/", "b/其他", "c/"}));
}

void TestCommands::jsonRoundTripAndOldFiles()
{
    CommandStore store;
    addCommand(store, "a", "电机", 250);
    CommandStore copy;
    copy.loadJson(store.toJson());
    QCOMPARE(copy.at(0).group, QStringLiteral("电机"));
    QCOMPARE(copy.at(0).intervalMs, 250);

    // 老版本存的指令没有 group、intervalMs；手改文件写了太小的间隔也要兜住
    CommandStore old;
    old.loadJson(QJsonArray{QJsonObject{{"id", "x"}, {"name", "停"}, {"content", "STOP"}},
                            QJsonObject{{"id", "y"}, {"name", "快"}, {"content", "F"}, {"intervalMs", 1}}});
    QCOMPARE(old.at(0).group, QString());
    QCOMPARE(old.at(0).intervalMs, 1000);
    QCOMPARE(old.at(1).intervalMs, Command::kMinIntervalMs);
}

void TestCommands::loopSendsImmediatelyThenRepeats()
{
    CommandStore store;
    const QString id = addCommand(store, "ping", {}, 50);
    CommandLoop loop(&store);
    QSignalSpy triggered(&loop, &CommandLoop::triggered);

    loop.start(id);
    QVERIFY(loop.isRunning(id));
    QCOMPARE(triggered.size(), 1);  // 一开始马上发一次
    QCOMPARE(triggered.at(0).at(0).toString(), id);
    QTRY_VERIFY_WITH_TIMEOUT(triggered.size() >= 4, 2000);  // 之后每 50 ms 一次

    loop.stop(id);
    QVERIFY(!loop.isRunning(id));
    const int count = triggered.size();
    QTest::qWait(200);
    QCOMPARE(triggered.size(), count);  // 停了就不再发
}

void TestCommands::loopStopsWhenCommandRemoved()
{
    CommandStore store;
    const QString id = addCommand(store, "ping", {}, 50);
    CommandLoop loop(&store);
    QSignalSpy running(&loop, &CommandLoop::runningChanged);
    loop.start(id);
    store.remove(0);
    QVERIFY(!loop.isRunning(id));
    QCOMPARE(running.size(), 2);  // 开始一次、停止一次
}

void TestCommands::loopFollowsIntervalChange()
{
    CommandStore store;
    const QString id = addCommand(store, "ping", {}, 10000);
    CommandLoop loop(&store);
    QSignalSpy triggered(&loop, &CommandLoop::triggered);
    loop.start(id);
    QCOMPARE(triggered.size(), 1);

    // 正在循环时把间隔从 10 秒改成 50 ms：很快就该发下一次了
    Command edited = store.at(0);
    edited.intervalMs = 50;
    store.update(0, edited);
    QTRY_VERIFY_WITH_TIMEOUT(triggered.size() >= 3, 2000);
}

void TestCommands::stopAll()
{
    CommandStore store;
    const QString a = addCommand(store, "a", {}, 1000);
    const QString b = addCommand(store, "b", {}, 1000);
    CommandLoop loop(&store);
    loop.start(a);
    loop.start(b);
    QCOMPARE(loop.runningCount(), 2);
    loop.stopAll();
    QCOMPARE(loop.runningCount(), 0);
}

// 命令行输入框的转义字符：\n \r \t \0 \xHH \\，认不出的原样留着
void TestCommands::unescape()
{
    QCOMPARE(Command::unescape(QStringLiteral("AT\\r\\n")), QByteArray("AT\r\n"));
    QCOMPARE(Command::unescape(QStringLiteral("a\\tb")), QByteArray("a\tb"));
    QCOMPARE(Command::unescape(QStringLiteral("\\x1B[2J")), QByteArray("\x1b[2J"));
    QCOMPARE(Command::unescape(QStringLiteral("\\xaa\\xFF")), QByteArray("\xaa\xff"));
    QCOMPARE(Command::unescape(QStringLiteral("x\\0y")), QByteArray("x\0y", 3));
    QCOMPARE(Command::unescape(QStringLiteral("C:\\\\dir")), QByteArray("C:\\dir"));  // \\ 是一个反斜杠
    QCOMPARE(Command::unescape(QStringLiteral("\\q\\x4")), QByteArray("\\q\\x4"));     // 认不出：原样
    QCOMPARE(Command::unescape(QStringLiteral("末尾\\")), QStringLiteral("末尾\\").toUtf8());
    QCOMPARE(Command::unescape(QStringLiteral("中文\\n")), QStringLiteral("中文\n").toUtf8());
}

// 发出去的字节写成看得见的文字：控制字符写转义，中文照常，单独的高位字节写 \xHH
void TestCommands::escapeForDisplay()
{
    QCOMPARE(Command::escapeForDisplay("AT\r\nOK"), QStringLiteral("AT\\r\\nOK"));
    QCOMPARE(Command::escapeForDisplay("\x1b[2J"), QStringLiteral("\\x1B[2J"));
    QCOMPARE(Command::escapeForDisplay(QStringLiteral("中文").toUtf8()), QStringLiteral("中文"));
    QCOMPARE(Command::escapeForDisplay("a\xaa" "b"), QStringLiteral("a\\xAAb"));
    QCOMPARE(Command::escapeForDisplay(QByteArray("x\0y", 3)), QStringLiteral("x\\x00y"));
    // 转义再显示回来：跟输入的一样(大写十六进制)
    QCOMPARE(Command::escapeForDisplay(Command::unescape(QStringLiteral("SET\\t1\\x00"))), QStringLiteral("SET\\t1\\x00"));
}

void TestCommands::appendsChecksum()
{
    Command command;
    command.format = Command::Format::Hex;
    // Modbus RTU 读保持寄存器：01 03 00 00 00 0A，CRC 是 C5 CD(低字节在前)
    command.content = QStringLiteral("01 03 00 00 00 0A");
    command.checksum = Checksum::Type::Crc16Modbus;
    QCOMPARE(command.payload().toHex(' '), QByteArray("01 03 00 00 00 0a c5 cd"));
    // 累加和跳过帧头 AA 55：01 + 02 + 03 = 06
    command.content = QStringLiteral("AA 55 01 02 03");
    command.checksum = Checksum::Type::Sum8;
    command.checksumFrom = 2;
    QCOMPARE(command.payload().toHex(' '), QByteArray("aa 55 01 02 03 06"));
    // CRC16 CCITT-FALSE："123456789" 是 0x29B1，高字节在前
    command.content = QStringLiteral("31 32 33 34 35 36 37 38 39");
    command.checksum = Checksum::Type::Crc16Ccitt;
    command.checksumFrom = 0;
    command.checksumBigEndian = true;
    QCOMPARE(command.payload().toHex(' '), QByteArray("31 32 33 34 35 36 37 38 39 29 b1"));
    // CRC32 "123456789" = 0xCBF43926；CRC8 = 0xF4；XOR8 = 0x31
    QCOMPARE(Checksum::compute(Checksum::Type::Crc32, "123456789"), 0xCBF43926u);
    QCOMPARE(Checksum::compute(Checksum::Type::Crc8, "123456789"), 0xF4u);
    QCOMPARE(Checksum::compute(Checksum::Type::Xor8, "123456789"), 0x31u);
    // 文本指令不加
    command.format = Command::Format::Text;
    command.content = QStringLiteral("STOP");
    command.lineEnding = "\n";
    QCOMPARE(command.payload(), QByteArray("STOP\n"));
    // 帧头之后没字节了：校验按空数据算，不越界
    command.format = Command::Format::Hex;
    command.content = QStringLiteral("AA");
    command.checksum = Checksum::Type::Sum8;
    command.checksumFrom = 5;
    QCOMPARE(command.payload().toHex(' '), QByteArray("aa 00"));
}

void TestCommands::checksumJsonRoundTrip()
{
    CommandStore store;
    Command command;
    command.name = QStringLiteral("读寄存器");
    command.format = Command::Format::Hex;
    command.content = QStringLiteral("01 03 00 00 00 0A");
    command.checksum = Checksum::Type::Crc16Modbus;
    command.checksumFrom = 1;
    command.checksumBigEndian = true;
    store.add(command);
    CommandStore loaded;
    loaded.loadJson(store.toJson());
    QCOMPARE(loaded.at(0).checksum, Checksum::Type::Crc16Modbus);
    QCOMPARE(loaded.at(0).checksumFrom, 1);
    QVERIFY(loaded.at(0).checksumBigEndian);
    // 老文件没有这几项：不加校验
    QJsonObject old{{"name", "x"}, {"content", "AA"}, {"format", "hex"}};
    loaded.loadJson(QJsonArray{old});
    QCOMPARE(loaded.at(0).checksum, Checksum::Type::None);
    QCOMPARE(loaded.at(0).payload(), QByteArray("\xAA"));
}

// ${value:类型}：类型、字节序、换算、取整、限幅
void TestCommands::hexValueEncoding()
{
    auto bytes = [](const QString &spec, double value) {
        HexValue::Spec parsed;
        if (!HexValue::parseSpec(spec, &parsed)) return QByteArray("bad");
        return HexValue::encode(parsed, value).toHex(' ');
    };
    QCOMPARE(bytes("u8", 18), QByteArray("12"));
    QCOMPARE(bytes("i16le", 1000), QByteArray("e8 03"));
    QCOMPARE(bytes("i16be", 1000), QByteArray("03 e8"));
    QCOMPARE(bytes("i16", -2), QByteArray("fe ff"));         // 不写字节序是 le；负数是补码
    QCOMPARE(bytes("u32be", 0x12345678), QByteArray("12 34 56 78"));
    QCOMPARE(bytes("i32le", -1), QByteArray("ff ff ff ff"));
    QCOMPARE(bytes("f32le", 1.0), QByteArray("00 00 80 3f"));
    QCOMPARE(bytes("f32be", -2.5), QByteArray("c0 20 00 00"));
    QCOMPARE(bytes("f64le", 1.0), QByteArray("00 00 00 00 00 00 f0 3f"));
    // 换算从左往右算，整数四舍五入(.5 远离 0)
    QCOMPARE(bytes("i16le*10", 150.3), QByteArray("df 05"));  // 1503
    QCOMPARE(bytes("u8+40", -15), QByteArray("19"));          // 25
    QCOMPARE(bytes("u16le/2", 5), QByteArray("03 00"));       // 2.5 → 3
    QCOMPARE(bytes("i8", -2.5), QByteArray("fd"));            // -3
    QCOMPARE(bytes("u16le * 100 - 5", 1), QByteArray("5f 00"));  // 空格不影响：95
    QCOMPARE(bytes("I16LE", 1), QByteArray("01 00"));         // 大小写不影响
    // 超出范围取边界
    QCOMPARE(bytes("u8", 300), QByteArray("ff"));
    QCOMPARE(bytes("u8", -5), QByteArray("00"));
    QCOMPARE(bytes("i16le", 40000), QByteArray("ff 7f"));
    QCOMPARE(bytes("i16le", -40000), QByteArray("00 80"));
    QCOMPARE(bytes("u32le", 1e12), QByteArray("ff ff ff ff"));
    // 不是数字：编不出来
    HexValue::Spec spec;
    QVERIFY(HexValue::parseSpec("u8", &spec));
    QVERIFY(HexValue::encode(spec, std::nan("")).isEmpty());
    // 写错的类型
    QString error;
    for (const char *bad : {"", "int16", "u24", "i16xx", "u8*", "u8*a", "u16le/0"}) {
        QVERIFY2(!HexValue::parseSpec(bad, &spec, &error), bad);
        QVERIFY(!error.isEmpty());
    }
    QCOMPARE(HexValue::size(HexValue::Spec::Type::F64), 8);
}

void TestCommands::hexValueFill()
{
    auto values = [](const QString &name, double *value) {
        if (name == QLatin1String("value")) { *value = 1000; return true; }
        if (name == QLatin1String("text")) { *value = std::nan(""); return true; }
        return false;
    };
    QString content = QStringLiteral("AA 55 ${value:i16le}${value:u8/10} 0D");
    QVERIFY(HexValue::fill(&content, values));
    QCOMPARE(Command::parseHex(content).toHex(' '), QByteArray("aa 55 e8 03 64 0d"));
    // 不认识的名字原样留着
    content = QStringLiteral("AA ${other:u8}");
    QVERIFY(HexValue::fill(&content, values));
    QCOMPARE(content, QStringLiteral("AA ${other:u8}"));
    QVERIFY(HexValue::contains(content));
    QVERIFY(HexValue::contains(content, "other"));
    QVERIFY(!HexValue::contains(content, "value"));
    QVERIFY(!HexValue::contains(QStringLiteral("AA 55")));
    // 没写类型、类型写错、值不是数字：失败，内容不动
    QString error;
    for (const QString &bad : {QStringLiteral("AA ${value}"), QStringLiteral("AA ${value:x9}"), QStringLiteral("AA ${text:u8}")}) {
        content = bad;
        error.clear();
        QVERIFY2(!HexValue::fill(&content, values, &error), qPrintable(bad));
        QCOMPARE(content, bad);
        QVERIFY(!error.isEmpty());
    }
    // check：不知道值，只看写法
    QVERIFY(HexValue::check(QStringLiteral("AA ${value:i16le} ${speed:f32be*2}")));
    QVERIFY(!HexValue::check(QStringLiteral("AA ${value}"), &error));
    QVERIFY(error.contains("i16le"));
}

// Command::fill：文本换成调用方写好的文字，十六进制按类型编码，校验在填完之后算
void TestCommands::commandFillsValue()
{
    Command text;
    text.content = QStringLiteral("SPEED ${value}");
    text.lineEnding = "\n";
    QVERIFY(text.hasPlaceholder("value"));
    QVERIFY(text.fill("value", 12.5, QStringLiteral("12.50")));
    QCOMPARE(text.content, QStringLiteral("SPEED 12.50"));

    Command hex;
    hex.format = Command::Format::Hex;
    hex.content = QStringLiteral("01 06 00 10 ${value:u16be}");
    hex.checksum = Checksum::Type::Crc16Modbus;
    QVERIFY(hex.hasPlaceholder("value"));
    QVERIFY(!Command{hex}.hasPlaceholder("speed"));
    bool ok = true;
    hex.payload(&ok);
    QVERIFY(!ok);  // 没填值发不出去
    QVERIFY(hex.fill("value", 1500, QStringLiteral("1500")));
    // 01 06 00 10 05 DC，CRC16 Modbus 低字节在前
    QCOMPARE(hex.payload(&ok).toHex(' '), QByteArray("01 06 00 10 05 dc 8a c6"));
    QVERIFY(ok);

    Command untyped;
    untyped.format = Command::Format::Hex;
    untyped.content = QStringLiteral("AA ${value}");
    QVERIFY(untyped.hasPlaceholder("value"));
    QString error;
    QVERIFY(!untyped.fill("value", 1, "1", &error));
    QVERIFY(!error.isEmpty());
}

// Modbus 指令：发一行命令加换行(不用行尾设置)，${value} 按文字换，存文件写 "modbus"
void TestCommands::modbusFormat()
{
    Command command;
    command.format = Command::Format::Modbus;
    command.content = QStringLiteral("W06 40101 ${value}");
    command.lineEnding = "\r\n";
    QVERIFY(command.textLike());
    QVERIFY(command.hasPlaceholder(QStringLiteral("value")));
    QVERIFY(command.fill(QStringLiteral("value"), 5, QStringLiteral("5")));
    bool ok = false;
    QCOMPARE(command.payload(&ok), QByteArray("W06 40101 5\n"));
    QVERIFY(ok);

    CommandStore store;
    store.add(command);
    const QJsonArray json = store.toJson();
    QCOMPARE(json.at(0).toObject().value("format").toString(), QStringLiteral("modbus"));
    CommandStore loaded;
    loaded.loadJson(json);
    QCOMPARE(loaded.at(0).format, Command::Format::Modbus);
    QCOMPARE(Command::formatFromName(QStringLiteral("以后的格式")), Command::Format::Text);
}

QTEST_GUILESS_MAIN(TestCommands)
#include "tst_commands.moc"
