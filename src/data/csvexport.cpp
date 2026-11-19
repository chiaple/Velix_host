#include "data/csvexport.h"

#include <QCoreApplication>
#include <QIODevice>

#include <cmath>

#include "data/channelstore.h"

namespace CsvExport {

Range bufferedRange(const ChannelStore &store)
{
    // 缓冲区里是最近的 bufferedFrames 帧，最后一帧的编号是 totalFrames - 1
    const qint64 total = store.totalFrames();
    return {total - store.bufferedFrames(), total - 1};
}

Range clampToBuffer(const ChannelStore &store, Range range)
{
    if (range.first > range.last)
        std::swap(range.first, range.last);
    const Range buffered = bufferedRange(store);
    range.first = qMax(range.first, buffered.first);
    range.last = qMin(range.last, buffered.last);
    return range;  // 跟缓冲区没有交集时 first > last，就是空的
}

QString frameHeader()
{
    return QCoreApplication::translate("CsvExport", "帧号");
}

QString timeHeader()
{
    return QCoreApplication::translate("CsvExport", "时间 (s)");
}

namespace {
bool matchesAny(const QString &cell, const QStringList &names)
{
    const QString text = cell.trimmed();
    for (const QString &name : names) {
        if (text.compare(name, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}
}  // namespace

bool isFrameHeader(const QString &cell)
{
    return matchesAny(cell, {QStringLiteral("帧号"), QStringLiteral("Frame"), frameHeader()});
}

bool isTimeHeader(const QString &cell)
{
    return matchesAny(cell, {QStringLiteral("时间 (s)"), QStringLiteral("Time (s)"), timeHeader()});
}

QString escape(const QString &cell)
{
    if (!cell.contains(QLatin1Char(',')) && !cell.contains(QLatin1Char('"')) && !cell.contains(QLatin1Char('\n'))
        && !cell.contains(QLatin1Char('\r')))
        return cell;
    QString quoted = cell;
    quoted.replace(QLatin1String("\""), QLatin1String("\"\""));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

bool write(const ChannelStore &store, const QList<int> &channels, Range range, QIODevice *out, QString *error,
           double frameIntervalUs)
{
    // 先在内存里攒一批再写，比每个数字调一次 write 快得多(跟单片机攒满一个 DMA 缓冲再发一个道理)
    QByteArray buffer;
    buffer.reserve(1 << 20);
    auto flush = [&]() {
        if (out->write(buffer) != buffer.size()) {
            if (error)
                *error = out->errorString();
            return false;
        }
        buffer.clear();
        return true;
    };

    buffer.append("\xEF\xBB\xBF");  // UTF-8 BOM
    const bool withTime = frameIntervalUs > 0.0;
    QStringList header{escape(frameHeader())};
    if (withTime)
        header.append(escape(timeHeader()));
    for (int index : channels) {
        const ChannelStore::Channel &channel = store.channel(index);
        header.append(escape(channel.unit.isEmpty() ? channel.name
                                                    : QStringLiteral("%1 (%2)").arg(channel.name, channel.unit)));
    }
    buffer.append(header.join(QLatin1Char(',')).toUtf8());
    buffer.append("\r\n");  // CSV 标准(RFC 4180)用 \r\n 换行，Excel 和其他软件都认

    for (qint64 frame = range.first; frame <= range.last; ++frame) {
        buffer.append(QByteArray::number(frame));
        if (withTime) {
            buffer.append(',');
            // 秒，12 位有效数字：跑了几个小时、Δt 是微秒级也分得清
            buffer.append(QByteArray::number(double(frame) * frameIntervalUs * 1e-6, 'g', 12));
        }
        for (int index : channels) {
            buffer.append(',');
            const float value = store.valueAt(index, frame);
            // float 有效数字约 7 位，'g' 格式自动在普通写法和科学计数法之间选短的
            if (!std::isnan(value))
                buffer.append(QByteArray::number(double(value), 'g', 7));
        }
        buffer.append("\r\n");
        if (buffer.size() >= (1 << 20) && !flush())
            return false;
    }
    return flush();
}

}  // namespace CsvExport
