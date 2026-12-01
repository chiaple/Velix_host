#include "automation/recordfile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>

namespace Automation::RecordFile {

QString escape(const QString &cell)
{
    if (!cell.contains(QLatin1Char(',')) && !cell.contains(QLatin1Char('"')) && !cell.contains(QLatin1Char('\n'))
        && !cell.contains(QLatin1Char('\r')))
        return cell;
    QString quoted = cell;
    quoted.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

bool append(const QString &path, const QStringList &headers, const QStringList &values, QString *error)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error) *error = QObject::tr("建不了文件夹 %1").arg(info.absolutePath());
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::Append | QIODevice::WriteOnly)) {
        // 最常见的是 Excel 正开着这个文件(Windows 上会锁住)
        if (error) *error = QObject::tr("写不了 %1：%2(是不是正在 Excel 里打开着？)").arg(path, file.errorString());
        return false;
    }
    auto line = [](const QStringList &cells) {
        QStringList escaped;
        for (const QString &cell : cells)
            escaped.append(escape(cell));
        return escaped.join(QLatin1Char(',')).toUtf8() + "\r\n";  // Excel 认 \r\n
    };
    QByteArray data;
    if (file.size() == 0)
        data += QByteArray("\xEF\xBB\xBF") + line(headers);
    data += line(values);
    if (file.write(data) != data.size()) {
        if (error) *error = QObject::tr("写 %1 没写完：%2").arg(path, file.errorString());
        return false;
    }
    return true;
}

} // namespace Automation::RecordFile
