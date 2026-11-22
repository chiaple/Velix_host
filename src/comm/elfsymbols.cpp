#include "comm/elfsymbols.h"

#include <QCoreApplication>
#include <QFile>

#include <algorithm>

namespace ElfSymbols {
namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("ElfSymbols", text);
}

// 小端 / 大端的整数，越界返回 0(调用方先检查过范围)
quint64 get(const QByteArray &data, qint64 offset, int bytes, bool little)
{
    if (offset < 0 || offset + bytes > data.size())
        return 0;
    quint64 value = 0;
    for (int i = 0; i < bytes; ++i) {
        const quint64 byte = quint8(data.at(offset + (little ? i : bytes - 1 - i)));
        value |= byte << (8 * i);
    }
    return value;
}

} // namespace

bool parse(const QByteArray &data, QList<Symbol> *symbols, QString *error)
{
    symbols->clear();
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (data.size() < 52 || !data.startsWith("\x7f" "ELF"))
        return fail(tr("不是 ELF 文件(要编译出来的 .elf / .axf，不是 .hex / .bin)"));
    const bool is64 = quint8(data.at(4)) == 2;
    const bool little = quint8(data.at(5)) != 2;
    // 节头表(section header table)在哪、每项多大、有几项
    const qint64 sectionOffset = qint64(is64 ? get(data, 0x28, 8, little) : get(data, 0x20, 4, little));
    const int entrySize = int(get(data, is64 ? 0x3A : 0x2E, 2, little));
    const int count = int(get(data, is64 ? 0x3C : 0x30, 2, little));
    if (sectionOffset <= 0 || entrySize < (is64 ? 64 : 40) || sectionOffset + qint64(entrySize) * count > data.size())
        return fail(tr("ELF 文件坏了(节头表不完整)"));

    struct Section
    {
        quint32 type = 0;
        quint32 link = 0;
        qint64 offset = 0;
        qint64 size = 0;
        qint64 entrySize = 0;
    };
    QList<Section> sections;
    for (int i = 0; i < count; ++i) {
        const qint64 base = sectionOffset + qint64(i) * entrySize;
        Section section;
        section.type = quint32(get(data, base + 4, 4, little));
        if (is64) {
            section.offset = qint64(get(data, base + 0x18, 8, little));
            section.size = qint64(get(data, base + 0x20, 8, little));
            section.link = quint32(get(data, base + 0x28, 4, little));
            section.entrySize = qint64(get(data, base + 0x38, 8, little));
        } else {
            section.offset = qint64(get(data, base + 0x10, 4, little));
            section.size = qint64(get(data, base + 0x14, 4, little));
            section.link = quint32(get(data, base + 0x18, 4, little));
            section.entrySize = qint64(get(data, base + 0x24, 4, little));
        }
        sections.append(section);
    }

    bool foundTable = false;
    for (const Section &table : std::as_const(sections)) {
        if (table.type != 2)  // SHT_SYMTAB
            continue;
        foundTable = true;
        if (table.link >= quint32(sections.size()) || table.entrySize < (is64 ? 24 : 16)
            || table.offset + table.size > data.size())
            continue;
        const Section &strings = sections.at(int(table.link));
        if (strings.offset + strings.size > data.size())
            continue;
        for (qint64 at = table.offset; at + table.entrySize <= table.offset + table.size; at += table.entrySize) {
            const quint32 nameOffset = quint32(get(data, at, 4, little));
            int info = 0;
            quint32 sectionIndex = 0;
            Symbol symbol;
            if (is64) {
                info = quint8(data.at(at + 4));
                sectionIndex = quint32(get(data, at + 6, 2, little));
                symbol.address = get(data, at + 8, 8, little);
                symbol.size = get(data, at + 16, 8, little);
            } else {
                symbol.address = get(data, at + 4, 4, little);
                symbol.size = get(data, at + 8, 4, little);
                info = quint8(data.at(at + 12));
                sectionIndex = quint32(get(data, at + 14, 2, little));
            }
            // 只要数据对象(STT_OBJECT)、有大小、在某个节里(不是未定义的外部符号)
            if ((info & 0x0F) != 1 || symbol.size == 0 || sectionIndex == 0 || nameOffset >= strings.size)
                continue;
            const qint64 start = strings.offset + nameOffset;
            const qint64 end = data.indexOf('\0', start);
            symbol.name = QString::fromUtf8(data.mid(start, (end < 0 ? strings.offset + strings.size : end) - start));
            if (!symbol.name.isEmpty())
                symbols->append(symbol);
        }
    }
    if (!foundTable)
        return fail(tr("ELF 里没有符号表(编译时用了 strip？用编译器直接输出的 .elf / .axf)"));
    std::sort(symbols->begin(), symbols->end(), [](const Symbol &a, const Symbol &b) { return a.name < b.name; });
    // 同名的(不同文件里的 static 变量)都留着，地址不一样
    return true;
}

bool read(const QString &path, QList<Symbol> *symbols, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.size() > 512LL * 1024 * 1024) {
        if (error)
            *error = tr("文件太大了(超过 512 MB)");
        return false;
    }
    return parse(file.readAll(), symbols, error);
}

} // namespace ElfSymbols
