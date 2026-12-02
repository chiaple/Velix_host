#include "data/csvstream.h"

#include <QStringList>

#include <cmath>

#include "data/channelstore.h"
#include "data/csvexport.h"

bool CsvStream::start(const QString &path, const ChannelStore &store, QString *error)
{
    m_file.close();
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = m_file.errorString();
        return false;
    }
    m_next = store.totalFrames();  // 只写从现在起收到的
    m_channels.clear();
    m_headerWritten = false;
    m_rows = 0;
    m_lost = 0;
    m_file.write("\xEF\xBB\xBF");  // UTF-8 BOM：Windows 上的 Excel 靠它认中文
    return true;
}

bool CsvStream::flush(const ChannelStore &store, double frameIntervalUs, QString *error, qint64 readyFrames)
{
    if (!m_file.isOpen())
        return false;
    if (store.totalFrames() < m_next)
        m_next = 0;  // 数据被清空过，帧号从头数
    const qint64 total = readyFrames >= 0 ? qBound(m_next, readyFrames, store.totalFrames()) : store.totalFrames();
    if (total == m_next)
        return true;
    if (!m_headerWritten) {
        if (store.count() == 0)
            return true;  // 还没有通道：等有了再写表头
        QStringList header{CsvExport::escape(CsvExport::frameHeader()), CsvExport::escape(CsvExport::timeHeader())};
        for (int i = 0; i < store.count(); ++i) {
            const ChannelStore::Channel &channel = store.channel(i);
            m_channels.append(i);
            header.append(CsvExport::escape(channel.unit.isEmpty()
                                                ? channel.name
                                                : QStringLiteral("%1 (%2)").arg(channel.name, channel.unit)));
        }
        m_file.write(header.join(QLatin1Char(',')).toUtf8() + "\r\n");
        m_headerWritten = true;
    }

    const qint64 oldest = store.totalFrames() - store.bufferedFrames();
    if (m_next < oldest) {  // 来不及写的已经被挤出缓冲区了
        m_lost += oldest - m_next;
        m_next = oldest;
    }
    if (m_next >= total)
        return true;
    QByteArray buffer;
    buffer.reserve(int(qMin<qint64>(total - m_next, 100000) * (16 + 12 * m_channels.size())));
    for (qint64 frame = m_next; frame < total; ++frame) {
        buffer.append(QByteArray::number(frame));
        buffer.append(',');
        if (frameIntervalUs > 0.0)
            buffer.append(QByteArray::number(double(frame) * frameIntervalUs * 1e-6, 'g', 12));
        for (int index : std::as_const(m_channels)) {
            buffer.append(',');
            const float value = index < store.count() ? store.valueAt(index, frame) : NAN;
            if (!std::isnan(value))
                buffer.append(QByteArray::number(double(value), 'g', 7));
        }
        buffer.append("\r\n");
        ++m_rows;
    }
    m_next = total;
    if (m_file.write(buffer) != buffer.size()) {
        if (error)
            *error = m_file.errorString();
        m_file.close();
        return false;
    }
    m_file.flush();  // 程序崩了、断电了，写过的也在盘上
    return true;
}

void CsvStream::stop(const ChannelStore &store, double frameIntervalUs)
{
    flush(store, frameIntervalUs);
    m_file.close();
}
