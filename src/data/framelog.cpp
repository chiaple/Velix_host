#include "data/framelog.h"

void FrameLog::add(Record record)
{
    if (!isActive())
        return;
    record.sequence = m_next++;
    if (record.raw.size() > kMaxRawBytes)
        record.raw.truncate(kMaxRawBytes);
    m_records.push_back(std::move(record));
    while (m_records.size() > size_t(kCapacity))
        m_records.pop_front();
}

QList<FrameLog::Record> FrameLog::since(qint64 sequence) const
{
    QList<Record> result;
    for (const Record &record : m_records) {
        if (record.sequence > sequence)
            result.append(record);
    }
    return result;
}
