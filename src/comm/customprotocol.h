#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QString>

#include "comm/protocolparser.h"

// 自定义协议（Issue #6）：用户在表单里描述设备发来的帧长什么样，不用写代码。
// 定义存成 JSON（格式见 docs/custom-protocol.md），CustomProtocolParser 按定义把字节流切成帧，
// 交给 StreamDecoder 走和内置协议一样的流程（波形、通道、命令行）。
//
// 这一版只做"表单能表达"的常见格式：
//   帧头 / 固定长度或长度字段 / 若干数值字段（字节序、缩放、单位）/ 校验 / 帧尾
// 变长、条件字段、位域、特殊加密这些以后用 JavaScript 补（和 Issue #7 共用 QJSEngine）。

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
    enum class Type {
        None,
        Sum8,
        Xor8,
        Crc8,
        Crc16Modbus,
        Crc16Ccitt,
        Crc32,
    };

    Type type = Type::None;
    int offset = 0;           // 校验值在帧里的位置，负数从帧尾倒数
    int size = 0;             // 0 = 按类型推断；也可以明确写 1/2/4
    CustomEndianness endian = CustomEndianness::Little;
    int from = 0;             // 参与计算的字节范围 [from, to)
    int to = 0;               // to 可以是负数：从帧尾倒数
    bool complement = false;  // 算完按位取反（有些设备这么发）
};

// 一份完整的自定义协议定义
struct CustomProtocolDefinition
{
    static constexpr int kVersion = 1;
    static constexpr int kMaxFrameLength = 1024 * 1024;  // 长度字段乱填时，最多认这么大

    QString name;
    QByteArray header;  // 帧头字节，可以空
    QByteArray tail;    // 帧尾字节，可以空
    CustomLength length;
    QList<CustomField> fields;
    CustomChecksum checksum;
    QString notes;  // 备注，导出 / 界面上显示

    // JSON ↔ 结构体。fromJson 出错时把原因写进 error（可以为空），返回已经读到的部分
    static CustomProtocolDefinition fromJson(const QJsonObject &json, QString *error = nullptr);
    QJsonObject toJson() const;

    // 检查定义合不合理（字段越界、校验范围不对……），合不合理都写进 error
    bool validate(QString *error = nullptr) const;

    QList<ChannelMeta> channels() const;  // 每个字段一个通道（名字、单位）
    qsizetype minimumFrameLength() const;  // 判断一帧至少要收到多少字节
    // 从数据开头算出整帧长度；长度字段还没收全、值不合法时返回 -1
    qsizetype frameLength(QByteArrayView data) const;

    static int typeSize(CustomFieldType type);              // 1/2/4/8
    static int checksumSize(CustomChecksum::Type type);     // 0/1/2/4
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

private:
    bool tailMatches(QByteArrayView frame) const;
    bool checksumMatches(QByteArrayView frame) const;

    CustomProtocolDefinition m_definition;
};
