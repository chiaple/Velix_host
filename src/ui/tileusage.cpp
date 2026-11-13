#include "ui/tileusage.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSettings>
#include <algorithm>

namespace {
const QString key = QStringLiteral("workspace/tileUsage");
QJsonObject read()
{
    return QJsonDocument::fromJson(QSettings().value(key).toByteArray()).object();
}
}
QStringList TileUsage::quickTypes(const QStringList &knownTypes, int limit)
{
    if (limit <= 0) return {};
    const auto data = read();
    const auto counts = data.value("counts").toObject();
    QStringList recent;
    for (const auto &value : data.value("recent").toArray()) recent.append(value.toString());
    QStringList used;
    for (const auto &type : knownTypes)
        if (!used.contains(type) && counts.value(type).toInt() > 0) used.append(type);
    std::stable_sort(used.begin(), used.end(), [&](const QString &a, const QString &b) {
        const int ac = counts.value(a).toInt(), bc = counts.value(b).toInt();
        if (ac != bc) return ac > bc;
        const int ai = recent.indexOf(a), bi = recent.indexOf(b);
        return (ai < 0 ? recent.size() : ai) < (bi < 0 ? recent.size() : bi);
    });
    // 最近用过的两种优先，其余位置按使用次数补齐，不重复占位。
    QStringList result;
    for (const auto &type : recent) {
        if (knownTypes.contains(type) && !result.contains(type)) result.append(type);
        if (result.size() == qMin(2, limit)) break;
    }
    for (const auto &type : used) if (!result.contains(type)) result.append(type);
    const QStringList defaults = {QStringLiteral("waveform"), QStringLiteral("button"), QStringLiteral("slider"),
                                  QStringLiteral("value"), QStringLiteral("console")};
    for (const auto &type : defaults) if (knownTypes.contains(type) && !result.contains(type)) result.append(type);
    for (const auto &type : knownTypes) if (!result.contains(type)) result.append(type);
    return result.mid(0, limit);
}
void TileUsage::record(const QString &type)
{
    if (type.isEmpty()) return;
    auto data = read();
    auto counts = data.value("counts").toObject();
    counts.insert(type, qMin(999999, qMax(0, counts.value(type).toInt())) + 1);
    QJsonArray recent; recent.append(type);
    for (const auto &value : data.value("recent").toArray())
        if (value.isString() && value.toString() != type && recent.size() < 64) recent.append(value);
    data.insert("counts", counts); data.insert("recent", recent);
    QSettings().setValue(key, QJsonDocument(data).toJson(QJsonDocument::Compact));
}
