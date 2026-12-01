#pragma once

#include <QString>
#include <QStringList>

namespace Automation {

// 流程「记录到表格」步骤写的 CSV：一次追加一行。
// 文件不存在(或者是空的)时先写 UTF-8 的 BOM 和表头，Excel 直接双击打开中文不乱码；已经有内容就只追加这一行，
// 表头跟原来的对不上也照样追加(用户可能手动在表里加了列，不能动人家的文件)。
// 含逗号、引号、换行的格子按 CSV 的规矩加引号。文件夹不存在就建
namespace RecordFile {
bool append(const QString &path, const QStringList &headers, const QStringList &values, QString *error = nullptr);
QString escape(const QString &cell);
}

} // namespace Automation
