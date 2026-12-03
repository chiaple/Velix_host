// 自定义协议（表单）的单元测试：帧头、长度、字段、字节序、缩放、校验、半截帧。
// 运行：构建后执行 ctest，或者直接运行 tst_protocol
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSignalSpy>
#include <QTest>

#include <cmath>
#include <memory>

#include <QRegularExpression>
#include <QJsonArray>
#include "comm/customprotocol.h"
#include "comm/scriptprotocol.h"
#include "scripttimeout.h"
#include "data/framelog.h"
#include "comm/customprotocolexamples.h"
#include "comm/protocolcodegen.h"
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include "comm/customprotocolstore.h"
#include "comm/streamdecoder.h"

namespace {

CustomProtocolDefinition definitionFrom(const char *text, QString *error = nullptr)
{
    QString parseError;
    const QJsonObject json = QJsonDocument::fromJson(QByteArray(text)).object();
    const CustomProtocolDefinition definition = CustomProtocolDefinition::fromJson(json, &parseError);
    if (error)
        *error = parseError;
    return definition;
}

QByteArray bytesFromHex(const char *text)
{
    QByteArray cleaned(text);
    cleaned.replace(" ", "");
    return QByteArray::fromHex(cleaned);
}

// 解析一帧，测试里不用每次都写 probe + take
Message parse(CustomProtocolParser &parser, const QByteArray &bytes)
{
    const Match match = parser.probe(bytes);
    if (match.status == Match::NoMatch || match.status == Match::NeedMore)
        return {};
    return parser.take(bytes, match.length);
}

} // namespace

class TestProtocol : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { relaxScriptTimeout(); }
    void fixedFrame();
    void lengthFieldSum();
    void payloadLengthCrcTail();
    void partialFrame();
    void badChecksum();
    void badTail();
    void negativeFieldOffset();
    void floatScaleAndBias();
    void ccittChecksum();
    void jsonRoundTrip();
    void invalidDefinitions();
    void customProtocolThroughDecoder();
    void largeFramesAcrossFeeds();
    void storeValidation();
    void textTemplateCompile();
    void textTemplateParse();
    void textTemplateJson();
    void textTemplateThroughDecoder();
    void scriptProtocolParse();
    void scriptProtocolThroughDecoder();
    void scriptConsumeIsNotUnknown();  // 返回 {length: n}(心跳、应答)：吃掉但不算「未识别」；{skip: n} 才算
    void frameLogRecords();
    void builtInExamples();
    void generatedCode();
    void scriptStaticValues();
    void customDescriptorSyntax();
    void textStaticTemplates();
    void binaryStaticFrames();
};

void TestProtocol::largeFramesAcrossFeeds()
{
    for (const int length : {5000, CustomProtocolDefinition::kMaxFrameLength}) {
        CustomProtocolDefinition def;
        def.name = "large";
        def.header = QByteArray::fromHex("aa55");
        def.length.frameLength = length;
        CustomField field;
        field.name = "value"; field.offset = 2; field.type = CustomFieldType::UInt8;
        def.fields.append(field);
        QString error;
        QVERIFY2(def.validate(&error), qPrintable(error));
        StreamDecoder decoder;
        decoder.setCustomParser(std::make_unique<CustomProtocolParser>(def));
        decoder.setMode(StreamDecoder::Mode::Custom);
        QSignalSpy received(&decoder, &StreamDecoder::framesDecoded);
        QByteArray frame(length, '\0');
        frame[0] = char(0xaa); frame[1] = char(0x55); frame[2] = 42;
        for (int offset = 0; offset < length; offset += 4096)
            decoder.feed(QByteArrayView(frame).sliced(offset, qMin(4096, length - offset)));
        QCOMPARE(received.size(), 1);
        const auto values = received.first().first().value<QList<QList<float>>>();
        QCOMPARE(values, (QList<QList<float>>{{42}}));
        QCOMPARE(decoder.stats().unknownBytes, 0);
    }
}

void TestProtocol::fixedFrame()
{
    const char *json = R"({
        "version": 1,
        "name": "固定 8 字节",
        "header": "AA 55",
        "length": { "mode": "fixed", "frame": 8 },
        "fields": [
            { "name": "电压", "unit": "V", "type": "u16", "offset": 2, "endian": "little", "scale": 0.001 },
            { "name": "电流", "unit": "A", "type": "i16", "offset": 4, "endian": "big", "scale": 0.01 }
        ],
        "checksum": { "type": "none" }
    })";

    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    CustomProtocolParser parser(definition);
    const QByteArray frame = bytesFromHex("AA 55 39 30 FE 0C 00 00");

    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Weak));  // 没有帧尾 / 校验，只能说"可能是"
    QCOMPARE(match.length, qsizetype(8));

    const Message message = parser.take(frame, match.length);
    QVERIFY(message.kind == Message::Kind::Frame);
    QCOMPARE(message.values.size(), 2);
    QVERIFY(qAbs(message.values.at(0) - 12.345) < 1e-3);
    QVERIFY(qAbs(message.values.at(1) + 5.0) < 1e-3);

    const QList<ChannelMeta> channels = definition.channels();
    QCOMPARE(channels.size(), 2);
    QCOMPARE(channels.at(0).name, QStringLiteral("电压"));
    QCOMPARE(channels.at(0).unit, QStringLiteral("V"));
    QCOMPARE(channels.at(1).name, QStringLiteral("电流"));

    // 帧头不对：肯定不是这一种
    const QByteArray otherHeader = bytesFromHex("BB 55 39 30 FE 0C 00 00");
    QCOMPARE(int(parser.probe(otherHeader).status), int(Match::NoMatch));
}

void TestProtocol::lengthFieldSum()
{
    const char *json = R"({
        "version": 1,
        "name": "长度 + 校验和",
        "header": "AA 55",
        "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": true },
        "fields": [
            { "name": "温度", "unit": "°C", "type": "i8", "offset": 3, "scale": 0.5 },
            { "name": "湿度", "unit": "%", "type": "u8", "offset": 4 }
        ],
        "checksum": { "type": "sum8", "offset": -1, "from": 0, "to": -1 }
    })";

    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    CustomProtocolParser parser(definition);
    const QByteArray frame = bytesFromHex("AA 55 06 14 32 4B");

    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Strong));
    QCOMPARE(match.length, qsizetype(6));

    const Message message = parser.take(frame, match.length);
    QVERIFY(message.kind == Message::Kind::Frame);
    QCOMPARE(message.values.size(), 2);
    QVERIFY(qAbs(message.values.at(0) - 10.0) < 1e-6);  // 0x14 = 20，×0.5
    QVERIFY(qAbs(message.values.at(1) - 50.0) < 1e-6);  // 0x32
}

void TestProtocol::payloadLengthCrcTail()
{
    const char *json = R"({
        "version": 1,
        "name": "payload 长度 + CRC16 + 帧尾",
        "header": "AA 55",
        "tail": "0D 0A",
        "length": {
            "mode": "field", "offset": 2, "size": 1, "includesHeader": false,
            "payloadStart": 3, "trailerLength": 4
        },
        "fields": [
            { "name": "转速", "unit": "rpm", "type": "u16", "offset": 3, "endian": "little" }
        ],
        "checksum": { "type": "crc16-modbus", "offset": -4, "from": 0, "to": -4 }
    })";

    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    CustomProtocolParser parser(definition);
    const QByteArray frame = bytesFromHex("AA 55 02 F4 01 0B 14 0D 0A");

    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Strong));
    QCOMPARE(match.length, qsizetype(9));

    const Message message = parser.take(frame, match.length);
    QVERIFY(message.kind == Message::Kind::Frame);
    QCOMPARE(message.values.size(), 1);
    QVERIFY(qAbs(message.values.at(0) - 500.0) < 1e-6);

    // CRC 改坏：probe 仍然认为长度对，take 时发现校验不对，整帧丢掉
    const QByteArray badCrc = bytesFromHex("AA 55 02 F4 01 00 14 0D 0A");
    const Match badMatch = parser.probe(badCrc);
    QCOMPARE(int(badMatch.status), int(Match::Strong));
    const Message discarded = parser.take(badCrc, badMatch.length);
    QVERIFY(discarded.kind == Message::Kind::Discarded);
}

void TestProtocol::partialFrame()
{
    const char *json = R"({
        "version": 1,
        "name": "半截帧",
        "header": "AA 55",
        "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": true },
        "fields": [ { "type": "u8", "offset": 3 } ],
        "checksum": { "type": "sum8", "offset": -1, "from": 0, "to": -1 }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    const QByteArray frame = bytesFromHex("AA 55 06 20 00 25");
    // 先只收到帧头
    QCOMPARE(int(parser.probe(frame.left(1)).status), int(Match::NeedMore));
    // 再收到帧头 + 长度字段，但正文还没来
    QCOMPARE(int(parser.probe(frame.left(3)).status), int(Match::NeedMore));
    // 收齐了
    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Strong));
    QCOMPARE(match.length, qsizetype(6));
}

void TestProtocol::badChecksum()
{
    const char *json = R"({
        "version": 1,
        "name": "校验错",
        "header": "AA",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u8", "offset": 1 } ],
        "checksum": { "type": "sum8", "offset": -1, "from": 0, "to": -1 }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    // AA 01 02 03：校验应该是 AA+01+02 = 0xAD，最后一字节却是 03
    const QByteArray frame = bytesFromHex("AA 01 02 03");
    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Strong));
    const Message message = parser.take(frame, match.length);
    QVERIFY(message.kind == Message::Kind::Discarded);
}

void TestProtocol::badTail()
{
    const char *json = R"({
        "version": 1,
        "name": "帧尾错",
        "header": "AA",
        "tail": "0D 0A",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u8", "offset": 1 } ],
        "checksum": { "type": "none" }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    QCOMPARE(int(parser.probe(bytesFromHex("AA 01 0D 0B")).status), int(Match::NoMatch));
    const Message message = parse(parser, bytesFromHex("AA 01 0D 0A"));
    QVERIFY(message.kind == Message::Kind::Frame);
    QCOMPARE(message.values.size(), 1);
}

void TestProtocol::negativeFieldOffset()
{
    const char *json = R"({
        "version": 1,
        "name": "倒数第一字节",
        "header": "AA",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "name": "状态", "type": "u8", "offset": -1 } ],
        "checksum": { "type": "none" }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    const Message message = parse(parser, bytesFromHex("AA 00 00 7F"));
    QVERIFY(message.kind == Message::Kind::Frame);
    QVERIFY(qAbs(message.values.at(0) - 127.0) < 1e-6);
}

void TestProtocol::floatScaleAndBias()
{
    const char *json = R"({
        "version": 1,
        "name": "浮点",
        "header": "AA",
        "length": { "mode": "fixed", "frame": 5 },
        "fields": [ { "type": "f32", "offset": 1, "endian": "little", "scale": 2, "bias": -1 } ],
        "checksum": { "type": "none" }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    // 1.5 的 IEEE 754 小端是 00 00 C0 3F；1.5 × 2 - 1 = 2.0
    const Message message = parse(parser, bytesFromHex("AA 00 00 C0 3F"));
    QVERIFY(message.kind == Message::Kind::Frame);
    QVERIFY(qAbs(message.values.at(0) - 2.0) < 1e-6);
}

void TestProtocol::ccittChecksum()
{
    const char *json = R"({
        "version": 1,
        "name": "CRC16-CCITT",
        "header": "AA 55",
        "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": false,
                    "payloadStart": 3, "trailerLength": 4 },
        "tail": "0D 0A",
        "fields": [ { "type": "u16", "offset": 3, "endian": "little" } ],
        "checksum": { "type": "crc16-ccitt", "offset": -4, "from": 0, "to": -4 }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    CustomProtocolParser parser(definition);

    // CRC16-CCITT(AA 55 02 F4 01) = 0x15FC，小端存成 FC 15
    const QByteArray frame = bytesFromHex("AA 55 02 F4 01 FC 15 0D 0A");
    const Match match = parser.probe(frame);
    QCOMPARE(int(match.status), int(Match::Strong));
    const Message message = parser.take(frame, match.length);
    QVERIFY(message.kind == Message::Kind::Frame);
    QVERIFY(qAbs(message.values.at(0) - 500.0) < 1e-6);
}

void TestProtocol::jsonRoundTrip()
{
    const char *json = R"({
        "version": 1,
        "name": "往返",
        "header": "AA 55",
        "tail": "0D 0A",
        "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": true },
        "fields": [ { "name": "值", "unit": "V", "type": "u16", "offset": 3, "scale": 0.1 } ],
        "checksum": { "type": "crc16-modbus", "offset": -4, "from": 0, "to": -4 }
    })";
    QString error;
    const CustomProtocolDefinition original = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    const QJsonObject saved = original.toJson();
    QString readError;
    const CustomProtocolDefinition restored = CustomProtocolDefinition::fromJson(saved, &readError);
    QVERIFY2(readError.isEmpty(), qPrintable(readError));

    QCOMPARE(restored.name, original.name);
    QCOMPARE(restored.header, original.header);
    QCOMPARE(restored.tail, original.tail);
    QCOMPARE(int(restored.length.mode), int(original.length.mode));
    QCOMPARE(restored.fields.size(), original.fields.size());
    QCOMPARE(int(restored.fields.at(0).type), int(original.fields.at(0).type));
    QCOMPARE(int(restored.checksum.type), int(original.checksum.type));
    QCOMPARE(restored.checksum.offset, original.checksum.offset);
}

void TestProtocol::invalidDefinitions()
{
    auto expectError = [](const char *json) {
        QString error;
        definitionFrom(json, &error);
        QVERIFY2(!error.isEmpty(), json);
    };

    // 没名字
    expectError(R"({
        "version": 1, "name": "",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u8", "offset": 1 } ]
    })");

    // 字段超出固定帧
    expectError(R"({
        "version": 1, "name": "越界",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u16", "offset": 3 } ]
    })");

    // 类型写错
    expectError(R"({
        "version": 1, "name": "类型错",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u7", "offset": 1 } ]
    })");

    // 校验范围反了
    expectError(R"({
        "version": 1, "name": "校验范围错",
        "length": { "mode": "fixed", "frame": 8 },
        "fields": [ { "type": "u8", "offset": 1 } ],
        "checksum": { "type": "sum8", "offset": -1, "from": 3, "to": 2 }
    })");

    // 帧头不是十六进制
    expectError(R"({
        "version": 1, "name": "帧头错", "header": "GG",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": [ { "type": "u8", "offset": 1 } ]
    })");

    // 没有字段
    expectError(R"({
        "version": 1, "name": "空",
        "length": { "mode": "fixed", "frame": 4 },
        "fields": []
    })");
}

void TestProtocol::customProtocolThroughDecoder()
{
    const char *json = R"({
        "version": 1,
        "name": "经过解码器",
        "header": "AA 55",
        "length": { "mode": "fixed", "frame": 8 },
        "fields": [
            { "name": "电压", "type": "u16", "offset": 2, "scale": 0.001 },
            { "name": "电流", "type": "i16", "offset": 4, "endian": "big", "scale": 0.01 }
        ],
        "checksum": { "type": "none" }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    StreamDecoder decoder;
    decoder.setCustomParser(std::make_unique<CustomProtocolParser>(definition));
    decoder.setMode(StreamDecoder::Mode::Custom);

    QSignalSpy framesSpy(&decoder, &StreamDecoder::framesDecoded);
    const QByteArray frame = bytesFromHex("AA 55 39 30 FE 0C 00 00");

    // 前半截先到：解码器应该等，不交帧
    decoder.feed(frame.left(4));
    QCOMPARE(framesSpy.count(), 0);

    // 后半截到了：交出一帧
    decoder.feed(frame.mid(4));
    QCOMPARE(framesSpy.count(), 1);
    const QList<QList<float>> first = framesSpy.at(0).at(0).value<QList<QList<float>>>();
    QCOMPARE(first.size(), 1);
    QVERIFY(qAbs(first.at(0).at(0) - 12.345) < 1e-3);
    QVERIFY(qAbs(first.at(0).at(1) + 5.0) < 1e-3);

    // 两帧一口气到：一次信号里两帧
    decoder.feed(frame + frame);
    QCOMPARE(framesSpy.count(), 2);
    const QList<QList<float>> both = framesSpy.at(1).at(0).value<QList<QList<float>>>();
    QCOMPARE(both.size(), 2);
}

void TestProtocol::storeValidation()
{
    const char *oneJson = R"({
        "version": 1, "name": "固定 8 字节", "header": "AA 55",
        "length": { "mode": "fixed", "frame": 8 },
        "fields": [ { "type": "u16", "offset": 2 } ]
    })";
    const char *twoJson = R"({
        "version": 1, "name": "长度 + 校验和", "header": "AA 55",
        "length": { "mode": "field", "offset": 2, "size": 1, "includesHeader": true },
        "fields": [ { "type": "u8", "offset": 3 } ],
        "checksum": { "type": "sum8", "offset": -1, "from": 0, "to": -1 }
    })";

    QString error;
    const CustomProtocolDefinition one = definitionFrom(oneJson, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const CustomProtocolDefinition two = definitionFrom(twoJson, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    CustomProtocolStore store;
    QSignalSpy changed(&store, &CustomProtocolStore::changed);
    QVERIFY2(store.setDefinitions({one, two}, &error), qPrintable(error));
    QCOMPARE(store.count(), 2);
    QCOMPARE(changed.count(), 1);
    QVERIFY(store.find(QStringLiteral("固定 8 字节")) != nullptr);
    QVERIFY(store.find(QStringLiteral("不存在的协议")) == nullptr);

    // JSON 往返
    const QJsonArray saved = store.toJson();
    CustomProtocolStore restored;
    QVERIFY2(restored.fromJson(saved, &error), qPrintable(error));
    QCOMPARE(restored.count(), 2);
    QCOMPARE(restored.at(0).name, QStringLiteral("固定 8 字节"));
    QCOMPARE(restored.at(1).name, QStringLiteral("长度 + 校验和"));

    // 名字重复：整套不改
    CustomProtocolDefinition duplicate = two;
    duplicate.name = one.name;
    QVERIFY(!store.setDefinitions({one, duplicate}, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(store.count(), 2);

    // 定义不合法：整套不改
    CustomProtocolDefinition invalid = one;
    invalid.fields[0].offset = 100;
    QVERIFY(!store.setDefinitions({invalid}, &error));
    QCOMPARE(store.count(), 2);
    QCOMPARE(changed.count(), 1);
}

void TestProtocol::textTemplateCompile()
{
    QRegularExpression pattern;
    QList<ChannelMeta> names;
    QString error;
    QVERIFY2(CustomProtocolDefinition::compileTemplate(QStringLiteral("speed={Speed:rpm}, iq = {Iq:A}"), &pattern,
                                                       &names, &error), qPrintable(error));
    QCOMPARE(names.size(), 2);
    QCOMPARE(names.at(0).name, QStringLiteral("Speed"));
    QCOMPARE(names.at(0).unit, QStringLiteral("rpm"));
    QCOMPARE(names.at(1).name, QStringLiteral("Iq"));
    QCOMPARE(names.at(1).unit, QStringLiteral("A"));
    QVERIFY(pattern.match(QStringLiteral("speed=1500,iq=2.5")).hasMatch());       // 空格可有可无
    QVERIFY(pattern.match(QStringLiteral("  speed=1500, iq =  -2.5  ")).hasMatch());
    QVERIFY(!pattern.match(QStringLiteral("speed=1500")).hasMatch());              // 整行都要对上
    QVERIFY(!pattern.match(QStringLiteral("speed=abc,iq=1")).hasMatch());
    QVERIFY(!pattern.match(QStringLiteral("SPEED=1,iq=1")).hasMatch());            // 区分大小写

    // 正则里有特殊意义的字符原样对；{{ }} 是字面上的花括号；{*} 是任意文字
    QVERIFY(CustomProtocolDefinition::compileTemplate(QStringLiteral("{*}[T] ({{a}}) {x}*2"), &pattern, &names));
    QCOMPARE(names.size(), 1);
    QVERIFY(pattern.match(QStringLiteral("12:00:01 [T] ({a}) 3*2")).hasMatch());
    QVERIFY(pattern.match(QStringLiteral("[T] ({a}) 3*2")).hasMatch());
    QVERIFY(!pattern.match(QStringLiteral("[T] (a) 3*2")).hasMatch());

    // 写错的
    for (const char *bad : {"", "speed=1", "a={x", "a=x}", "{} ", "{x}{x}", "{:A}"}) {
        error.clear();
        QVERIFY2(!CustomProtocolDefinition::compileTemplate(QString::fromUtf8(bad), &pattern, &names, &error), bad);
        QVERIFY(!error.isEmpty());
    }
}

void TestProtocol::textTemplateParse()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("文本");
    definition.format = CustomFormat::Text;
    definition.templates = {QStringLiteral("speed={Speed:rpm},iq={Iq:A}"), QStringLiteral("T={Temp:°C} iq={Iq:A}")};
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));
    // 两行模板里的通道合起来，同名的是同一个
    const QList<ChannelMeta> channels = definition.channels();
    QCOMPARE(channels.size(), 3);
    QCOMPARE(channels.at(0).name, QStringLiteral("Speed"));
    QCOMPARE(channels.at(1).name, QStringLiteral("Iq"));
    QCOMPARE(channels.at(2).name, QStringLiteral("Temp"));
    QCOMPARE(channels.at(2).unit, QStringLiteral("°C"));

    TextTemplateParser parser(definition);
    QList<float> values;
    QVERIFY(parser.parseLine(QStringLiteral("speed=1500,iq=-2.25"), &values));
    QCOMPARE(values.size(), 3);
    QCOMPARE(values.at(0), 1500.0f);
    QCOMPARE(values.at(1), -2.25f);
    QVERIFY(std::isnan(values.at(2)));
    QVERIFY(parser.parseLine(QStringLiteral("T=36.6 iq=1e-3"), &values));
    QVERIFY(std::isnan(values.at(0)));
    QCOMPARE(values.at(1), 0.001f);
    QCOMPARE(values.at(2), 36.6f);
    // 十六进制
    CustomProtocolDefinition hex;
    hex.name = QStringLiteral("hex");
    hex.format = CustomFormat::Text;
    hex.templates = {QStringLiteral("REG {r}")};
    TextTemplateParser hexParser(hex);
    QVERIFY(hexParser.parseLine(QStringLiteral("REG 0x1F"), &values));
    QCOMPARE(values.at(0), 31.0f);
    QVERIFY(hexParser.parseLine(QStringLiteral("REG -0X10"), &values));
    QCOMPARE(values.at(0), -16.0f);

    // 按行切：对上的是一帧(原文带着)，对不上的是普通文字，数字行不当数据
    const QByteArray stream = "speed=1,iq=2\r\nhello\n1,2,3\n#DT 1ms\n";
    QList<Message> messages;
    qsizetype pos = 0;
    while (pos < stream.size()) {
        const QByteArrayView rest(stream.constData() + pos, stream.size() - pos);
        const Match match = parser.probe(rest);
        QCOMPARE(match.status, Match::Weak);
        messages.append(parser.take(rest, match.length));
        pos += match.length;
    }
    QCOMPARE(messages.size(), 4);
    QCOMPARE(messages.at(0).kind, Message::Kind::Frame);
    QCOMPARE(messages.at(0).text, QStringLiteral("speed=1,iq=2"));
    QCOMPARE(messages.at(1).kind, Message::Kind::Text);
    QCOMPARE(messages.at(2).kind, Message::Kind::Text);
    QCOMPARE(messages.at(3).kind, Message::Kind::FrameInterval);

    // 不同模板里同名通道单位不一样：不行
    definition.templates = {QStringLiteral("a={x:V}"), QStringLiteral("b={x:A}")};
    QVERIFY(!definition.validate(&error));
    QVERIFY(error.contains(QStringLiteral("单位")));
    definition.templates.clear();
    QVERIFY(!definition.validate(&error));
}

void TestProtocol::textTemplateJson()
{
    const char *json = R"({
        "version": 1,
        "name": "电机打印",
        "format": "text",
        "templates": ["speed={Speed:rpm},iq={Iq:A}", "  ", "T={Temp}"],
        "notes": "固件 printf"
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(definition.format, CustomFormat::Text);
    QCOMPARE(definition.templates.size(), 2);  // 空行不算
    QCOMPARE(definition.notes, QStringLiteral("固件 printf"));

    const CustomProtocolDefinition again = CustomProtocolDefinition::fromJson(definition.toJson(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(again.format, CustomFormat::Text);
    QCOMPARE(again.templates, definition.templates);
    QVERIFY(!definition.toJson().contains(QStringLiteral("header")));  // 文本模板不写二进制那些
    QVERIFY(dynamic_cast<TextTemplateParser *>(definition.makeParser().get()));

    // 老定义没有 format：还是二进制
    const CustomProtocolDefinition binary = definitionFrom(R"({"name": "b", "length": {"mode": "fixed", "frame": 2},
        "fields": [{"type": "u8", "offset": 0}]})", &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(binary.format, CustomFormat::Binary);
    QVERIFY(dynamic_cast<CustomProtocolParser *>(binary.makeParser().get()));

    definitionFrom(R"({"name": "x", "format": "xml"})", &error);
    QVERIFY(!error.isEmpty());
    definitionFrom(R"({"name": "x", "format": "text", "templates": ["a={"]})", &error);
    QVERIFY(!error.isEmpty());

    // 跟二进制的放在一起存
    CustomProtocolStore store;
    QVERIFY2(store.fromJson(QJsonArray{definition.toJson(), binary.toJson()}, &error), qPrintable(error));
    QCOMPARE(store.find(QStringLiteral("电机打印"))->format, CustomFormat::Text);
}

void TestProtocol::textTemplateThroughDecoder()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("文本");
    definition.format = CustomFormat::Text;
    definition.templates = {QStringLiteral("speed={Speed:rpm},iq={Iq:A}")};

    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    QSignalSpy data(&decoder, &StreamDecoder::dataLineReceived);
    QSignalSpy shown(&decoder, &StreamDecoder::textDisplayed);

    decoder.feed("speed=15");  // 半截：等换行
    QCOMPARE(frames.count(), 0);
    decoder.feed("00,iq=2.5\r\nready\r\n");
    QCOMPARE(frames.count(), 1);
    const QList<QList<float>> got = frames.at(0).at(0).value<QList<QList<float>>>();
    QCOMPARE(got.size(), 1);
    QCOMPARE(got.at(0), (QList<float>{1500.0f, 2.5f}));
    QCOMPARE(data.count(), 1);   // 对上模板的一行：流程照样能拿到原文
    QCOMPARE(text.count(), 1);   // 对不上的：普通文字
    QCOMPARE(text.at(0).at(0).toString(), QStringLiteral("ready"));
    QCOMPARE(shown.count(), 2);  // 命令行两行都显示

    // 不换行的提示符：停一会儿也先显示出来(跟内置的文字行一样)
    decoder.setIdleFlushMs(20);
    decoder.feed("> ");
    QTRY_VERIFY(shown.count() >= 3);
    QCOMPARE(shown.last().at(0).toString(), QStringLiteral("> "));
}

// 用 JavaScript 写的协议：帧头 AA 55、一字节长度、若干 int16 小端、CRC16(Modbus)。
// 认不出的字节 skip，没收全不返回，校验不对 skip 1；也能返回文字、按名字给值
static const char *const kScriptProtocol = R"JS(
function parse(b) {
    var start = find(b, [0xAA, 0x55]);
    if (start < 0) return b.length > 1 ? {skip: b.length - 1} : undefined;
    if (start > 0) return {skip: start};
    if (b.length < 3) return;
    var n = b[2];
    if (n === 0xFF) return {length: 3, text: "心跳"};
    var total = 3 + n * 2 + 2;
    if (b.length < total) return;
    if (u16le(b, total - 2) !== crc16modbus(b, 0, total - 2)) return {skip: 1};
    var values = [];
    for (var i = 0; i < n; i++) values.push(i16le(b, 3 + i * 2) / 10);
    return {length: total, values: values};
}
)JS";

static QByteArray scriptFrame(QList<qint16> values)
{
    QByteArray frame("\xAA\x55", 2);
    frame.append(char(values.size()));
    for (qint16 v : values) {
        frame.append(char(v & 0xFF));
        frame.append(char((v >> 8) & 0xFF));
    }
    quint16 crc = 0xFFFF;
    for (char c : frame) {
        crc ^= quint8(c);
        for (int k = 0; k < 8; ++k)
            crc = (crc & 1) ? quint16((crc >> 1) ^ 0xA001) : quint16(crc >> 1);
    }
    frame.append(char(crc & 0xFF));
    frame.append(char(crc >> 8));
    return frame;
}

void TestProtocol::scriptProtocolParse()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("脚本");
    definition.format = CustomFormat::Script;
    definition.script = QString::fromUtf8(kScriptProtocol);
    definition.scriptChannels = {{QStringLiteral("Speed"), QStringLiteral("rpm")}, {QStringLiteral("Iq"), QStringLiteral("A")}};
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));
    QVERIFY(dynamic_cast<ScriptProtocolParser *>(definition.makeParser().get()));
    ScriptProtocolParser parser(definition);
    QVERIFY(parser.isReady());

    const QByteArray frame = scriptFrame({15000, -25});
    auto result = parser.parse(frame);
    QCOMPARE(int(result.kind), int(ScriptProtocolParser::Result::Frame));
    QCOMPARE(result.length, frame.size());
    QCOMPARE(result.values, (QList<float>{1500.0f, -2.5f}));
    QCOMPARE(int(parser.parse(frame.left(5)).kind), int(ScriptProtocolParser::Result::NeedMore));
    result = parser.parse(QByteArray("xyz") + frame);
    QCOMPARE(int(result.kind), int(ScriptProtocolParser::Result::Skip));
    QCOMPARE(result.length, 3);
    QByteArray bad = frame;
    bad[bad.size() - 1] = char(bad.at(bad.size() - 1) ^ 1);
    QCOMPARE(int(parser.parse(bad).kind), int(ScriptProtocolParser::Result::Skip));
    result = parser.parse(QByteArray("\xAA\x55\xFF", 3));
    QCOMPARE(int(result.kind), int(ScriptProtocolParser::Result::Text));
    QCOMPARE(result.text, QStringLiteral("心跳"));
    // 一个值的帧：第二个通道补空值
    result = parser.parse(scriptFrame({7}));
    QCOMPARE(result.values.size(), 2);
    QVERIFY(std::isnan(result.values.at(1)));

    // 按名字返回值；长度乱写、抛异常都报出来
    definition.script = QStringLiteral("function parse(b) { if (b[0] === 1) throw new Error('坏了');\n"
                                       "  if (b[0] === 2) return {length: 99};\n"
                                       "  return {length: 1, values: {Iq: 3}}; }");
    ScriptProtocolParser named(definition);
    result = named.parse(QByteArray("\x00", 1));
    QVERIFY(std::isnan(result.values.at(0)));
    QCOMPARE(result.values.at(1), 3.0f);
    result = named.parse(QByteArray("\x01", 1));
    QCOMPARE(int(result.kind), int(ScriptProtocolParser::Result::Error));
    QVERIFY2(result.error.contains(QStringLiteral("坏了")), qPrintable(result.error));
    result = named.parse(QByteArray("\x02", 1));
    QCOMPARE(int(result.kind), int(ScriptProtocolParser::Result::Error));
    QCOMPARE(named.probe(QByteArray("\x02", 1)).status, Match::NoMatch);

    // 语法错误、没写 parse：保存时就报
    QVERIFY(!ScriptProtocolParser::check(QStringLiteral("function parse(b) { return {length: }"), &error));
    QVERIFY(error.contains(QStringLiteral("第 1 行")));
    QVERIFY(!ScriptProtocolParser::check(QStringLiteral("var x = 1;"), &error));
    definition.script = QStringLiteral("var x = 1;");
    QVERIFY(!definition.validate(&error));
    definition.script = QString::fromUtf8(kScriptProtocol);
    definition.scriptChannels.clear();
    QVERIFY(!definition.validate(&error));

    // JSON 往返
    definition.scriptChannels = {{QStringLiteral("Speed"), QStringLiteral("rpm")}};
    const CustomProtocolDefinition loaded = CustomProtocolDefinition::fromJson(definition.toJson(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(loaded.format, CustomFormat::Script);
    QCOMPARE(loaded.script, definition.script);
    QCOMPARE(loaded.channels().size(), 1);
    QCOMPARE(loaded.channels().at(0).unit, QStringLiteral("rpm"));
}

// 走解码器：帧和乱码、半截混在一起，分两次送；通道名、单位自动设好
void TestProtocol::scriptProtocolThroughDecoder()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("脚本");
    definition.format = CustomFormat::Script;
    definition.script = QString::fromUtf8(kScriptProtocol);
    definition.scriptChannels = {{QStringLiteral("Speed"), QStringLiteral("rpm")}, {QStringLiteral("Iq"), QStringLiteral("A")}};
    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy text(&decoder, &StreamDecoder::textReceived);
    const QByteArray stream = QByteArray("junk") + scriptFrame({100, 20}) + QByteArray("\xAA\x55\xFF", 3)
                              + scriptFrame({-100, -20});
    decoder.feed(stream.left(9));
    decoder.feed(stream.mid(9));
    QList<QList<float>> got;
    for (const auto &args : frames)
        got += args.at(0).value<QList<QList<float>>>();
    QCOMPARE(got.size(), 2);
    QCOMPARE(got.at(0), (QList<float>{10.0f, 2.0f}));
    QCOMPARE(got.at(1), (QList<float>{-10.0f, -2.0f}));
    QCOMPARE(text.count(), 1);
}

void TestProtocol::scriptConsumeIsNotUnknown()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("心跳");
    definition.format = CustomFormat::Script;
    const QString code = QStringLiteral(
        "function parse(b) {\n"
        "    if (b[0] === 0xCC) return b.length < 3 ? undefined : {length: 3};\n"
        "    if (b[0] === 0xEE) return {length: 2, static: {}};\n"
        "    return {skip: 1};\n"
        "}\n");
    definition.script = code;
    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    decoder.feed(bytesFromHex("CC 01 02 EE 00 CC 03 04"));
    QCOMPARE(decoder.stats().unknownBytes, 0);
    decoder.feed(bytesFromHex("01 02"));
    QCOMPARE(decoder.stats().unknownBytes, 2);
}

void TestProtocol::frameLogRecords()
{
    const char *json = R"({
        "name": "带校验",
        "header": "AA 55",
        "length": { "mode": "fixed", "frame": 5 },
        "fields": [ { "name": "v", "type": "u16", "offset": 2 } ],
        "checksum": { "type": "sum8", "offset": 4, "from": 0, "to": 4 }
    })";
    QString error;
    const CustomProtocolDefinition definition = definitionFrom(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    FrameLog log;
    StreamDecoder decoder;
    decoder.setFrameLog(&log);
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);

    const QByteArray good = bytesFromHex("AA 55 01 00 00");  // 和 = AA + 55 + 01 = 0x100 → 0x00
    const QByteArray bad = bytesFromHex("AA 55 02 00 77");
    decoder.feed(good);
    QCOMPARE(log.lastSequence(), 0);  // 没人看：不记

    log.acquire();
    decoder.feed(bytesFromHex("01 02") + good + bad);
    const QList<FrameLog::Record> records = log.since(0);
    QCOMPARE(records.size(), 3);
    QCOMPARE(records.at(0).kind, FrameLog::Kind::Unknown);  // 开头两个认不出的字节合成一条
    QCOMPARE(records.at(0).raw, bytesFromHex("01 02"));
    QCOMPARE(records.at(1).kind, FrameLog::Kind::Frame);
    QCOMPARE(records.at(1).source, QStringLiteral("带校验"));
    QCOMPARE(records.at(1).raw, good);
    QCOMPARE(records.at(1).values, (QList<float>{1.0f}));
    QCOMPARE(records.at(2).kind, FrameLog::Kind::Discarded);
    QVERIFY2(records.at(2).note.contains(QStringLiteral("0x77")) && records.at(2).note.contains(QStringLiteral("0x01")),
             qPrintable(records.at(2).note));
    QVERIFY(records.at(1).sequence < records.at(2).sequence);
    QCOMPARE(log.since(records.at(1).sequence).size(), 1);

    // 自动识别：JustFloat、FireWater、文字、#CH 各是什么
    StreamDecoder automatic;
    automatic.setFrameLog(&log);
    log.clear();
    const qint64 before = log.lastSequence();
    QByteArray justFloat;
    const float one = 1.5f;
    justFloat.append(reinterpret_cast<const char *>(&one), 4);
    justFloat.append("\x00\x00\x80\x7f", 4);
    automatic.feed("#CH a,b\nhello\n1,2\n" + justFloat);
    const QList<FrameLog::Record> mixed = log.since(before);
    QCOMPARE(mixed.size(), 4);
    QCOMPARE(mixed.at(0).source, QStringLiteral("#CH"));
    QCOMPARE(mixed.at(1).source, QStringLiteral("文字"));
    QCOMPARE(mixed.at(1).note, QStringLiteral("hello"));
    QCOMPARE(mixed.at(2).source, QStringLiteral("FireWater"));
    QCOMPARE(mixed.at(3).source, QStringLiteral("JustFloat"));
    QCOMPARE(mixed.at(3).length, 8);

    // 最多留 kCapacity 条
    for (int i = 0; i < FrameLog::kCapacity + 10; ++i)
        automatic.feed("x\n");
    QCOMPARE(log.since(0).size(), FrameLog::kCapacity);
    log.release();
    QVERIFY(!log.isActive());
}

QTEST_GUILESS_MAIN(TestProtocol)
// 「＋ 新建」菜单里的示例：每个都能通过校验，样例数据拆出来的值对得上，名字不重复
void TestProtocol::builtInExamples()
{
    const QList<CustomProtocolExamples::Example> examples = CustomProtocolExamples::all();
    QVERIFY(examples.size() >= 6);
    QSet<QString> titles;
    for (const CustomProtocolExamples::Example &example : examples) {
        QVERIFY2(!titles.contains(example.title), qPrintable(example.title));
        titles.insert(example.title);
        QCOMPARE(example.definition.name, example.title);
        QString error;
        QVERIFY2(example.definition.validate(&error), qPrintable(example.title + QStringLiteral("：") + error));

        // JSON 往返后还是同一个协议(加进列表后要存起来)
        const CustomProtocolDefinition roundTrip = CustomProtocolDefinition::fromJson(example.definition.toJson(), &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));

        for (const CustomProtocolDefinition &definition : {example.definition, roundTrip}) {
            StreamDecoder decoder;
            decoder.setCustomParser(definition.makeParser());
            decoder.setMode(StreamDecoder::Mode::Custom);
            QSignalSpy received(&decoder, &StreamDecoder::framesDecoded);
            decoder.feed(example.sample);
            QVERIFY2(received.size() == 1, qPrintable(example.title));
            const auto frames = received.first().first().value<QList<QList<float>>>();
            QCOMPARE(frames.size(), 1);
            QCOMPARE(frames.first().size(), example.expected.size());
            for (int i = 0; i < example.expected.size(); ++i)
                QVERIFY2(qAbs(frames.first().at(i) - example.expected.at(i)) < 1e-3,
                         qPrintable(QStringLiteral("%1 第 %2 路：%3").arg(example.title).arg(i).arg(frames.first().at(i))));
            QCOMPARE(decoder.stats().unknownBytes, 0);
        }
    }
}

// 生成的单片机代码：每个二进制 / 文本示例都能生成；机器上有 C 编译器时真的编译运行，
// 用示例的期望值打包出来的字节(文字)跟示例数据一模一样
void TestProtocol::generatedCode()
{
    QCOMPARE(ProtocolCodegen::identifier(QStringLiteral("转速 rpm"), 0), QStringLiteral("rpm"));
    QCOMPARE(ProtocolCodegen::identifier(QStringLiteral("2nd"), 0), QStringLiteral("ch_2nd"));
    QCOMPARE(ProtocolCodegen::identifier(QStringLiteral("电压"), 3), QStringLiteral("ch3"));

    const QString compiler = QStandardPaths::findExecutable(QStringLiteral("cc"));
    QTemporaryDir dir;
    int compiled = 0;
    for (const CustomProtocolExamples::Example &example : CustomProtocolExamples::all()) {
        QString code, error;
        const bool ok = ProtocolCodegen::generateC(example.definition, &code, &error);
        if (example.definition.format == CustomFormat::Script) {
            QVERIFY(!ok);
            QVERIFY(!error.isEmpty());
            continue;
        }
        QVERIFY2(ok, qPrintable(example.title + QStringLiteral("：") + error));
        QVERIFY(code.contains(QStringLiteral("_values_t")));
        if (compiler.isEmpty())
            continue;
        // 写个 main：按期望值填结构体，打包 / 拼文字，按十六进制打印出来
        const QString prefix = code.section(QStringLiteral("typedef struct {"), 1).section(QStringLiteral("} "), 1).section(QStringLiteral("_values_t"), 0, 0);
        QStringList fields;
        for (const QString &line : code.section(QStringLiteral("typedef struct {"), 1).section(QStringLiteral("} "), 0, 0).split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith(QStringLiteral("float ")))
                fields << t.mid(6).section(';', 0, 0);
        }
        QString main = code + QStringLiteral("\n#include <stdio.h>\nint main(void) {\n    %1_values_t v;\n").arg(prefix);
        for (int i = 0; i < fields.size(); ++i)
            main += QStringLiteral("    v.%1 = (float)(%2);\n").arg(fields.at(i)).arg(double(example.expected.value(i)), 0, 'g', 9);
        if (example.definition.format == CustomFormat::Text) {
            main += QStringLiteral("    char buf[256]; int n = %1_format(&v, buf, sizeof buf);\n").arg(prefix);
            main += QStringLiteral("    for (int i = 0; i < n; i++) printf(\"%02X\", (unsigned char)buf[i]);\n    return 0;\n}\n");
        } else {
            main += QStringLiteral("    uint8_t buf[256]; uint32_t n = %1_pack(&v, buf);\n").arg(prefix);
            main += QStringLiteral("    for (uint32_t i = 0; i < n; i++) printf(\"%02X\", buf[i]);\n    return 0;\n}\n");
        }
        const QString source = dir.filePath(QStringLiteral("gen%1.c").arg(compiled));
        const QString binary = dir.filePath(QStringLiteral("gen%1").arg(compiled));
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(main.toUtf8());
        file.close();
        QProcess cc;
        cc.start(compiler, {QStringLiteral("-std=c99"), QStringLiteral("-Wall"), QStringLiteral("-Werror"), source, QStringLiteral("-o"), binary});
        QVERIFY(cc.waitForFinished(30000));
        QVERIFY2(cc.exitCode() == 0, qPrintable(example.title + QStringLiteral("\n") + QString::fromLocal8Bit(cc.readAllStandardError())));
        QProcess run;
        run.start(binary, {});
        QVERIFY(run.waitForFinished(10000));
        const QByteArray bytes = QByteArray::fromHex(run.readAllStandardOutput());
        // 文本示例的数字格式可能不一样(2.5 / 2.50)：拿去解析一遍再比值
        StreamDecoder decoder;
        decoder.setCustomParser(example.definition.makeParser());
        decoder.setMode(StreamDecoder::Mode::Custom);
        QSignalSpy received(&decoder, &StreamDecoder::framesDecoded);
        decoder.feed(bytes);
        QVERIFY2(received.size() == 1, qPrintable(example.title + QStringLiteral("：") + QString::fromLatin1(bytes.toHex(' '))));
        if (example.definition.format == CustomFormat::Binary)
            QCOMPARE(bytes.toHex(' '), example.sample.toHex(' '));
        ++compiled;
    }
    if (compiler.isEmpty())
        QSKIP("没有 C 编译器(cc)：只检查了能生成");
    QVERIFY(compiled >= 6);
}

// JavaScript 协议返回 static：静态通道(名字可以带 [单位])，经解码器发 staticValuesReceived
void TestProtocol::scriptStaticValues()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("带状态");
    definition.format = CustomFormat::Script;
    definition.scriptChannels = {{QStringLiteral("I"), QStringLiteral("A")}};
    // 0xA1 xx：一帧数据；0xB2 模式 故障：一帧静态
    definition.script = QStringLiteral(
        "function parse(b) {\n"
        "  if (b.length < 2) return;\n"
        "  if (b[0] === 0xA1) return {length: 2, values: [b[1]]};\n"
        "  if (b[0] === 0xB2) { if (b.length < 3) return; return {length: 3, static: {模式: b[1], \"温度[°C]\": b[2]}}; }\n"
        "  return {skip: 1};\n"
        "}\n");
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));
    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy statics(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    decoder.feed(QByteArray::fromHex("A105B2022AA106") + QByteArray("#VAL 档位=3\n"));
    QCOMPARE(statics.size(), 2);  // 脚本的 static 和插在中间的 #VAL 行都认
    const auto names = statics.first().at(0).value<QList<ChannelMeta>>();
    QCOMPARE(names.size(), 2);
    QCOMPARE(names.at(0).name, QStringLiteral("模式"));
    QCOMPARE(names.at(1).name, QStringLiteral("温度"));
    QCOMPARE(names.at(1).unit, QStringLiteral("°C"));
    QCOMPARE(statics.first().at(1).value<QList<float>>(), (QList<float>{2, 42}));
    QCOMPARE(statics.at(1).at(0).value<QList<ChannelMeta>>().first().name, QStringLiteral("档位"));
    int count = 0;
    for (const QList<QVariant> &signal : frames)
        count += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(count, 2);
}

// 说明行的前缀、分隔符可以改：设备已经在发 "STAT:mode=2;fault=0x1F" 这种(固件改不了)也能当静态通道；
// 前缀空着 = 不认；以字母结尾的前缀后面要跟空格；默认的不写进 JSON，老定义照样读
void TestProtocol::customDescriptorSyntax()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("改了说明行");
    definition.format = CustomFormat::Text;
    definition.templates = {QStringLiteral("I={I:A}")};
    definition.descriptors.statics = QStringLiteral("STAT:");
    definition.descriptors.channels = QString();  // 不认通道名行
    definition.descriptors.deviceId = QStringLiteral("BOARD");
    definition.descriptors.assign = QStringLiteral(":");
    definition.descriptors.separator = QStringLiteral(";");
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));

    // JSON 来回一趟不变；默认的不写 descriptors
    const QJsonObject json = definition.toJson();
    QVERIFY(json.contains(QStringLiteral("descriptors")));
    const CustomProtocolDefinition loaded = CustomProtocolDefinition::fromJson(json, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(loaded.descriptors == definition.descriptors);
    CustomProtocolDefinition plain = definition;
    plain.descriptors = {};
    QVERIFY(!plain.toJson().contains(QStringLiteral("descriptors")));
    QVERIFY(CustomProtocolDefinition::fromJson(plain.toJson()).descriptors.isDefault());

    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setDescriptorSyntax(definition.descriptors);
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy statics(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy ids(&decoder, &StreamDecoder::deviceIdReceived);
    QSignalSpy channels(&decoder, &StreamDecoder::channelInfoReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    decoder.feed("I=1.5\nSTAT:模式:2; 故障码[bit]:0x1F\nBOARD 电机板\nBOARDX\n#VAL 模式=3\n#CH a,b\nI=2\n");
    QCOMPARE(statics.size(), 1);
    const auto names = statics.first().at(0).value<QList<ChannelMeta>>();
    QCOMPARE(names.size(), 2);
    QCOMPARE(names.at(1).name, QStringLiteral("故障码"));
    QCOMPARE(names.at(1).unit, QStringLiteral("bit"));
    QCOMPARE(statics.first().at(1).value<QList<float>>(), (QList<float>{2, 31}));
    QCOMPARE(ids.size(), 1);
    QCOMPARE(ids.first().first().toString(), QStringLiteral("电机板"));
    QCOMPARE(channels.size(), 0);  // 通道名前缀空着：#CH 不认
    int frameCount = 0;  // 说明行之前的帧先交出去，所以可能分几次
    for (const QList<QVariant> &signal : frames)
        frameCount += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(frameCount, 2);
    // BOARDX(前缀后面没空格)、默认写法的 #VAL、#CH 都当普通文字
    QCOMPARE(texts.size(), 3);
    QCOMPARE(texts.at(1).first().toString(), QStringLiteral("#VAL 模式=3"));

    // 二进制协议：前缀改成符号结尾的，插在帧中间照样认；默认的 #VAL 不认了
    CustomProtocolDefinition binary;
    binary.name = QStringLiteral("二进制");
    binary.header = QByteArray::fromHex("AA");
    binary.length.frameLength = 2;
    binary.fields = {CustomField{QStringLiteral("x"), QString(), CustomFieldType::UInt8, CustomEndianness::Little, 1, 1.0, 0.0}};
    binary.descriptors.statics = QStringLiteral("$S,");
    QVERIFY2(binary.validate(&error), qPrintable(error));
    StreamDecoder binaryDecoder;
    binaryDecoder.setCustomParser(binary.makeParser());
    binaryDecoder.setDescriptorSyntax(binary.descriptors);
    binaryDecoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy binaryStatics(&binaryDecoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy binaryFrames(&binaryDecoder, &StreamDecoder::framesDecoded);
    binaryDecoder.feed(QByteArray::fromHex("AA01") + "$S,档位=4\n" + QByteArray::fromHex("AA02") + "#VAL 档位=5\n" + QByteArray::fromHex("AA03"));
    QCOMPARE(binaryStatics.size(), 1);
    QCOMPARE(binaryStatics.first().at(1).value<QList<float>>(), (QList<float>{4}));
    int count = 0;
    for (const QList<QVariant> &signal : binaryFrames)
        count += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(count, 3);

    // 写错了的组合
    DescriptorSyntax bad;
    bad.separator = QStringLiteral("=");
    QVERIFY(!bad.validate(&error));
    bad = {};
    bad.deviceId = QStringLiteral("#VAL");
    QVERIFY(!bad.validate(&error));
    bad = {};
    bad.assign = QString();
    QVERIFY(!bad.validate(&error));
}

// 文本模板协议的静态通道模板：设备发 "$CFG,2,1500" 这种不带名字的行也能当静态通道；
// 不算波形通道，名字不能跟波形通道重名；生成的 C 代码多一个拼这一行的函数
void TestProtocol::textStaticTemplates()
{
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("motor");
    definition.format = CustomFormat::Text;
    definition.templates = {QStringLiteral("I={I:A},V={V:V}")};
    definition.staticTemplates = {QStringLiteral("$CFG,{mode},{target:rpm}"), QStringLiteral("FAULT {fault}")};
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));
    QCOMPARE(definition.channels().size(), 2);  // 静态的不算波形通道

    const CustomProtocolDefinition loaded = CustomProtocolDefinition::fromJson(definition.toJson(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(loaded.staticTemplates, definition.staticTemplates);

    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy statics(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    QSignalSpy texts(&decoder, &StreamDecoder::textReceived);
    decoder.feed("I=1,V=12\n$CFG,2,1.5e3\nFAULT 0x1F\n#VAL 档位=3\n$CFG,x,1\n");
    QCOMPARE(statics.size(), 3);
    const auto names = statics.first().at(0).value<QList<ChannelMeta>>();
    QCOMPARE(names.size(), 2);
    QCOMPARE(names.at(0).name, QStringLiteral("mode"));
    QCOMPARE(names.at(1).unit, QStringLiteral("rpm"));
    QCOMPARE(statics.first().at(1).value<QList<float>>(), (QList<float>{2, 1500}));
    QCOMPARE(statics.at(1).at(1).value<QList<float>>(), (QList<float>{31}));
    QCOMPARE(statics.at(2).at(0).value<QList<ChannelMeta>>().first().name, QStringLiteral("档位"));  // #VAL 行照样认
    QCOMPARE(frames.size(), 1);
    QCOMPARE(texts.size(), 1);  // 对不上的 "$CFG,x,1" 照普通文字

    // 跟波形通道重名不行；只有静态模板也行
    CustomProtocolDefinition clash = definition;
    clash.staticTemplates = {QStringLiteral("S {I}")};
    QVERIFY(!clash.validate(&error));
    QVERIFY(error.contains(QStringLiteral("I")));
    CustomProtocolDefinition onlyStatic = definition;
    onlyStatic.templates.clear();
    QVERIFY2(onlyStatic.validate(&error), qPrintable(error));

    // C 代码：两个静态通道函数，编译、运行一下，拼出来的行再解析回去
    QString code;
    QVERIFY2(ProtocolCodegen::generateC(definition, &code, &error), qPrintable(error));
    QVERIFY(code.contains(QStringLiteral("motor_static1_format(float mode, float target, char *buf, size_t size)")));
    QVERIFY(code.contains(QStringLiteral("motor_static2_format(float fault, char *buf, size_t size)")));
    QString onlyCode;
    QVERIFY2(ProtocolCodegen::generateC(onlyStatic, &onlyCode, &error), qPrintable(error));
    QVERIFY(!onlyCode.contains(QStringLiteral("_values_t")));
    QVERIFY(onlyCode.contains(QStringLiteral("motor_static1_format")));
    const QString compiler = QStandardPaths::findExecutable(QStringLiteral("cc"));
    if (compiler.isEmpty())
        QSKIP("没有 C 编译器(cc)：只检查了能生成");
    QTemporaryDir dir;
    // 生成的是头文件，跟单片机工程里一样 #include 进来用：clang 对 .c 里没调用的 static inline 函数报 unused，头文件里的不报
    QFile header(dir.filePath(QStringLiteral("motor_protocol.h")));
    QVERIFY(header.open(QIODevice::WriteOnly));
    header.write(code.toUtf8());
    header.close();
    const QString source = dir.filePath(QStringLiteral("static.c"));
    const QString binary = dir.filePath(QStringLiteral("static"));
    QFile file(source);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QStringLiteral("#include \"motor_protocol.h\"\nint main(void) {\n    char buf[64];\n    motor_static1_format(3, 1200, buf, sizeof buf);\n"
                              "    fputs(buf, stdout);\n    motor_static2_format(5, buf, sizeof buf);\n    fputs(buf, stdout);\n"
                              "    return 0;\n}\n").toUtf8());
    file.close();
    QProcess cc;
    cc.start(compiler, {QStringLiteral("-std=c99"), QStringLiteral("-Wall"), QStringLiteral("-Werror"), source, QStringLiteral("-o"), binary});
    QVERIFY(cc.waitForFinished(30000));
    QVERIFY2(cc.exitCode() == 0, qPrintable(QString::fromLocal8Bit(cc.readAllStandardError())));
    QProcess run;
    run.start(binary, {});
    QVERIFY(run.waitForFinished(10000));
    // Windows 上标准输出是文本模式，\n 写出来变成 \r\n
    QCOMPARE(run.readAllStandardOutput().replace("\r\n", "\n"), QByteArray("$CFG,3,1200\nFAULT 5\n"));
}

// 二进制静态帧：靠帧类型字节认出来，按名字更新静态通道，跟波形帧共用帧头、长度、校验；
// 固定长度时静态帧可以另有长度；C 代码多一个 xxx_static_pack，打出来的帧解析回去值一样
void TestProtocol::binaryStaticFrames()
{
    // AA 55 01 <I i16> <V u16> 和校验：波形帧(8 字节)；AA 55 02 <模式 u8> <故障 u16 大端> 和校验：静态帧(7 字节)
    CustomProtocolDefinition definition;
    definition.name = QStringLiteral("drive");
    definition.header = QByteArray::fromHex("AA55");
    definition.length.frameLength = 8;
    definition.fields = {CustomField{QStringLiteral("I"), QStringLiteral("A"), CustomFieldType::Int16, CustomEndianness::Little, 3, 0.01, 0.0},
                         CustomField{QStringLiteral("V"), QStringLiteral("V"), CustomFieldType::UInt16, CustomEndianness::Little, 5, 0.1, 0.0}};
    definition.checksum.type = Checksum::Type::Sum8;
    definition.checksum.offset = -1;
    definition.checksum.from = 0;
    definition.checksum.to = -1;
    CustomStaticFrame statics;
    statics.matchOffset = 2;
    statics.matchBytes = QByteArray::fromHex("02");
    statics.frameLength = 7;
    statics.fields = {CustomField{QStringLiteral("模式"), QString(), CustomFieldType::UInt8, CustomEndianness::Little, 3, 1.0, 0.0},
                      CustomField{QStringLiteral("故障码"), QString(), CustomFieldType::UInt16, CustomEndianness::Big, 4, 1.0, 0.0}};
    definition.staticFrames = {statics};
    definition.matchOffset = 2;  // 波形帧也写了怎么认：01
    definition.matchBytes = QByteArray::fromHex("01");
    QString error;
    QVERIFY2(definition.validate(&error), qPrintable(error));
    QCOMPARE(definition.channels().size(), 2);  // 静态帧的字段不算波形通道

    const CustomProtocolDefinition loaded = CustomProtocolDefinition::fromJson(definition.toJson(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(loaded.staticFrames.size(), 1);
    QCOMPARE(loaded.staticFrames.first().matchBytes, statics.matchBytes);
    QCOMPARE(loaded.staticFrames.first().frameLength, 7);
    QCOMPARE(loaded.staticFrames.first().fields.at(1).endian, CustomEndianness::Big);
    QCOMPARE(loaded.matchBytes, definition.matchBytes);
    QVERIFY(!loaded.toJson().value(QStringLiteral("staticFrames")).toArray().isEmpty());

    auto withSum = [](QByteArray frame) {
        quint8 sum = 0;
        for (char c : frame)
            sum = quint8(sum + quint8(c));
        return frame + char(sum);
    };
    const QByteArray wave = withSum(QByteArray::fromHex("AA550164007800"));  // I = 1.00 A, V = 12.0 V
    const QByteArray stat = withSum(QByteArray::fromHex("AA550203001F"));    // 模式 3，故障码 0x001F
    StreamDecoder decoder;
    decoder.setCustomParser(definition.makeParser());
    decoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy staticsSpy(&decoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy frames(&decoder, &StreamDecoder::framesDecoded);
    decoder.feed(wave + stat.left(2));  // 静态帧拆成两半到：前半段等着
    decoder.feed(stat.mid(2) + wave);
    decoder.feed(withSum(QByteArray::fromHex("AA550764007800")));  // 帧类型 07 哪种都不是：不要
    QCOMPARE(staticsSpy.size(), 1);
    QCOMPARE(staticsSpy.first().at(0).value<QList<ChannelMeta>>().at(1).name, QStringLiteral("故障码"));
    QCOMPARE(staticsSpy.first().at(1).value<QList<float>>(), (QList<float>{3, 31}));
    int count = 0;
    for (const QList<QVariant> &signal : frames)
        count += int(signal.first().value<QList<QList<float>>>().size());
    QCOMPARE(count, 2);
    QVERIFY(decoder.stats().unknownBytes > 0);  // 只有那个 07 帧

    // 长度写在帧里：AA 55 <长度> <类型> …，静态帧短一点也能认
    CustomProtocolDefinition field = definition;
    field.length = {};
    field.length.mode = CustomLength::Mode::Field;
    field.length.offset = 2;
    field.length.size = 1;
    field.fields[0].offset = 4;
    field.fields[1].offset = 6;
    field.staticFrames[0].matchOffset = 3;
    field.matchOffset = 3;
    field.staticFrames[0].frameLength = 0;
    field.staticFrames[0].fields[0].offset = 4;
    field.staticFrames[0].fields[1].offset = 5;
    QVERIFY2(field.validate(&error), qPrintable(error));
    StreamDecoder fieldDecoder;
    fieldDecoder.setCustomParser(field.makeParser());
    fieldDecoder.setMode(StreamDecoder::Mode::Custom);
    QSignalSpy fieldStatics(&fieldDecoder, &StreamDecoder::staticValuesReceived);
    QSignalSpy fieldFrames(&fieldDecoder, &StreamDecoder::framesDecoded);
    fieldDecoder.feed(withSum(QByteArray::fromHex("AA550901640078 00").replace(' ', "")) + withSum(QByteArray::fromHex("AA550802050000")));
    QCOMPARE(fieldStatics.size(), 1);
    QCOMPARE(fieldStatics.first().at(1).value<QList<float>>(), (QList<float>{5, 0}));
    QCOMPARE(fieldFrames.size(), 1);

    // 写错了：没写怎么认、字段没名字、跟波形通道重名、超出帧长
    CustomProtocolDefinition bad = definition;
    bad.staticFrames[0].matchBytes.clear();
    QVERIFY(!bad.validate(&error));
    bad = definition;
    bad.staticFrames[0].fields[0].name.clear();
    QVERIFY(!bad.validate(&error));
    bad = definition;
    bad.staticFrames[0].fields[0].name = QStringLiteral("I");
    QVERIFY(!bad.validate(&error));
    bad = definition;
    bad.staticFrames[0].frameLength = 5;
    QVERIFY(!bad.validate(&error));

    // C 代码：静态帧一个结构体 + 打包函数，打出来跟上面手写的一样
    QString code;
    QVERIFY2(ProtocolCodegen::generateC(definition, &code, &error), qPrintable(error));
    QVERIFY(code.contains(QStringLiteral("drive_static_t")));
    QVERIFY(code.contains(QStringLiteral("drive_static_pack(const drive_static_t *v, uint8_t *buf)")));
    QVERIFY(code.contains(QStringLiteral("#define DRIVE_STATIC_SIZE 7u")));
    const QString compiler = QStandardPaths::findExecutable(QStringLiteral("cc"));
    if (compiler.isEmpty())
        QSKIP("没有 C 编译器(cc)：只检查了能生成");
    QTemporaryDir dir;
    const QString source = dir.filePath(QStringLiteral("frame.c"));
    const QString binary = dir.filePath(QStringLiteral("frame"));
    QFile file(source);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write((code + QStringLiteral("\n#include <stdio.h>\nint main(void) {\n    uint8_t buf[32];\n"
                                      "    drive_values_t v = {1.0f, 12.0f};\n    uint32_t n = drive_pack(&v, buf);\n"
                                      "    for (uint32_t i = 0; i < n; i++) printf(\"%02X\", buf[i]);\n"
                                      "    drive_static_t s = {3, 31};\n    n = drive_static_pack(&s, buf);\n"
                                      "    for (uint32_t i = 0; i < n; i++) printf(\"%02X\", buf[i]);\n    return 0;\n}\n")).toUtf8());
    file.close();
    QProcess cc;
    cc.start(compiler, {QStringLiteral("-std=c99"), QStringLiteral("-Wall"), QStringLiteral("-Werror"), source, QStringLiteral("-o"), binary});
    QVERIFY(cc.waitForFinished(30000));
    QVERIFY2(cc.exitCode() == 0, qPrintable(QString::fromLocal8Bit(cc.readAllStandardError())));
    QProcess run;
    run.start(binary, {});
    QVERIFY(run.waitForFinished(10000));
    QCOMPARE(QByteArray::fromHex(run.readAllStandardOutput()).toHex(' '), (wave + stat).toHex(' '));
}

#include "tst_protocol.moc"
