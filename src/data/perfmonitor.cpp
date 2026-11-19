#include "data/perfmonitor.h"

#include <QHash>

#include <algorithm>

namespace PerfMonitor {

namespace {

struct Key
{
    Kind kind;
    QString name;
    bool operator==(const Key &other) const { return kind == other.kind && name == other.name; }
};

size_t qHash(const Key &key, size_t seed = 0)
{
    return ::qHash(key.name, seed) ^ size_t(key.kind);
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

void add(Kind kind, const QString &name, qint64 nsecs)
{
    if (nsecs > 0)
        usage()[Key{kind, name}] += nsecs;
}

QList<Usage> take()
{
    QList<Usage> result;
    for (auto it = usage().cbegin(); it != usage().cend(); ++it)
        result.append({it.key().kind, it.key().name, double(it.value()) / 1e6});
    usage().clear();
    std::sort(result.begin(), result.end(), [](const Usage &a, const Usage &b) { return a.ms > b.ms; });
    return result;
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
