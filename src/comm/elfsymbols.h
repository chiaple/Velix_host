#pragma once

#include <QList>
#include <QString>

// 读单片机程序的 ELF 文件(编译出来的 .elf / .axf / .out)里的全局变量：名字、地址、多少字节。
// 「调试器变量」连接方式用它让用户从列表里选变量，不用去 map 文件里查地址。
// 只读符号表(.symtab)，不读调试信息(DWARF)：结构体成员、数组元素要自己填地址偏移
namespace ElfSymbols {

struct Symbol
{
    QString name;
    quint64 address = 0;
    quint64 size = 0;  // 字节数
};

// 文件里所有有大小的数据对象(全局变量、静态变量)，按名字排好。
// 不是 ELF、被 strip 掉了符号表时返回 false，原因写进 error
bool read(const QString &path, QList<Symbol> *symbols, QString *error);
bool parse(const QByteArray &data, QList<Symbol> *symbols, QString *error);

} // namespace ElfSymbols
