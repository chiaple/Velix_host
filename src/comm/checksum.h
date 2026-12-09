#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <array>
#include <functional>

// 常用校验算法：自定义协议核对收到的帧、指令发送时自动补校验、Modbus 都用这一份
namespace Checksum {

enum class Type {
    None,
    Sum8,         // 累加和，取低 8 位
    Xor8,         // 异或
    Crc8,         // 多项式 0x07，初值 0
    Crc16Modbus,  // 多项式 0xA001(反射)，初值 0xFFFF；Modbus RTU 低字节在前
    Crc16Ccitt,   // 多项式 0x1021，初值 0xFFFF(CCITT-FALSE)
    Crc32,        // 跟 zip 一样
};

int size(Type type);                                  // 0 / 1 / 2 / 4 字节
quint32 compute(Type type, QByteArrayView data);       // 算出来的值
// 值按 size 个字节写出来：bigEndian 高字节在前，否则低字节在前
QByteArray encode(quint32 value, int size, bool bigEndian);

QString name(Type type);                    // 存 JSON 用："sum8"、"crc16-modbus"……
bool fromName(QString name, Type *out);     // 认不出返回 false；空字符串是 None
QString label(Type type);                   // 界面上显示的："CRC16 (Modbus)"……

// ---- 参数化 CRC(校验工具窗、流程「校验」步骤用；#12) ----
// 跟常见的 CRC 计算器一样用 6 个参数描述一种 CRC；位宽 1~64，内部统一 64 位

struct CrcSpec
{
    int width = 16;        // 位宽 1~64
    quint64 poly = 0x8005;  // 多项式(不含最高位，正序写法)
    quint64 init = 0;      // 初值
    quint64 xorOut = 0;    // 结果异或值
    bool refIn = false;    // 输入字节按位反转
    bool refOut = false;   // 输出按位反转

    bool isValid() const { return width >= 1 && width <= 64; }
    quint64 mask() const { return width >= 64 ? ~quint64(0) : (quint64(1) << width) - 1; }
    int byteCount() const { return (width + 7) / 8; }
    bool operator==(const CrcSpec &o) const
    {
        return width == o.width && poly == o.poly && init == o.init && xorOut == o.xorOut && refIn == o.refIn
               && refOut == o.refOut;
    }
    bool operator!=(const CrcSpec &o) const { return !(*this == o); }
};

// 标准模型预设：名称 + 参数 + 对 ASCII "123456789" 的标准校验值(单元测试逐个核对)
struct CrcPreset
{
    QString name;  // "CRC-16/MODBUS"
    CrcSpec spec;
    quint64 check = 0;
};

const QList<CrcPreset> &presets();
// 按名称找预设(不分大小写，空格 / 下划线 / 连字符都认)；找不到返回 false
bool findPreset(const QString &name, CrcSpec *out);
// 参数跟哪个预设完全一样：返回名称，否则空(界面上显示「自定义」)
QString presetName(const CrcSpec &spec);

// 流式计算：可以分块 update，用来算大文件
class Crc
{
public:
    explicit Crc(const CrcSpec &spec);
    void reset();
    void update(QByteArrayView data);
    quint64 value() const;

    static quint64 compute(const CrcSpec &spec, QByteArrayView data);

private:
    CrcSpec m_spec;
    int m_shift = 0;       // 不反转输入时寄存器左对齐到 64 位，m_shift = 64 - width
    quint64 m_register = 0;
    std::array<quint64, 256> m_table{};
};

// 字节区间：从 start 起，到 end 前(不含；-1 到末尾)，再去掉末尾 excludeTail 个字节
// (固件包末尾自带校验码时用)
struct ByteRange
{
    qint64 start = 0;
    qint64 end = -1;
    qint64 excludeTail = 0;

    bool isWhole() const { return start == 0 && end < 0 && excludeTail == 0; }
    // 换算成 [begin, stop)；超出范围返回 false 并写出原因
    bool resolve(qint64 size, qint64 *begin, qint64 *stop, QString *error = nullptr) const;
    QJsonObject toJson() const;
    static ByteRange fromJson(const QJsonObject &json);
    bool operator==(const ByteRange &o) const { return start == o.start && end == o.end && excludeTail == o.excludeTail; }
    bool operator!=(const ByteRange &o) const { return !(*this == o); }
};

// 结果的写法
struct OutputFormat
{
    enum class Base { Hex, Dec, Bin };
    Base base = Base::Hex;
    bool bigEndian = true;  // 十六进制 / 二进制按字节写时高字节在前；false 低字节在前(如 Modbus)
    bool prefix = false;    // 十六进制前面加 0x
    bool uppercase = true;

    QJsonObject toJson() const;
    static OutputFormat fromJson(const QJsonObject &json);
    bool operator==(const OutputFormat &o) const
    {
        return base == o.base && bigEndian == o.bigEndian && prefix == o.prefix && uppercase == o.uppercase;
    }
    bool operator!=(const OutputFormat &o) const { return !(*this == o); }
};
// 按位宽写成文字：十六进制 / 二进制补足整字节，按字节序排；十进制就是数值
QString format(quint64 value, const CrcSpec &spec, const OutputFormat &output = {});
// 把用户填的期望值按 output 的写法读成数值(format 的反过程；十六进制可带 0x、字节间可有空格)。
// 十六进制写满整字节时按字节序读；读不出或超出位宽返回 false
bool parseValue(const QString &text, const CrcSpec &spec, const OutputFormat &output, quint64 *out);

// 输入数据怎么解析。现在只有原始字节；以后加 Intel HEX / S-Record(按地址展开，空白填 0xFF)
enum class InputFormat { Raw };

// 十六进制字节串("AA 55 0x01 02,03")转字节；有非法字符或奇数个半字节返回 false
bool parseHexBytes(const QString &text, QByteArray *out, QString *error = nullptr);

// 一组完整的校验设置：工具窗、流程步骤存 JSON 用。preset 非空时按预设名存，读的时候以预设为准
struct Settings
{
    QString preset = QStringLiteral("CRC-32");
    CrcSpec spec;  // preset 为空时用这里的参数
    ByteRange range;
    OutputFormat output;
    InputFormat input = InputFormat::Raw;

    CrcSpec effectiveSpec() const;
    QJsonObject toJson() const;
    static Settings fromJson(const QJsonObject &json);
};
QJsonObject specToJson(const CrcSpec &spec);
bool specFromJson(const QJsonObject &json, CrcSpec *out, QString *error = nullptr);

// 结果：数值和实际参与计算的字节数(拼「FLASH 大小 校验值」这类指令要用)
struct Result
{
    quint64 value = 0;
    qint64 bytes = 0;
};

// 分块读文件算 CRC，按 range 截取。会阻塞：工具窗、流程放到后台线程调用。
// progress(已算字节, 总字节) 返回 false 就取消(error 为「已取消」)
using Progress = std::function<bool(qint64 done, qint64 total)>;
bool computeFile(const QString &path, const CrcSpec &spec, const ByteRange &range, Result *result,
                 QString *error = nullptr, const Progress &progress = {});
// 内存里的数据(Hex 串、文本解析出来的)同样按 range 截取
bool computeData(QByteArrayView data, const CrcSpec &spec, const ByteRange &range, Result *result,
                 QString *error = nullptr);

}  // namespace Checksum
