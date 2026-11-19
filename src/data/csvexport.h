#pragma once

#include <QList>
#include <QString>

class ChannelStore;
class QIODevice;

// 把通道数据导出成 CSV(逗号分隔的表格，Excel、MATLAB、Python 都能直接读)。
// 第一列是帧号(跟波形横轴、游标读数的编号一样)，后面每个通道一列，表头写「名字 (单位)」。
// 这一帧没有值的通道(NaN)留空格，Excel 里就是空单元格。
//
// namespace：给一组函数套个名字(CsvExport::write)，跟 C 里给函数加前缀 csv_write 一个意思，
// 但调用时能看出属于哪一组，也不会跟别处同名的函数冲突
namespace CsvExport {

// 一段帧号，两头都包含。first > last 表示空(缓冲区里还没数据)
struct Range
{
    qint64 first = 0;
    qint64 last = -1;
    bool isEmpty() const { return first > last; }
    qint64 count() const { return isEmpty() ? 0 : last - first + 1; }
};

// 缓冲区里现在存着的全部帧
Range bufferedRange(const ChannelStore &store);

// 把 range 截到缓冲区范围内(游标可能停在已经被挤出缓冲区的旧帧上)；first、last 写反了也自动调换
Range clampToBuffer(const ChannelStore &store, Range range);

// 前两列的表头：跟着界面语言写(中文「帧号」「时间 (s)」，英文「Frame」「Time (s)」)。
// 导入时中文、英文、当前语言的写法都认，不管文件是在哪种语言下导出的
QString frameHeader();
QString timeHeader();
bool isFrameHeader(const QString &cell);
bool isTimeHeader(const QString &cell);

// CSV 的一个单元格：含逗号、引号、换行时用双引号括起来，里面的引号写两遍(CSV 的规矩)
QString escape(const QString &cell);

// 写表头和 range 里每一帧。channels 是 ChannelStore 里的下标，按这个顺序成列。
// 文件开头写 UTF-8 的 BOM(EF BB BF 三个字节)：Windows 上的 Excel 靠它认出 UTF-8，不然中文通道名是乱码。
// 写失败返回 false，error 里是原因。
// frameIntervalUs > 0(工作台设了 Δt)：帧号后面多一列「时间 (s)」，第 n 帧 = n × Δt
bool write(const ChannelStore &store, const QList<int> &channels, Range range, QIODevice *out,
           QString *error = nullptr, double frameIntervalUs = 0.0);

}  // namespace CsvExport
