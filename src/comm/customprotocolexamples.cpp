#include "comm/customprotocolexamples.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>

namespace CustomProtocolExamples {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("CustomProtocolExamples", text);
}

QJsonObject field(const QString &name, const QString &unit, const char *type, int offset, const char *endian = nullptr,
                  double scale = 1.0)
{
    QJsonObject json{{"name", name}, {"unit", unit}, {"type", QString::fromLatin1(type)}, {"offset", offset}};
    if (endian)
        json.insert("endian", QString::fromLatin1(endian));
    if (scale != 1.0)
        json.insert("scale", scale);
    return json;
}

Example make(const QString &title, const QString &description, QJsonObject json, const QByteArray &sample,
             const QList<float> &expected)
{
    json.insert("version", 1);
    json.insert("name", title);
    Example example;
    example.title = title;
    example.description = description;
    example.definition = CustomProtocolDefinition::fromJson(json);
    example.sample = sample;
    example.expected = expected;
    return example;
}

} // namespace

QString defaultScript()
{
    return QStringLiteral(
        "// bytes：尚未解析的字节(Uint8Array)。返回：\n"
        "//   {length: n, values: [...]}  开头 n 个字节是一帧，values 按上面通道的顺序(也可以写 {Speed: 1500})\n"
        "//   {length: n, text: \"...\"}   开头 n 个字节是一行文字\n"
        "//   {skip: n}                   开头 n 个字节无法识别，丢掉\n"
        "//   不返回                      尚未收全\n"
        "// 能直接用：u16le / i16be / f32le …(取数)、crc16modbus / sum8 / xor8 …(校验)、find(找帧头)\n"
        "function parse(bytes) {\n"
        "    const start = find(bytes, [0xAA, 0x55]);\n"
        "    if (start < 0) return bytes.length > 1 ? {skip: bytes.length - 1} : undefined;\n"
        "    if (start > 0) return {skip: start};       // 帧头前面的乱码\n"
        "    if (bytes.length < 3) return;               // 长度尚未到\n"
        "    const count = bytes[2];                     // 后面有几个 int16\n"
        "    const total = 3 + count * 2 + 2;\n"
        "    if (bytes.length < total) return;\n"
        "    if (u16le(bytes, total - 2) !== crc16modbus(bytes, 0, total - 2))\n"
        "        return {skip: 1};                       // 校验不对：从下一个字节重新找\n"
        "    const values = [];\n"
        "    for (let i = 0; i < count; i++)\n"
        "        values.push(i16le(bytes, 3 + i * 2));\n"
        "    return {length: total, values: values};\n"
        "}\n");
}

QList<Example> all()
{
    QList<Example> examples;

    examples << make(tr("定长帧(帧头 + 两个 16 位数)"), tr("每帧字节数固定：帧头 AA 55，电压 u16 小端 ×0.001，电流 i16 大端 ×0.01"),
                     QJsonObject{{"header", "AA 55"},
                                 {"length", QJsonObject{{"mode", "fixed"}, {"frame", 8}}},
                                 {"fields", QJsonArray{field(tr("电压"), "V", "u16", 2, "little", 0.001),
                                                       field(tr("电流"), "A", "i16", 4, "big", 0.01)}},
                                 {"checksum", QJsonObject{{"type", "none"}}}},
                     QByteArray::fromHex("AA553930FE0C0000"), {12.345f, -5.0f});

    examples << make(tr("长度字段 + 累加和"), tr("第 3 个字节是整帧长度，最后一个字节是前面所有字节的累加和"),
                     QJsonObject{{"header", "AA 55"},
                                 {"length", QJsonObject{{"mode", "field"}, {"offset", 2}, {"size", 1}, {"includesHeader", true}}},
                                 {"fields", QJsonArray{field(tr("温度"), QStringLiteral("°C"), "i8", 3, nullptr, 0.5),
                                                       field(tr("湿度"), "%", "u8", 4)}},
                                 {"checksum", QJsonObject{{"type", "sum8"}, {"offset", -1}, {"from", 0}, {"to", -1}}}},
                     QByteArray::fromHex("AA550614324B"), {10.0f, 50.0f});

    examples << make(tr("数据长度 + CRC16 + 帧尾"), tr("第 3 个字节是数据部分的长度，CRC16(Modbus)小端，帧尾 0D 0A"),
                     QJsonObject{{"header", "AA 55"},
                                 {"tail", "0D 0A"},
                                 {"length", QJsonObject{{"mode", "field"}, {"offset", 2}, {"size", 1}, {"includesHeader", false},
                                                        {"payloadStart", 3}, {"trailerLength", 4}}},
                                 {"fields", QJsonArray{field(tr("转速"), "rpm", "u16", 3, "little")}},
                                 {"checksum", QJsonObject{{"type", "crc16-modbus"}, {"offset", -4}, {"from", 0}, {"to", -4}}}},
                     QByteArray::fromHex("AA5502F4010B140D0A"), {500.0f});

    examples << make(tr("三个 float + 校验"), tr("帧头 A5 5A，三路 float(小端)，最后一个字节是异或校验，常见的姿态 / 电机数据帧"),
                     QJsonObject{{"header", "A5 5A"},
                                 {"length", QJsonObject{{"mode", "fixed"}, {"frame", 15}}},
                                 {"fields", QJsonArray{field("X", "", "f32", 2, "little"), field("Y", "", "f32", 6, "little"),
                                                       field("Z", "", "f32", 10, "little")}},
                                 {"checksum", QJsonObject{{"type", "xor8"}, {"offset", -1}, {"from", 0}, {"to", -1}}}},
                     QByteArray::fromHex("A55A0000803F000000C00000404080"), {1.0f, -2.0f, 3.0f});

    examples << make(tr("文本：键值对"), tr("设备打印 speed=1500,iq=2.5 这种一行行文字"),
                     QJsonObject{{"format", "text"}, {"templates", QJsonArray{"speed={Speed:rpm},iq={Iq:A}"}}},
                     QByteArrayLiteral("speed=1500,iq=2.5\n"), {1500.0f, 2.5f});

    examples << make(tr("文本：逗号分隔"), tr("设备每行输出若干以逗号分隔的数值，例如 12.5,3.3,100"),
                     QJsonObject{{"format", "text"}, {"templates", QJsonArray{"{CH1},{CH2},{CH3}"}}},
                     QByteArrayLiteral("12.5,3.3,100\n"), {12.5f, 3.3f, 100.0f});

    examples << make(tr("JavaScript：变长帧"), tr("帧头 AA 55，第 3 个字节是后面有几个 int16，最后 CRC16(Modbus)；照着改成自己的格式"),
                     QJsonObject{{"format", "script"},
                                 {"script", defaultScript()},
                                 {"channels", QJsonArray{QJsonObject{{"name", "CH1"}, {"unit", ""}},
                                                         QJsonObject{{"name", "CH2"}, {"unit", ""}}}}},
                     QByteArray::fromHex("AA5502E803FEFF"), {1000.0f, -2.0f});
    // 上面这一帧的 CRC16 在下面补上：示例数据跟算法一起改，不用手算
    {
        Example &script = examples.last();
        quint16 crc = 0xFFFF;
        for (const char byte : script.sample) {
            crc ^= quint8(byte);
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc & 1) ? quint16((crc >> 1) ^ 0xA001) : quint16(crc >> 1);
        }
        script.sample.append(char(crc & 0xFF));
        script.sample.append(char(crc >> 8));
    }
    return examples;
}

} // namespace CustomProtocolExamples
