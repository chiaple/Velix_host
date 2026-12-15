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

// 有路数的模板按设备序号保存。旧模板仍按原来的布局槽号读取。
void applyOverrides(const ChannelProfiles::Profile &profile, ChannelStore *store, bool manual = false)
{
    QHash<int, QString> names, units;
    for (int i = 0; i < store->count(); ++i) {
        if (!store->channel(i).virtualChannel)
            continue;
        if (!store->alias(i).isEmpty())
            names.insert(i, store->alias(i));
        if (!store->unitOverride(i).isEmpty())
            units.insert(i, store->unitOverride(i));
    }
    const int rows = profile.channelCount ? profile.channelCount : ChannelStore::kMaxChannels;
    for (int row = 0; row < rows; ++row) {
        const int slot = ChannelProfiles::slotForRow(*store, row);
        const int key = profile.channelCount ? row : slot;
        if (profile.names.contains(key))
            names.insert(slot, profile.names.value(key));
        if (profile.units.contains(key))
            units.insert(slot, profile.units.value(key));
    }
    // 只改变名称和单位的回退范围，不改变设备实际通道数或模板保存的路数。
    const int covered = manual ? ChannelStore::kMaxChannels : (profile.independent ? profile.channelCount : 0);
    store->setAliases(names, covered);
    store->setUnits(units);
}

} // namespace

// 实际通道可能和静态、计算通道交错。未收到的设备通道将追加在末尾。
int ChannelProfiles::slotForRow(const ChannelStore &store, int row)
{
    return row < store.actualChannelCount() ? store.actualChannelIndex(row)
                                            : store.count() + row - store.actualChannelCount();
}

int ChannelProfiles::Profile::displayCount(const ChannelStore &store) const
{
    if (channelCount > 0)
        return channelCount;
    // 旧模板没有路数，按最后一个有名称或单位的设备通道推断。
    for (int row = ChannelStore::kMaxChannels - 1; row >= 0; --row) {
        const int slot = slotForRow(store, row);
        if (names.contains(slot) || units.contains(slot))
            return row + 1;
    }
    return store.actualChannelCount() ? store.actualChannelCount() : 8;
}

int ChannelProfiles::previewCount(const ChannelStore &store) const
{
    const auto *selected = profile(m_current);
    // 断开后仍按最后收到的帧宽显示数值。切换模板只改名称和单位。
    return !m_connected && !m_csvPreview && m_receivedWidth < 0 && selected
        ? selected->displayCount(store) : 0;
}

void ChannelProfiles::noteFrameWidth(int width)
{
    if (!m_connected || width <= 0 || m_csvPreview)
        return;
    width = qMin(width, ChannelStore::kMaxChannels);
    if (m_receivedWidth == width)
        return;
    m_receivedWidth = width;
    emit connectionChanged();
}

void ChannelProfiles::endConnection()
{
    m_connected = false;
    emit connectionChanged();
}

ChannelProfiles::Profile ChannelProfiles::snapshot(const ChannelStore &store, int rows)
{
    Profile result;
    result.channelCount = rows > 0 ? rows : store.actualChannelCount();
    for (int row = 0; row < result.channelCount; ++row) {
        const int slot = slotForRow(store, row);
        const auto *channel = slot < store.count() ? &store.channel(slot) : nullptr;
        const QString name = channel ? (channel->unnamed() ? QString() : channel->name) : store.alias(slot);
        const QString unit = channel ? channel->unit : store.unitOverride(slot);
        if (!name.isEmpty())
            result.names.insert(row, name);
        if (!unit.isEmpty())
            result.units.insert(row, unit);
    }
    return result;
}

ChannelProfiles::Profile ChannelProfiles::displayedChannels(const ChannelStore &store) const
{
    const int preview = previewCount(store);
    return snapshot(store, preview ? preview : m_receivedWidth);
}

void ChannelProfiles::restoreCurrent(ChannelStore *store) const
{
    if (const auto *selected = profile(m_current); selected && !m_csvPreview)
        applyOverrides(*selected, store, !m_autoFollow);
}

QJsonObject ChannelProfiles::exportTemplate(const QString &name, const Profile &profile)
{
    QJsonObject json{{"velixChannelTemplate", 1}, {"name", name}, {"names", mapToJson(profile.names)},
                     {"units", mapToJson(profile.units)}};
    if (profile.independent)
        json.insert("independent", true);
    if (profile.channelCount > 0)
        json.insert("channelCount", profile.channelCount);
    if (!profile.deviceId.trimmed().isEmpty())
        json.insert("deviceId", profile.deviceId.trimmed());
    return json;
}

bool ChannelProfiles::importTemplate(const QJsonObject &json, QString *name, Profile *profile)
{
    const auto id = json.value("name").toString().trimmed();
    if (!name || !profile || id.isEmpty() || json.value("velixChannelTemplate").toInt() != 1)
        return false;
    const int count = json.value("channelCount").toInt();
    if (json.contains("channelCount") && (count < 1 || count > ChannelStore::kMaxChannels))
        return false;
    if (json.contains("deviceId") && !json.value("deviceId").isString())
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
    *profile = {mapFromJson(json.value("names").toObject()),
                mapFromJson(json.value("units").toObject()),
                json.value("deviceId").toString().trimmed(), count, json.value("independent").toBool()};
    return true;
}

QString ChannelProfiles::resolveTemplateName(const QString &id) const
{
    const QString key = id.trimmed();
    if (key.isEmpty())
        return {};
    for (auto it = m_profiles.cbegin(); it != m_profiles.cend(); ++it) {
        if (!it->deviceId.isEmpty() && it->deviceId == key)
            return it.key();
    }
    const auto named = m_profiles.constFind(key);
    return named != m_profiles.cend() && named->deviceId.isEmpty() ? key : QString();
}

void ChannelProfiles::beginConnection(ChannelStore *store)
{
    m_receivedWidth = -1;
    m_connected = true;
    emit connectionChanged();
    m_deviceId.clear();
    store->clearDeviceMeta();
    if (m_autoFollow && !m_csvPreview)
        followDevice(store);
}

void ChannelProfiles::receiveDeviceId(const QString &id, ChannelStore *store)
{
    const auto key = id.trimmed();
    if (key.isEmpty() || key == m_deviceId || m_csvPreview)
        return;
    // 本次连接的首个 #ID 可能晚于 #CH，未匹配时保留刚刚输入的临时名称。
    const bool first = m_deviceId.isEmpty();
    m_deviceId = key;
    if (first && m_current.isEmpty() && resolveTemplateName(key).isEmpty())
        return;
    if (m_autoFollow)
        selectAutomatic(store);
}

void ChannelProfiles::selectAutomatic(ChannelStore *store)
{
    select(resolveTemplateName(m_deviceId), true, store);
}

void ChannelProfiles::selectTemplate(const QString &name, ChannelStore *store)
{
    if (m_profiles.contains(name))
        select(name, false, store);
}

void ChannelProfiles::select(const QString &name, bool automatic, ChannelStore *store)
{
    const bool modeChanged = m_autoFollow != automatic;
    m_autoFollow = automatic;
    if (name.isEmpty()) {
        if (!followDevice(store) && modeChanged)
            emit selectionChanged();
    } else if (name != m_current) {
        switchTo(name, store);
    } else if (modeChanged) {
        // 同一个模板也能在自动匹配和手动锁定之间切换，保留刚在侧栏编辑的内容。
        capture(*store);
        applyOverrides(m_profiles.value(name), store, !automatic);
        emit selectionChanged();
    }
}

ChannelProfiles::Result ChannelProfiles::switchTo(const QString &id, ChannelStore *store)
{
    Result result;
    const QString key = id.trimmed();
    if (key.isEmpty())
        return result;
    const QString matched = m_profiles.contains(key) ? key : resolveTemplateName(key);
    const QString target = matched.isEmpty() ? key : matched;
    if (target == m_current)
        return result;
    result.changed = true;
    const bool firstEver = m_profiles.isEmpty() && m_current.isEmpty();
    capture(*store);  // 上一个代号的名字先记下
    m_current = target;
    auto it = m_profiles.find(target);
    if (it != m_profiles.end()) {
        result.known = true;
        applyOverrides(*it, store, !m_autoFollow);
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
        applyOverrides({}, store);
    }
    m_profiles.insert(target, fresh);
    emit selectionChanged();
    return result;
}

bool ChannelProfiles::followDevice(ChannelStore *store)
{
    const bool hasOverrides = store && (!store->aliases().isEmpty() || !store->units().isEmpty());
    if (m_current.isEmpty() && !hasOverrides)
        return false;
    if (store)
        capture(*store);
    m_current.clear();
    if (store) {
        applyOverrides({}, store);
    }
    emit selectionChanged();
    return true;
}

void ChannelProfiles::capture(const ChannelStore &store)
{
    if (m_csvPreview || m_current.isEmpty())
        return;
    Profile &profile = m_profiles[m_current];
    profile.names.clear();
    profile.units.clear();
    const int rows = profile.channelCount ? profile.channelCount : ChannelStore::kMaxChannels;
    for (int row = 0; row < rows; ++row) {
        const int slot = slotForRow(store, row);
        const int key = profile.channelCount ? row : slot;
        if (!store.alias(slot).isEmpty())
            profile.names.insert(key, store.alias(slot));
        if (!store.unitOverride(slot).isEmpty())
            profile.units.insert(key, store.unitOverride(slot));
    }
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
        m_autoFollow = true;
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
    applyOverrides(profile, store, !m_autoFollow);
    emit selectionChanged();
}

QJsonObject ChannelProfiles::toJson() const
{
    QJsonObject profiles;
    for (auto it = m_profiles.cbegin(); it != m_profiles.cend(); ++it) {
        QJsonObject obj{{"names", mapToJson(it->names)}, {"units", mapToJson(it->units)}};
        if (it->independent)
            obj.insert("independent", true);
        if (it->channelCount > 0)
            obj.insert("channelCount", it->channelCount);
        if (!it->deviceId.trimmed().isEmpty())
            obj.insert("deviceId", it->deviceId.trimmed());
        profiles.insert(it.key(), obj);
    }
    return {{"current", m_current}, {"autoFollow", m_autoFollow}, {"profiles", profiles}};
}

void ChannelProfiles::fromJson(const QJsonObject &json)
{
    m_profiles.clear();
    const QJsonObject profiles = json.value("profiles").toObject();
    for (auto it = profiles.constBegin(); it != profiles.constEnd(); ++it) {
        const QJsonObject object = it.value().toObject();
        m_profiles.insert(it.key(), {mapFromJson(object.value("names").toObject()),
                                      mapFromJson(object.value("units").toObject()),
                                      object.value("deviceId").toString().trimmed(),
                                      qBound(0, object.value("channelCount").toInt(), ChannelStore::kMaxChannels),
                                      object.value("independent").toBool()});
    }
    m_deviceId.clear();
    m_current = json.value("current").toString().trimmed();
    m_autoFollow = m_current.isEmpty() || json.value("autoFollow").toBool(true);
    if (!m_current.isEmpty() && !m_profiles.contains(m_current))
        m_profiles.insert(m_current, {});
    emit selectionChanged();
}
