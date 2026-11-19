#include "data/csvimport.h"

#include <QCoreApplication>
#include <QIODevice>
#include <QRegularExpression>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "data/csvexport.h"

namespace CsvImport {
bool read(QIODevice *device, Result *result, QString *error)
{
    auto fail = [error](const QString &why) { if (error) *error = why; return false; };
    if (!device || !device->isReadable() || !result)
        return fail(QCoreApplication::translate("CsvImport", "无法读取文件"));
    if (!device->isSequential() && device->size() - device->pos() > 128 * 1024 * 1024)
        return fail(QCoreApplication::translate("CsvImport", "CSV 超过 128 MB，请分段导入"));
    const QByteArray bytes = device->readAll();
    if (bytes.size() > 128 * 1024 * 1024)
        return fail(QCoreApplication::translate("CsvImport", "CSV 超过 128 MB，请分段导入"));
    if (bytes.isEmpty()) return fail(QCoreApplication::translate("CsvImport", "文件为空"));
    QByteArray content = bytes;
    if (content.startsWith("\xEF\xBB\xBF")) content.remove(0, 3);
    const QString input = QString::fromUtf8(content);
    if (input.toUtf8() != content) return fail(QCoreApplication::translate("CsvImport", "文件不是有效的 UTF-8"));

    QList<QStringList> rows;
    QStringList row;
    QString cell;
    bool quoted = false;
    bool closedQuote = false;
    for (qsizetype i = 0; i < input.size(); ++i) {
        const QChar c = input.at(i);
        if (quoted) {
            if (c == QLatin1Char('"')) {
                if (i + 1 < input.size() && input.at(i + 1) == QLatin1Char('"')) {
                    cell += c; ++i;
                } else { quoted = false; closedQuote = true; }
            } else cell += c;
        } else if (c == QLatin1Char('"')) {
            if (!cell.isEmpty() || closedQuote) return fail(QCoreApplication::translate("CsvImport", "CSV 引号位置错误"));
            quoted = true;
        } else if (c == QLatin1Char(',')) {
            row.append(cell); cell.clear(); closedQuote = false;
        } else if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
            if (c == QLatin1Char('\r') && i + 1 < input.size() && input.at(i + 1) == QLatin1Char('\n')) ++i;
            row.append(cell); rows.append(row); row.clear(); cell.clear(); closedQuote = false;
        } else {
            if (closedQuote) return fail(QCoreApplication::translate("CsvImport", "引号后有意外字符"));
            cell += c;
        }
    }
    if (quoted) return fail(QCoreApplication::translate("CsvImport", "CSV 引号没有闭合"));
    if (!row.isEmpty() || !cell.isEmpty() || closedQuote) { row.append(cell); rows.append(row); }
    if (rows.size() < 2) return fail(QCoreApplication::translate("CsvImport", "需要表头和至少一帧数据"));

    const QStringList header = rows.takeFirst();
    const bool hasTime = header.size() > 1 && CsvExport::isTimeHeader(header.at(1));
    const int firstChannel = hasTime ? 2 : 1;
    if (!CsvExport::isFrameHeader(header.first()) || header.size() <= firstChannel
        || header.size() - firstChannel > ChannelStore::kMaxChannels)
        return fail(QCoreApplication::translate("CsvImport", "表头应为：帧号、可选的 时间 (s)、最多 64 个通道"));

    Result parsed;
    parsed.hasTime = hasTime;
    const QRegularExpression unitSuffix(QStringLiteral(R"(^(.*) \(([^()]*)\)$)"));
    for (int i = firstChannel; i < header.size(); ++i) {
        const QString label = header.at(i);
        if (label.isEmpty()) return fail(QCoreApplication::translate("CsvImport", "通道名称不能为空"));
        const auto match = unitSuffix.match(label);
        parsed.channels.append(match.hasMatch() ? ChannelMeta{match.captured(1), match.captured(2)}
                                                  : ChannelMeta{label, {}});
    }

    qint64 previousFrame = -1;
    double firstTime = 0.0;
    double interval = 0.0;
    for (int line = 0; line < rows.size(); ++line) {
        const QStringList &fields = rows.at(line);
        if (fields.size() != header.size()) return fail(QCoreApplication::translate("CsvImport", "第 %1 行列数不匹配").arg(line + 2));
        bool ok = false;
        const qint64 frame = fields.first().toLongLong(&ok);
        if (!ok || frame < 0 || (previousFrame >= 0 && frame != previousFrame + 1))
            return fail(QCoreApplication::translate("CsvImport", "第 %1 行帧号不是连续的非负整数").arg(line + 2));
        previousFrame = frame;
        if (hasTime) {
            const double time = fields.at(1).toDouble(&ok);
            if (!ok || !std::isfinite(time)) return fail(QCoreApplication::translate("CsvImport", "第 %1 行时间无效").arg(line + 2));
            if (line == 0) firstTime = time;
            else if (line == 1) {
                interval = time - firstTime;
                if (interval <= 0 || interval > 3600) return fail(QCoreApplication::translate("CsvImport", "时间间隔必须大于 0 且不超过 1 小时"));
            } else if (std::abs(time - (firstTime + line * interval)) > qMax(1e-9, interval * 1e-4))
                return fail(QCoreApplication::translate("CsvImport", "第 %1 行时间不等间隔；请先转换为等间隔数据").arg(line + 2));
        }
        QList<float> values;
        for (int i = firstChannel; i < fields.size(); ++i) {
            if (fields.at(i).isEmpty()) { values.append(std::numeric_limits<float>::quiet_NaN()); continue; }
            const double value = fields.at(i).toDouble(&ok);
            if (!ok || !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                return fail(QCoreApplication::translate("CsvImport", "第 %1 行第 %2 列不是有效数值").arg(line + 2).arg(i + 1));
            values.append(float(value));
        }
        parsed.frames.append(values);
    }
    parsed.intervalUs = interval * 1e6;
    *result = std::move(parsed);
    return true;
}
}
