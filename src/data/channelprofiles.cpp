#include "data/channelprofiles.h"

#include "data/channelstore.h"

namespace {

QJsonObject mapToJson(const QHash<int, QString> &map)
{
    QJsonObject json;
    for (auto it = map.cbegin(); it != map.cend(); ++it)
        json.insert(QString::number(it.key()), it.value());
    return json;
}

QHash<int, QString> mapFromJson(const QJsonObject &json)
{
    QHash<int, QString> map;
    for (auto it = json.constBegin(); it != json.constEnd(); ++it) {
        bool ok = false;
        const int index = it.key().toInt(&ok);
        if (ok && index >= 0 && !it.value().toString().isEmpty())
            map.insert(index, it.value().toString());
    }
    return map;
}

} // namespace

ChannelProfiles::Profile ChannelProfiles::snapshot(const ChannelStore &store)
{
    Profile result{store.aliases(), store.units()};
    for (int i = 0; i < store.count(); ++i) {
        const auto &channel = store.channel(i);
        if (!channel.name.isEmpty() && channel.name != QStringLiteral("CH%1").arg(i))
            result.names.insert(i, channel.name);
        if (!channel.unit.isEmpty())
            result.units.insert(i, channel.unit);
    }
    return result;
}

QJsonObject ChannelProfiles::exportTemplate(const QString &name, const Profile &profile)
{
    return {{"velixChannelTemplate", 1}, {"name", name}, {"names", mapToJson(profile.names)},
            {"units", mapToJson(profile.units)}};
}

bool ChannelProfiles::importTemplate(const QJsonObject &json, QString *name, Profile *profile)
{
    const auto id = json.value("name").toString().trimmed();
    if (!name || !profile || id.isEmpty() || json.value("velixChannelTemplate").toInt() != 1)
        return false;
    for (const auto &field : {json.value("names"), json.value("units")}) {
        if (!field.isObject())
            return false;
        const auto map = field.toObject();
        for (auto it = map.begin(); it != map.end(); ++it) {
            bool ok = false;
            const int index = it.key().toInt(&ok);
            // 限制导入文件能触发的表格大小，同时为静态和计算通道留位置。
            if (!ok || index < 0 || index >= 4096 || QString::number(index) != it.key()
                || it.value().toString().trimmed().isEmpty())
                return false;
        }
    }
    *name = id;
    *profile = {mapFromJson(json.value("names").toObject()), mapFromJson(json.value("units").toObject())};
    return true;
}

ChannelProfiles::Result ChannelProfiles::switchTo(const QString &id, ChannelStore *store)
{
    Result result;
    const QString key = id.trimmed();
    if (key.isEmpty() || key == m_current)
        return result;
    result.changed = true;
    const bool firstEver = m_profiles.isEmpty() && m_current.isEmpty();
    capture(*store);  // 上一个代号的名字先记下
    m_current = key;
    auto it = m_profiles.find(key);
    if (it != m_profiles.end()) {
        result.known = true;
        store->setAliases(it->names);
        store->setUnits(it->units);
        result.names = int(it->names.size());
        emit selectionChanged();
        return result;
    }
    // 新代号：第一次用代号时接着用现在的名字(以前改的不丢)，否则从设备给的名字开始
    Profile fresh;
    if (firstEver) {
        fresh.names = store->aliases();
        fresh.units = store->units();
        result.names = int(fresh.names.size());
    } else {
        store->setAliases({});
        store->setUnits({});
    }
    m_profiles.insert(key, fresh);
    emit selectionChanged();
    return result;
}

void ChannelProfiles::capture(const ChannelStore &store)
{
    if (m_csvPreview || m_current.isEmpty())
        return;
    Profile &profile = m_profiles[m_current];
    profile.names = store.aliases();
    profile.units = store.units();
}

const ChannelProfiles::Profile *ChannelProfiles::profile(const QString &id) const
{
    auto it = m_profiles.constFind(id);
    return it == m_profiles.constEnd() ? nullptr : &it.value();
}

bool ChannelProfiles::remove(const QString &id)
{
    if (!m_profiles.remove(id))
        return false;
    if (id == m_current) {
        m_current.clear();
        emit selectionChanged();
    }
    return true;
}

void ChannelProfiles::setAll(const QMap<QString, Profile> &profiles, const QString &current, ChannelStore *store)
{
    m_profiles = profiles;
    m_current = current.trimmed();
    if (m_current.isEmpty()) {
        emit selectionChanged();
        return;
    }
    if (!m_profiles.contains(m_current))
        m_profiles.insert(m_current, {});
    const Profile &profile = m_profiles[m_current];
    store->setAliases(profile.names);
    store->setUnits(profile.units);
    emit selectionChanged();
}

QJsonObject ChannelProfiles::toJson() const
{
    QJsonObject profiles;
    for (auto it = m_profiles.cbegin(); it != m_profiles.cend(); ++it)
        profiles.insert(it.key(), QJsonObject{{"names", mapToJson(it->names)}, {"units", mapToJson(it->units)}});
    return {{"current", m_current}, {"profiles", profiles}};
}

void ChannelProfiles::fromJson(const QJsonObject &json)
{
    m_profiles.clear();
    const QJsonObject profiles = json.value("profiles").toObject();
    for (auto it = profiles.constBegin(); it != profiles.constEnd(); ++it) {
        const QJsonObject object = it.value().toObject();
        m_profiles.insert(it.key(), {mapFromJson(object.value("names").toObject()), mapFromJson(object.value("units").toObject())});
    }
    m_current = json.value("current").toString();
    if (!m_current.isEmpty() && !m_profiles.contains(m_current))
        m_profiles.insert(m_current, {});
    emit selectionChanged();
}
