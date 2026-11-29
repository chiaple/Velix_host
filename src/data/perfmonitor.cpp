#include "data/perfmonitor.h"

#include <QHash>

#include <algorithm>

namespace PerfMonitor {

namespace {

struct Key
{
    Kind kind;
    QString name;  // 给了 source 时是空的(按 source 分)
    quintptr source = 0;
    bool operator==(const Key &other) const { return kind == other.kind && name == other.name && source == other.source; }
};

size_t qHash(const Key &key, size_t seed = 0)
{
    return ::qHash(key.name, seed) ^ size_t(key.kind) ^ ::qHash(key.source, seed);
}

QHash<quintptr, QString> &sourceNames()
{
    static QHash<quintptr, QString> names;
    return names;
}

QHash<Key, qint64> &usage()
{
    static QHash<Key, qint64> table;
    return table;
}

QList<Stall> &stalls()
{
    static QList<Stall> list;
    return list;
}

}  // namespace

void add(Kind kind, const QString &name, qint64 nsecs, const void *source)
{
    if (nsecs <= 0)
        return;
    const quintptr id = quintptr(source);
    if (id != 0)
        sourceNames()[id] = name;
    usage()[Key{kind, id != 0 ? QString() : name, id}] += nsecs;
}

QList<Usage> take()
{
    QList<Usage> result;
    for (auto it = usage().cbegin(); it != usage().cend(); ++it) {
        const quintptr id = it.key().source;
        result.append({it.key().kind, id != 0 ? sourceNames().value(id) : it.key().name, double(it.value()) / 1e6, id});
    }
    usage().clear();
    sourceNames().clear();
    std::sort(result.begin(), result.end(), [](const Usage &a, const Usage &b) { return a.ms > b.ms; });
    return result;
}

int BusyJudge::pick(const QList<Usage> &usage, double seconds)
{
    seconds = std::max(seconds, 0.001);
    // 波形图：这一秒超过的接着数，没超过的清零
    QHash<quintptr, int> streak;
    for (const Usage &item : usage) {
        if (item.kind == Kind::Waveform && item.ms / seconds >= kBusyMsPerSecond)
            streak.insert(item.source, m_streak.value(item.source) + 1);
    }
    m_streak = streak;
    for (int i = 0; i < usage.size(); ++i) {
        const Usage &item = usage.at(i);
        if (item.ms / seconds < kBusyMsPerSecond)
            break;  // 从多到少排的：后面的更少
        if (item.kind != Kind::Waveform || m_streak.value(item.source) >= kWaveformSeconds)
            return i;
    }
    return -1;
}

void reportStall(int ms, const QString &what)
{
    if (stalls().size() < 20)  // 来不及取的话不无限攒
        stalls().append({ms, what});
}

QList<Stall> takeStalls()
{
    QList<Stall> result;
    result.swap(stalls());
    return result;
}

}  // namespace PerfMonitor
