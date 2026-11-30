#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QPair>
#include <QString>

#include <functional>

// 十六进制指令里填数值：${名字:类型}。滑条、旋钮、数值输入、通道发送填 ${value:…}，流程填 ${变量名:…}
//   AA 55 01 ${value:i16le*10}    值 150.3 时发 AA 55 01 DF 05(150.3 × 10 = 1503 = 0x05DF，低字节在前)
// 类型：u8 i8 u16 i16 u32 i32 f32 f64。多字节的后面写 le(低字节在前，ARM 单片机一般是这样)或 be(高字节在前，
// Modbus 这类)，不写是 le。
// 类型后面可以接换算，从左往右算：*10 乘、/10 除、+40 加、-40 减。比如温度偏移 40 发：${value:u8+40}
// 整数类型四舍五入；超出这个类型能放的范围取边界值(u8 填 300 发 FF，填 -5 发 00)
namespace HexValue {

struct Spec
{
    enum class Type { U8, I8, U16, I16, U32, I32, F32, F64 };
    Type type = Type::U8;
    bool bigEndian = false;
    QList<QPair<QChar, double>> steps;  // 换算，按写的顺序：('*', 10)、('+', 40)……
};

// "i16le*10" → Spec。写错了返回 false，error 写原因
bool parseSpec(const QString &text, Spec *spec, QString *error = nullptr);
int size(Spec::Type type);  // 占几个字节
// 换算、取整、限幅，再按字节序编成字节。值不是数字(NaN、无穷)返回空
QByteArray encode(const Spec &spec, double value);
// 反过来：从字节里解出数值，换算倒着算(写 i16le*10 时，收到 1503 解出 150.3)。bytes 不够长返回 NaN
double decode(const Spec &spec, QByteArrayView bytes);
// 解出来的数写成文字：整数不带小数点，f32 按 7 位有效数字(1.1 不会写成 1.10000002)
QString valueText(const Spec &spec, double value);

// 按名字取值。返回 false：不认识这个名字(占位符原样留着)；认识但不是数字就把 *value 设成 NaN
using Lookup = std::function<bool(const QString &name, double *value)>;

// 把十六进制内容里的 ${名字:类型} 换成字节(写成 "DF 05")。
// 不带类型的 ${名字}：十六进制里不知道占几个字节，lookup 认识这个名字就算写错。
// 写错了(类型不认识、值不是数字)返回 false，error 写原因；content 不变
bool fill(QString *content, const Lookup &lookup, QString *error = nullptr);

// 内容里有没有 ${name} 或 ${name:…}。name 为空：有没有任何占位符
bool contains(const QString &content, const QString &name = QString());

// 检查占位符的写法：都带类型、类型都认得。这时还不知道值，填值的控件挑指令时用。
// allowUntyped：流程里不带类型的 ${变量} 是按文字换的(变量里存着 "AA 55" 这种)，不算错，只查带类型的
bool check(const QString &content, QString *error = nullptr, bool allowUntyped = false);

} // namespace HexValue
