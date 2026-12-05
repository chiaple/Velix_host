#pragma once

#include "comm/checksum.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <memory>

#include "comm/protocolparser.h"
#include "comm/textlineparser.h"

// 自定义协议（Issue #6）：用户在表单里描述设备发来的帧长什么样，不用写代码。
// 定义存成 JSON（格式见 docs/custom-protocol.md），CustomProtocolParser 按定义把字节流切成帧，
// 交给 StreamDecoder 走和内置协议一样的流程（波形、通道、命令行）。
//
// 这一版只做"表单能表达"的常见格式：
//   帧头 / 固定长度或长度字段 / 若干数值字段（字节序、缩放、单位）/ 校验 / 帧尾
// 变长、条件字段、位域、特殊加密这些用 C++ 协议插件(#5)。
//
// 另一种格式是文本模板(format = text)：设备打印的是一行行文字，比如 "speed=1500,iq=2.31"，
// 写一个模板 "speed={Speed:rpm},iq={Iq:A}"，{名字:单位} 的地方是数，其余照原样对；
// 对上了就是一帧数据，对不上的照普通文字显示在命令行里。模板语法见 compileTemplate

// 一个数值字段的类型。名字里的数字是字节数
enum class CustomFieldType {
    UInt8,
    Int8,
    UInt16,
    Int16,
    UInt32,
    Int32,
    Float32,
    Float64,
};

enum class CustomEndianness {
    Little,  // 小端：低字节在前（x86、ARM 常见）
    Big,     // 大端：高字节在前（网络字节序、一些传感器）
};

// 一帧里的一个数值字段
struct CustomField
{
    QString name;                                      // 通道名，空的话用 CH0、CH1……
    QString unit;                                      // 单位，比如 V、A、°C
    CustomFieldType type = CustomFieldType::UInt16;    // 原始数据是什么类型
    CustomEndianness endian = CustomEndianness::Little;
    int offset = 0;                                    // 从帧头算的字节偏移；负数是倒数第几字节
    double scale = 1.0;                                // 实际值 = 原始值 × scale + bias
    double bias = 0.0;
};

// 帧长怎么算
struct CustomLength
{
    enum class Mode {
        Fixed,  // 每帧一样长
        Field,  // 长度写在帧里某个字节
    };

    Mode mode = Mode::Fixed;
    int frameLength = 0;  // Fixed：整帧字节数（含帧头、校验、帧尾）

    // Field：长度字段在帧里的位置
    int offset = 0;
    int size = 1;  // 1、2、4 字节
    CustomEndianness endian = CustomEndianness::Little;
    bool includesHeader = true;  // true：长度字段的值就是整帧长度
    int payloadStart = 0;        // false：payload 从第几字节开始（一般就是帧头长度）
    int trailerLength = 0;       // false：payload 后面还有几字节（校验 + 帧尾）
};

// 校验
struct CustomChecksum
{
    using Type = Checksum::Type;  // 算法在 comm/checksum.h，指令发送时补校验也用它

    Type type = Type::None;
    int offset = 0;           // 校验值在帧里的位置，负数从帧尾倒数
    int size = 0;             // 0 = 按类型推断；也可以明确写 1/2/4
    CustomEndianness endian = CustomEndianness::Little;
    int from = 0;             // 参与计算的字节范围 [from, to)
    int to = 0;               // to 可以是负数：从帧尾倒数
    bool complement = false;  // 算完按位取反（有些设备这么发）
};

// 静态帧(二进制)：模式、故障码这类变了才发的值单独一种帧，跟波形帧共用帧头、帧尾、长度算法、校验，
// 靠帧里某几个字节(一般是命令字 / 帧类型)认出来。字段按名字更新静态通道(跟 #VAL 一样)
struct CustomStaticFrame
{
    int matchOffset = 0;    // 认这种帧：从帧头算第几个字节开始
    QByteArray matchBytes;  // 等于这几个字节(比如 02)
    int frameLength = 0;    // 固定长度时这种帧多长；0 = 跟波形帧一样长。长度写在帧里时不用
    QList<CustomField> fields;  // 每个字段一个静态通道，名字不能空
};

// 帧是二进制字节，还是一行行文字
enum class CustomFormat {
    Binary,  // 帧头、长度、字段、校验(表单)
    Text,    // 文本模板
    Script,  // JavaScript 解析函数：2026-12-05 停用(数据路径上只跑 C++)。定义原样保留、不解析，请改用表单 / 模板或 C++ 协议插件
};

// 一份完整的自定义协议定义
struct CustomProtocolDefinition
{
    static constexpr int kVersion = 1;
    static constexpr int kMaxFrameLength = 1024 * 1024;  // 长度字段乱填时，最多认这么大

    QString name;
    CustomFormat format = CustomFormat::Binary;
    QStringList templates;  // 文本模板(format = Text 时用)：一行一个，哪个对上用哪个
    // 静态通道模板(format = Text)：对上的一行按名字更新静态通道(跟 #VAL 一样，变了才发)，
    // 比如 "$CFG,{模式},{目标转速:rpm}"。不算波形通道
    QStringList staticTemplates;
    QString script;                     // JavaScript 解析函数(format = Script 时用)
    QList<ChannelMeta> scriptChannels;  // 脚本出的每个通道(名字、单位)，values 按这个顺序 / 名字
    QByteArray header;  // 帧头字节，可以空
    QByteArray tail;    // 帧尾字节，可以空
    CustomLength length;
    QList<CustomField> fields;
    // 波形帧怎么认(可以不写)：写了的话两种都对不上的帧不要；不写就是「不是静态帧的都是波形帧」
    int matchOffset = 0;
    QByteArray matchBytes;
    QList<CustomStaticFrame> staticFrames;  // 静态帧(二进制)，可以没有
    CustomChecksum checksum;
    QString notes;  // 备注，导出 / 界面上显示
    // 说明行(#CH / #DT / #ID / #VAL)的写法，三种格式都管。默认的不写进 JSON(老文件、老版本照样读)
    DescriptorSyntax descriptors;

    // JSON ↔ 结构体。fromJson 出错时把原因写进 error（可以为空），返回已经读到的部分
    static CustomProtocolDefinition fromJson(const QJsonObject &json, QString *error = nullptr);
    QJsonObject toJson() const;

    // 检查定义合不合理（字段越界、校验范围不对……），合不合理都写进 error
    bool validate(QString *error = nullptr) const;

    // 每个字段一个通道（名字、单位）。文本模板：所有模板里的 {名字} 按第一次出现的顺序，同名的是同一个通道
    QList<ChannelMeta> channels() const;
    // 按 format 建对应的解析器：二进制是 CustomProtocolParser，文本模板是 TextTemplateParser
    std::unique_ptr<ProtocolParser> makeParser() const;

    // 把一行文本模板编译成正则表达式。语法：
    //   {名字} / {名字:单位}  一个数(整数、小数、科学计数法、0x 开头的十六进制都认)，对应一个通道
    //   {*}                   任意文字(不要的部分，比如每行开头的时间戳)
    //   {{ 和 }}              字面上的 { 和 }
    //   空格                  对应任意多个空白(包括没有)：模板写 "a = {x}"，设备发 "a=1" 也对得上
    //   其余字符              原样对(区分大小写)
    // 整行都要对上(行首、行尾的空白不算)。names：每个数按顺序是哪个通道(名字和单位)
    static bool compileTemplate(const QString &text, QRegularExpression *pattern, QList<ChannelMeta> *names,
                                QString *error = nullptr);
    qsizetype minimumFrameLength() const;  // 判断一帧至少要收到多少字节
    // 从数据开头算出整帧长度；长度字段还没收全、值不合法时返回 -1
    qsizetype frameLength(QByteArrayView data) const;
    // 开头这一帧是哪种：-1 波形帧，0、1……第几种静态帧，-2 哪种都不是(波形帧写了怎么认、又对不上)。
    // needMore：还没收到认帧用的那几个字节
    int frameKind(QByteArrayView data, bool *needMore = nullptr) const;
    // 固定长度时第 kind 种帧多长(-1 是波形帧)
    int fixedLength(int kind) const;

    static int typeSize(CustomFieldType type);              // 1/2/4/8
    static int checksumSize(CustomChecksum::Type type);     // 0/1/2/4
};

// 文本模板的解析器：按行切(跟内置的文字行一样，\n、\r\n、单独 \r 都算行尾)，
// 对上某个模板的一行变成一帧数据(这一行没有的通道是 NaN)，命令行照样显示原文；
// 对不上的照普通文字处理(#CH、#DT 也照样认)
class TextTemplateParser : public ProtocolParser
{
public:
    explicit TextTemplateParser(const CustomProtocolDefinition &definition);

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    bool producesText() const override { return true; }
    QString displayName() const override { return m_name; }

    // 一行文字按模板拆成一帧：对上了返回 true，values 是每个通道的值(没有的是 NaN)。解析测试也用它
    bool parseLine(const QString &line, QList<float> *values) const;
    // 一行文字按静态通道模板拆：对上了返回 true，names / values 是这一行里的静态通道和值
    bool parseStaticLine(const QString &line, QList<ChannelMeta> *names, QList<float> *values) const;

private:
    struct Compiled
    {
        QRegularExpression pattern;
        QList<int> channels;  // 第 i 个数是第几个通道
    };
    QString m_name;
    QList<Compiled> m_templates;
    struct CompiledStatic
    {
        QRegularExpression pattern;
        QList<ChannelMeta> names;
    };
    QList<CompiledStatic> m_staticTemplates;
    int m_channelCount = 0;
    TextLineParser m_lines;
};

// 按定义解析的解析器，给 StreamDecoder 用
class CustomProtocolParser : public ProtocolParser
{
public:
    qsizetype maxPendingBytes() const override { return CustomProtocolDefinition::kMaxFrameLength; }
    explicit CustomProtocolParser(CustomProtocolDefinition definition = {});

    void setDefinition(const CustomProtocolDefinition &definition) { m_definition = definition; }
    const CustomProtocolDefinition &definition() const { return m_definition; }

    Match probe(QByteArrayView data) const override;
    Message take(QByteArrayView data, qsizetype length) override;
    void reset() override {}  // 解析没有跨帧状态，不用清
    QString displayName() const override { return m_definition.name; }

    // 按字段取值(换算好)：字段超出这一帧时返回 false，why 里写是哪个字段
    static bool readFields(const QList<CustomField> &fields, QByteArrayView frame, QList<float> *values, QString *why);

private:
    bool tailMatches(QByteArrayView frame) const;
    // 对不上时 why 里写帧里的和算出来的各是多少
    bool checksumMatches(QByteArrayView frame, QString *why = nullptr) const;

    CustomProtocolDefinition m_definition;
};
