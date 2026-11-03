// 自定义协议（表单）的单元测试：帧头、长度、字段、字节序、缩放、校验、半截帧。
// 运行：构建后执行 ctest，或者直接运行 tst_protocol
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include <cmath>
#include <memory>

#include "comm/customprotocol.h"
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

QTEST_GUILESS_MAIN(TestProtocol)
#include "tst_protocol.moc"
