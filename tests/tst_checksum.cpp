// 参数化 CRC 引擎(#12)：预设的标准校验值、64 位、分块、字节区间、文件、输出格式、JSON
#include <QtTest>

#include <QRandomGenerator>
#include <QTemporaryDir>

#include "comm/checksum.h"

using namespace Checksum;

class TestChecksum : public QObject
{
    Q_OBJECT

private slots:
    void presetsMatchCatalogue();
    void wideAndMixedReflection();
    void legacyTypesAgree();
    void chunkedEqualsWhole();
    void byteRange();
    void fileWithRangeAndCancel();
    void formatAndParse();
    void hexBytes();
    void settingsJson();
};

static const QByteArray kCheck("123456789");

void TestChecksum::presetsMatchCatalogue()
{
    QCOMPARE(presets().size(), 21);
    for (const CrcPreset &preset : presets()) {
        QVERIFY2(preset.spec.isValid(), qPrintable(preset.name));
        const quint64 value = Crc::compute(preset.spec, kCheck);
        QVERIFY2(value == preset.check, qPrintable(QStringLiteral("%1: 0x%2，应为 0x%3")
                                                       .arg(preset.name, QString::number(value, 16),
                                                            QString::number(preset.check, 16))));
        QCOMPARE(presetName(preset.spec), preset.name);
    }
    CrcSpec spec;
    QVERIFY(findPreset(QStringLiteral("crc16 modbus"), &spec));
    QCOMPARE(spec.init, quint64(0xFFFF));
    QVERIFY(findPreset(QStringLiteral("CRC_16_CCITT_FALSE"), &spec));
    QCOMPARE(spec.refIn, false);
    QVERIFY(!findPreset(QStringLiteral("CRC-99"), &spec));
    QVERIFY(!findPreset(QString(), &spec));
}

void TestChecksum::wideAndMixedReflection()
{
    // 64 位：CRC-64/XZ(反转)、CRC-64/ECMA-182(不反转)
    const CrcSpec xz{64, 0x42F0E1EBA9EA3693ull, ~0ull, ~0ull, true, true};
    QCOMPARE(Crc::compute(xz, kCheck), 0x995DC9BBDF1939FAull);
    const CrcSpec ecma{64, 0x42F0E1EBA9EA3693ull, 0, 0, false, false};
    QCOMPARE(Crc::compute(ecma, kCheck), 0x6C40DF5F0B497347ull);
    // 输入不反转、输出反转：CRC-12/UMTS
    const CrcSpec umts{12, 0x80F, 0, 0, false, true};
    QCOMPARE(Crc::compute(umts, kCheck), quint64(0xDAF));
    // 3 位：CRC-3/ROHC
    const CrcSpec rohc3{3, 0x3, 0x7, 0, true, true};
    QCOMPARE(Crc::compute(rohc3, kCheck), quint64(0x6));
    // 空数据：初值经过输出处理
    CrcSpec crc32;
    QVERIFY(findPreset(QStringLiteral("CRC-32"), &crc32));
    QCOMPARE(Crc::compute(crc32, QByteArray()), quint64(0));
}

void TestChecksum::legacyTypesAgree()
{
    // 原来的固定算法(协议、指令补校验在用)跟新引擎对应的预设一致
    QByteArray data(1000, Qt::Uninitialized);
    for (char &c : data)
        c = char(QRandomGenerator::global()->bounded(256));
    const struct
    {
        Type type;
        const char *preset;
    } pairs[] = {{Type::Crc8, "CRC-8"},
                 {Type::Crc16Modbus, "CRC-16/MODBUS"},
                 {Type::Crc16Ccitt, "CRC-16/CCITT-FALSE"},
                 {Type::Crc32, "CRC-32"}};
    for (const auto &pair : pairs) {
        CrcSpec spec;
        QVERIFY(findPreset(QLatin1String(pair.preset), &spec));
        QCOMPARE(Crc::compute(spec, data), quint64(compute(pair.type, data)));
    }
}

void TestChecksum::chunkedEqualsWhole()
{
    QByteArray data(100000, Qt::Uninitialized);
    for (char &c : data)
        c = char(QRandomGenerator::global()->bounded(256));
    for (const CrcPreset &preset : presets()) {
        Crc crc(preset.spec);
        qsizetype at = 0;
        int chunk = 1;
        while (at < data.size()) {
            const qsizetype n = qMin<qsizetype>(chunk, data.size() - at);
            crc.update(QByteArrayView(data).sliced(at, n));
            at += n;
            chunk = chunk * 3 + 1;
        }
        QCOMPARE(crc.value(), Crc::compute(preset.spec, data));
        crc.reset();
        crc.update(kCheck);
        QCOMPARE(crc.value(), preset.check);
    }
}

void TestChecksum::byteRange()
{
    qint64 begin = 0;
    qint64 stop = 0;
    QVERIFY(ByteRange{}.isWhole());
    QVERIFY(ByteRange{}.resolve(10, &begin, &stop));
    QCOMPARE(begin, 0);
    QCOMPARE(stop, 10);
    QVERIFY((ByteRange{2, 8, 1}).resolve(10, &begin, &stop));
    QCOMPARE(begin, 2);
    QCOMPARE(stop, 7);
    QString error;
    QVERIFY(!(ByteRange{0, 20, 0}).resolve(10, &begin, &stop, &error));
    QVERIFY(error.contains(QStringLiteral("超出")));
    QVERIFY(!(ByteRange{8, -1, 4}).resolve(10, &begin, &stop, &error));
    QVERIFY(!(ByteRange{-1, -1, 0}).resolve(10, &begin, &stop, &error));
    QVERIFY((ByteRange{10, -1, 0}).resolve(10, &begin, &stop));  // 空区间允许(起点在末尾)
    QCOMPARE(stop - begin, 0);

    // 固件末尾自带 4 字节 CRC：排除后算出来的就是那 4 字节
    CrcSpec crc32;
    QVERIFY(findPreset(QStringLiteral("CRC-32"), &crc32));
    const QByteArray firmware = kCheck + encode(0xCBF43926u, 4, false);
    Result result;
    QVERIFY(computeData(firmware, crc32, ByteRange{0, -1, 4}, &result));
    QCOMPARE(result.value, quint64(0xCBF43926));
    QCOMPARE(result.bytes, 9);
    const ByteRange range{3, 100, 2};
    QCOMPARE(ByteRange::fromJson(range.toJson()), range);
    QVERIFY(ByteRange{}.toJson().isEmpty());
}

void TestChecksum::fileWithRangeAndCancel()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("fw.bin"));
    QByteArray data(3 * 1024 * 1024 + 17, Qt::Uninitialized);  // 跨好几块
    for (char &c : data)
        c = char(QRandomGenerator::global()->bounded(256));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(data);
    }
    CrcSpec spec;
    QVERIFY(findPreset(QStringLiteral("CRC-16/MODBUS"), &spec));
    Result result;
    QString error;
    QList<qint64> seen;
    QVERIFY(computeFile(path, spec, {}, &result, &error, [&seen](qint64 done, qint64) {
        seen << done;
        return true;
    }));
    QCOMPARE(result.value, Crc::compute(spec, data));
    QCOMPARE(result.bytes, data.size());
    QCOMPARE(seen.first(), 0);
    QCOMPARE(seen.last(), data.size());
    QVERIFY(seen.size() >= 4);

    const ByteRange range{100, -1, 4};
    QVERIFY(computeFile(path, spec, range, &result, &error));
    QCOMPARE(result.value, Crc::compute(spec, QByteArrayView(data).sliced(100, data.size() - 104)));
    QCOMPARE(result.bytes, data.size() - 104);

    // 中途取消
    QVERIFY(!computeFile(path, spec, {}, &result, &error, [](qint64 done, qint64) { return done < 1024 * 1024; }));
    QCOMPARE(error, QStringLiteral("已取消"));
    // 文件不存在、区间超出
    QVERIFY(!computeFile(dir.filePath(QStringLiteral("nope.bin")), spec, {}, &result, &error));
    QVERIFY(error.contains(QStringLiteral("无法打开")));
    QVERIFY(!computeFile(path, spec, ByteRange{0, data.size() + 1, 0}, &result, &error));
}

void TestChecksum::formatAndParse()
{
    CrcSpec modbus;
    QVERIFY(findPreset(QStringLiteral("CRC-16/MODBUS"), &modbus));
    OutputFormat out;
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("4B37"));
    out.bigEndian = false;  // Modbus RTU 帧里低字节在前
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("374B"));
    out.prefix = true;
    out.uppercase = false;
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("0x374b"));
    out = {};
    out.base = OutputFormat::Base::Dec;
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("19255"));
    out.base = OutputFormat::Base::Bin;
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("01001011 00110111"));
    out.bigEndian = false;
    QCOMPARE(format(0x4B37, modbus, out), QStringLiteral("00110111 01001011"));

    CrcSpec crc5;
    QVERIFY(findPreset(QStringLiteral("CRC-5/USB"), &crc5));
    out = {};
    QCOMPARE(format(0x19, crc5, out), QStringLiteral("19"));
    out.base = OutputFormat::Base::Bin;
    QCOMPARE(format(0x19, crc5, out), QStringLiteral("11001"));

    CrcSpec crc32;
    QVERIFY(findPreset(QStringLiteral("CRC-32"), &crc32));
    // 解析是格式的反过程；每种写法都能读回来
    for (const OutputFormat::Base base : {OutputFormat::Base::Hex, OutputFormat::Base::Dec, OutputFormat::Base::Bin}) {
        for (const bool big : {true, false}) {
            for (const bool prefix : {false, true}) {
                OutputFormat f;
                f.base = base;
                f.bigEndian = big;
                f.prefix = prefix;
                quint64 value = 0;
                const QString text = format(0xCBF43926, crc32, f);
                QVERIFY2(parseValue(text, crc32, f, &value), qPrintable(text));
                QCOMPARE(value, quint64(0xCBF43926));
            }
        }
    }
    quint64 value = 0;
    QVERIFY(parseValue(QStringLiteral("0x26 39 F4 CB"), crc32, OutputFormat{OutputFormat::Base::Hex, false}, &value));
    QCOMPARE(value, quint64(0xCBF43926));
    QVERIFY(parseValue(QStringLiteral("7"), crc5, {}, &value));  // 没写满整字节：就是数值
    QCOMPARE(value, quint64(7));
    QVERIFY(!parseValue(QStringLiteral("40"), crc5, {}, &value));  // 超出 5 位
    QVERIFY(!parseValue(QStringLiteral("xyz"), crc32, {}, &value));
    QVERIFY(!parseValue(QString(), crc32, {}, &value));
}

void TestChecksum::hexBytes()
{
    QByteArray bytes;
    QVERIFY(parseHexBytes(QStringLiteral("AA 55 0x01,02;03-0a:Ff"), &bytes));
    QCOMPARE(bytes, QByteArray::fromHex("aa550102030aff"));
    QVERIFY(parseHexBytes(QString(), &bytes));
    QVERIFY(bytes.isEmpty());
    QString error;
    QVERIFY(!parseHexBytes(QStringLiteral("AA 5"), &bytes, &error));
    QVERIFY(error.contains(QStringLiteral("奇数")));
    QVERIFY(!parseHexBytes(QStringLiteral("AA GG"), &bytes, &error));
    QVERIFY(error.contains(QStringLiteral("G")));
    QVERIFY(!parseHexBytes(QStringLiteral("AA ５５"), &bytes, &error));  // 全角数字
}

void TestChecksum::settingsJson()
{
    Settings settings;
    settings.preset = QStringLiteral("crc16/modbus");
    settings.range = {0, -1, 2};
    settings.output.bigEndian = false;
    QJsonObject json = settings.toJson();
    QCOMPARE(json.value("model").toString(), QStringLiteral("crc16/modbus"));
    Settings back = Settings::fromJson(json);
    QCOMPARE(back.preset, QStringLiteral("CRC-16/MODBUS"));  // 统一成目录里的写法
    QCOMPARE(back.effectiveSpec().init, quint64(0xFFFF));
    QCOMPARE(back.range, settings.range);
    QCOMPARE(back.output, settings.output);

    // 自定义 64 位参数：值超过 JSON 数字精度，按十六进制字符串存
    Settings custom;
    custom.preset.clear();
    custom.spec = {64, 0x42F0E1EBA9EA3693ull, ~0ull, ~0ull, true, true};
    json = custom.toJson();
    QVERIFY(!json.contains("model"));
    QCOMPARE(json.value("spec").toObject().value("poly").toString(), QStringLiteral("0x42F0E1EBA9EA3693"));
    back = Settings::fromJson(json);
    QVERIFY(back.preset.isEmpty());
    QCOMPARE(back.effectiveSpec(), custom.spec);
    QCOMPARE(Crc::compute(back.effectiveSpec(), kCheck), 0x995DC9BBDF1939FAull);

    // 参数非法：报错
    CrcSpec spec;
    QString error;
    QVERIFY(!specFromJson(QJsonObject{{"width", 70}}, &spec, &error));
    QVERIFY(!specFromJson(QJsonObject{{"width", 8}, {"poly", "0x107"}}, &spec, &error));
    QVERIFY(error.contains(QStringLiteral("超出位宽")));
    QVERIFY(specFromJson(QJsonObject{{"width", 8}, {"poly", 7}}, &spec, &error));  // 也认数字
    QCOMPARE(spec.poly, quint64(7));
}

QTEST_GUILESS_MAIN(TestChecksum)
#include "tst_checksum.moc"
