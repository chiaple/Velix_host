#include "data/channelstore.h"
#include <algorithm>
#include <QDateTime>
#include <QJsonObject>

#include <cmath>
#include <limits>

namespace {

// 通道颜色，按顺序循环使用。在深色背景上都看得清，相邻两个颜色差别明显
constexpr QRgb kPalette[] = {
    0x3b82f6, 0xf97316, 0x22c55e, 0xeab308, 0xa855f7, 0x06b6d4,
    0xef4444, 0xec4899, 0x84cc16, 0x14b8a6, 0xf59e0b, 0x8b5cf6,
};
constexpr int kPaletteSize = int(sizeof(kPalette) / sizeof(kPalette[0]));

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

} // namespace

ChannelStore::ChannelStore(qsizetype capacity, QObject *parent)
    : QObject(parent)
    , m_capacity(capacity)
{
}

qsizetype ChannelStore::bufferedFrames() const
{
    return m_channels.empty() ? qsizetype(qMin<qint64>(m_totalFrames, m_capacity)) : m_channels.front().samples.size();
}

float ChannelStore::valueAt(int index, qint64 frameNumber) const
{
    // 缓冲区里最老的一帧是第 (总帧数 - 存着的帧数) 帧，换算成缓冲区里的下标
    const qint64 offset = frameNumber - (m_totalFrames - bufferedFrames());
    if (index < 0 || index >= count() || offset < 0 || offset >= bufferedFrames())
        return kNaN;
    return channel(index).samples.at(qsizetype(offset));
}

void ChannelStore::appendFrames(const QList<QList<float>> &frames)
{
    if (frames.isEmpty())
        return;
    emit actualInputStarting();

    qsizetype maxWidth = 0;
    for (const QList<float> &frame : frames)
        maxWidth = qMax(maxWidth, frame.size());
    ensureChannels(int(qMin<qsizetype>(maxWidth, kMaxChannels)));

    const int actualCount = actualChannelCount();
    const bool hasVirtual = int(m_channels.size()) > actualCount;
    for (const QList<float> &frame : frames) {
        // 实际通道直接 push 真实值(缺路补 NaN)，不再先 push NaN 再 setAt 写两遍
        for (int i = 0; i < actualCount; ++i) {
            auto &channel = m_channels[size_t(m_actualIndices[size_t(i)])];
            const float value = i < frame.size() ? frame[i] : kNaN;
            channel.samples.push(value);
            if (std::isfinite(value))
                channel.lastDisplayValue = value;
        }
        if (hasVirtual) {
            for (Channel &channel : m_channels) {
                if (channel.virtualChannel)
                    channel.samples.push(channel.staticChannel ? channel.heldValue : kNaN);  // 静态通道：每帧补上记住的值
            }
        }
        ++m_totalFrames;
    }
}

void ChannelStore::appendFlatFrames(const float *data, int frameCount, int channels)
{
    if (!data || frameCount <= 0 || channels <= 0)
        return;
    emit actualInputStarting();
    ensureChannels(int(qMin<qsizetype>(channels, kMaxChannels)));
    const int actualCount = actualChannelCount();
    const int copyCols = qMin(actualCount, channels);
    for (int i = 0; i < copyCols; ++i) {
        auto &channel = m_channels[size_t(m_actualIndices[size_t(i)])];
        channel.samples.pushStrided(data + i, frameCount, channels);
        for (int row = frameCount - 1; row >= 0; --row) {
            const float value = data[qsizetype(row) * channels + i];
            if (std::isfinite(value)) {
                channel.lastDisplayValue = value;
                break;
            }
        }
    }
    for (int i = copyCols; i < actualCount; ++i)
        m_channels[size_t(m_actualIndices[size_t(i)])].samples.pushConstant(kNaN, frameCount);
    if (int(m_channels.size()) > actualCount) {
        for (Channel &channel : m_channels) {
            if (channel.virtualChannel)
                channel.samples.pushConstant(channel.staticChannel ? channel.heldValue : kNaN, frameCount);
        }
    }
    m_totalFrames += frameCount;
}

void ChannelStore::appendMirrorBatch(qint64 first, const QJsonArray &channels, const QList<float> &samples)
{
    const int width = int(channels.size());
    if (first < 0 || width <= 0 || width > 256 || samples.size() % width != 0)
        return;
    const qsizetype rows = samples.size() / width;
    if (first < m_totalFrames) clear(); // 桌面清空了采样缓冲区
    if (first > m_totalFrames && m_totalFrames > 0)
        appendGap(first - m_totalFrames);
    const qsizetype backlog = bufferedFrames();
    bool changed = count() != width;
    m_channels.resize(size_t(width));
    m_actualIndices.clear();
    for (int i = 0; i < width; ++i) {
        const auto meta = channels.at(i).toObject();
        auto &ch = m_channels[size_t(i)];
        const QString name = meta.value("name").toString();
        const QString unit = meta.value("unit").toString();
        const QString address = meta.value("address").toString();
        const bool isStatic = meta.value("static").toBool();
        const bool isVirtual = isStatic || meta.value("virtual").toBool();
        const QColor color(meta.value("color").toString());
        if (ch.name != name || ch.unit != unit || ch.address != address || ch.staticChannel != isStatic
            || ch.virtualChannel != isVirtual || ch.stale != meta.value("stale").toBool()
            || (color.isValid() && ch.color != color))
            changed = true;
        ch.name = ch.deviceName = name;
        ch.unit = ch.deviceUnit = unit;
        ch.address = address;
        ch.addressLabel.clear();
        ch.color = color.isValid() ? color : QColor(kPalette[i % kPaletteSize]);
        ch.staticChannel = isStatic;
        ch.virtualChannel = isVirtual;
        ch.stale = meta.value("stale").toBool();
        if (!isVirtual) m_actualIndices.push_back(i);
        if (isStatic) ch.heldValue = float(meta.value("value").toDouble(kNaN));
        if (ch.samples.capacity() != m_capacity) ch.samples.setCapacity(m_capacity);
        if (ch.samples.size() < backlog) ch.samples.pushConstant(kNaN, backlog - ch.samples.size());
        if (rows) {
            ch.samples.pushStrided(samples.constData() + i, rows, width);
            for (qsizetype row = rows; row > 0; --row) {
                const float v = samples[(row - 1) * width + i];
                if (std::isfinite(v)) { ch.lastDisplayValue = v; break; }
            }
        }
    }
    m_totalFrames = first + rows;
    if (changed) {
        invalidateNameIndex();
        emit channelsChanged();
    }
}

void ChannelStore::applyMeta(const QList<ChannelMeta> &meta)
{
    if (!meta.isEmpty())
        emit actualInputStarting();
    ensureChannels(int(qMin<qsizetype>(meta.size(), kMaxChannels)));

    for (int i = 0; i < actualChannelCount() && i < meta.size(); ++i) {
        const int index = actualChannelIndex(i);
        Channel &channel = m_channels[size_t(index)];
        if (!meta[i].name.isEmpty())
            channel.deviceName = meta[i].name;
        channel.deviceUnit = meta[i].unit;
        refreshName(index);
        refreshUnit(index);
    }
    emit channelsChanged();
}

void ChannelStore::clearDeviceMeta()
{
    bool changed = false;
    for (const int index : m_actualIndices) {
        Channel &channel = m_channels[size_t(index)];
        if (channel.deviceName == channel.address && channel.deviceUnit.isEmpty())
            continue;
        channel.deviceName = channel.address;
        channel.deviceUnit.clear();
        refreshName(index);
        refreshUnit(index);
        changed = true;
    }
    if (changed)
        emit channelsChanged();
}

void ChannelStore::endStaticSession()
{
    m_awaitingDeviceId = false;
    m_pendingStaticNames.clear();
    m_pendingStaticValues.clear();
    bool changed = false;
    for (auto &channel : m_channels) {
        if (!channel.staticChannel || channel.stale)
            continue;
        channel.stale = true;
        channel.updatedMs = channel.changedMs = 0;
        changed = true;
    }
    if (changed)
        emit channelsChanged();
}

void ChannelStore::clearStaticChannels()
{
    for (int i = count() - 1; i >= 0; --i) {
        if (channel(i).staticChannel)
            removeVirtualChannel(i);
    }
}

void ChannelStore::beginStaticSession(const QString &endpoint)
{
    endStaticSession();
    if (!m_staticEndpoint.isEmpty() && m_staticEndpoint != endpoint) {
        clearStaticChannels();
        m_staticDeviceId.clear();
    }
    m_staticEndpoint = endpoint;
    m_awaitingDeviceId = !m_staticDeviceId.isEmpty() && staticChannelCount() > 0;
}

void ChannelStore::identifyStaticDevice(const QString &id)
{
    const QString key = id.trimmed();
    if (key.isEmpty())
        return;
    // 只在重连后用第一个 #ID 判断是否换了设备。同一连接后续的 #ID 可以是波形模式切换，
    // 此时下位机只发变化的 #VAL，必须保留未变化的静态值和已有绑定。
    const bool changed = m_awaitingDeviceId && !m_staticDeviceId.isEmpty() && key != m_staticDeviceId;
    m_staticDeviceId = key;
    m_awaitingDeviceId = false;
    if (changed) {
        clearStaticChannels();
        setStaticValues(m_pendingStaticNames, m_pendingStaticValues);
    }
    m_pendingStaticNames.clear();
    m_pendingStaticValues.clear();
}

QStringList ChannelStore::setStaticValues(const QList<ChannelMeta> &names, const QList<float> &values)
{
    QStringList created;
    bool changed = false;
    for (int i = 0; i < names.size() && i < values.size(); ++i) {
        const QString name = names.at(i).name.trimmed();
        if (name.isEmpty())
            continue;
        if (m_awaitingDeviceId) {
            int pos = 0;
            while (pos < m_pendingStaticNames.size() && m_pendingStaticNames.at(pos).name != name)
                ++pos;
            if (pos < m_pendingStaticNames.size()) {
                if (!names.at(i).unit.isEmpty())
                    m_pendingStaticNames[pos].unit = names.at(i).unit;
                m_pendingStaticValues[pos] = values.at(i);
            } else if (pos < kMaxStaticChannels) {
                m_pendingStaticNames.append({name, names.at(i).unit});
                m_pendingStaticValues.append(values.at(i));
            }
        }
        int index = -1;
        for (int c = 0; c < count(); ++c) {
            if (m_channels[size_t(c)].staticChannel && m_channels[size_t(c)].deviceName == name) {
                index = c;
                break;
            }
        }
        if (index < 0) {
            if (staticChannelCount() >= kMaxStaticChannels)
                continue;  // 名字写错、一直变：最多这么多个，不刷出一大串
            // 新静态通道占用末尾槽位，尚未收到的波形通道别名随之顺延。
            auto reserveSlot = [this](QHash<int, QString> &map) {
                const auto keys = map.keys();
                QHash<int, QString> moved;
                for (int key : keys)
                    if (key >= count())
                        moved.insert(key + 1, map.take(key));
                map.insert(moved);
            };
            reserveSlot(m_aliases);
            reserveSlot(m_units);
            index = addVirtualChannel(name, names.at(i).unit, QColor(kPalette[count() % kPaletteSize]));
            m_channels[size_t(index)].staticChannel = true;
            created << name;
            changed = true;
        }
        Channel &channel = m_channels[size_t(index)];
        if (!names.at(i).unit.isEmpty() && names.at(i).unit != channel.deviceUnit) {
            channel.deviceUnit = names.at(i).unit;
            refreshUnit(index);
            changed = true;
        }
        if (channel.stale)
            changed = true;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (!(channel.heldValue == values.at(i)) || channel.stale)
            channel.changedMs = now;
        channel.updatedMs = now;
        channel.heldValue = values.at(i);
        channel.stale = false;
        // 最新那一帧也改成新值：设备暂时没发波形时，数值、控件也马上看得到
        if (channel.samples.size() > 0)
            channel.samples.setAt(channel.samples.size() - 1, values.at(i));
    }
    if (changed)
        emit channelsChanged();
    return created;
}

int ChannelStore::staticChannelCount() const
{
    return int(std::count_if(m_channels.begin(), m_channels.end(), [](const Channel &c) { return c.staticChannel; }));
}

QJsonArray ChannelStore::staticChannelsJson() const
{
    QJsonArray list;
    for (int i = 0; i < count(); ++i) {
        const Channel &channel = m_channels[size_t(i)];
        if (!channel.staticChannel)
            continue;
        QJsonObject json{{"name", channel.deviceName}, {"slot", i}};
        if (list.isEmpty()) {
            if (!m_staticEndpoint.isEmpty())
                json.insert("endpoint", m_staticEndpoint);
            if (!m_staticDeviceId.isEmpty())
                json.insert("deviceId", m_staticDeviceId);
        }
        if (!channel.deviceUnit.isEmpty())
            json.insert("unit", channel.deviceUnit);
        if (std::isfinite(channel.heldValue))
            json.insert("value", double(channel.heldValue));
        list.append(json);
    }
    return list;
}

void ChannelStore::restoreStaticChannels(const QJsonArray &channels)
{
    if (!channels.isEmpty() && !staticChannelCount()) {
        const auto first = channels.first().toObject();
        m_staticEndpoint = first.value("endpoint").toString();
        m_staticDeviceId = first.value("deviceId").toString();
    }
    // 按位置从小到大放回去：前面不够就补设备通道占位(跟 function 恢复位置一样)
    QList<QJsonObject> sorted;
    for (const QJsonValue &value : channels)
        sorted.append(value.toObject());
    std::sort(sorted.begin(), sorted.end(),
              [](const QJsonObject &a, const QJsonObject &b) { return a.value("slot").toInt() < b.value("slot").toInt(); });
    for (const QJsonObject &json : std::as_const(sorted)) {
        const QString name = json.value("name").toString().trimmed();
        if (name.isEmpty())
            continue;
        bool exists = false;
        for (const Channel &channel : m_channels)
            exists = exists || (channel.staticChannel && channel.deviceName == name);
        if (exists)
            continue;
        const int slot = qBound(0, json.value("slot").toInt(count()), kMaxChannels * 4);
        while (count() < slot && actualChannelCount() < kMaxChannels)
            ensureChannels(actualChannelCount() + 1);
        const int index = addVirtualChannel(name, json.value("unit").toString(), QColor(kPalette[qMin(slot, count()) % kPaletteSize]),
                                            qMin(slot, count()));
        Channel &channel = m_channels[size_t(index)];
        channel.staticChannel = true;
        channel.stale = true;
        channel.heldValue = json.contains("value") ? float(json.value("value").toDouble()) : kNaN;
        refreshName(index);
        refreshUnit(index);
    }
    if (!sorted.isEmpty())
        emit channelsChanged();
}

// 清空数据，保留通道的名称、单位、颜色
int ChannelStore::addVirtualChannel(const QString &name, const QString &unit, const QColor &color, int index)
{
    if (index < 0 || index > count())
        index = count();
    Channel channel;
    channel.name = name;
    channel.deviceName = name;
    channel.unit = unit;
    channel.deviceUnit = unit;
    channel.virtualChannel = true;
    channel.color = color;
    channel.samples.setCapacity(m_capacity);
    const qsizetype backlog = bufferedFrames();
    for (qsizetype i = 0; i < backlog; ++i)
        channel.samples.push(kNaN);
    const bool inserted = index < count();
    m_channels.insert(m_channels.begin() + index, std::move(channel));
    for (int &actual : m_actualIndices) {
        if (actual >= index)
            ++actual;
    }
    invalidateNameIndex();
    if (inserted)
        emit virtualChannelInserted(index);
    emit channelsChanged();
    return index;
}

void ChannelStore::removeOverridesAt(int index)
{
    // 用户改的名字 / 单位按编号记：删掉的这个不要了，后面的往前挪，不然会安到别的通道上
    auto shift = [index](QHash<int, QString> &map) {
        QHash<int, QString> moved;
        for (auto it = map.cbegin(); it != map.cend(); ++it) {
            if (it.key() != index)
                moved.insert(it.key() > index ? it.key() - 1 : it.key(), it.value());
        }
        map = moved;
    };
    shift(m_aliases);
    shift(m_units);
}

void ChannelStore::removeVirtualChannel(int index)
{
    if (index < 0 || index >= count() || !m_channels[size_t(index)].virtualChannel)
        return;
    if (channel(index).staticChannel)
        removeOverridesAt(index);
    m_channels.erase(m_channels.begin() + index);
    for (int &actual : m_actualIndices) {
        if (actual > index)
            --actual;
    }
    invalidateNameIndex();
    emit virtualChannelRemoved(index);
    emit channelsChanged();
}

void ChannelStore::updateVirtualChannel(int index, const QString &name, const QString &unit,
                                        const QColor &color)
{
    if (index < 0 || index >= count() || !m_channels[size_t(index)].virtualChannel)
        return;
    Channel &channel = m_channels[size_t(index)];
    channel.name = name.trimmed();
    channel.deviceName = channel.name;
    channel.unit = unit.trimmed();
    channel.deviceUnit = channel.unit;
    channel.color = color;
    invalidateNameIndex();
    emit channelsChanged();
}

void ChannelStore::setSampleAtFrame(int index, qint64 frameNumber, float value)
{
    if (index < 0 || index >= count() || !m_channels[size_t(index)].virtualChannel)
        return;
    const qint64 offset = frameNumber - (m_totalFrames - bufferedFrames());
    if (offset < 0 || offset >= m_channels[size_t(index)].samples.size())
        return;
    m_channels[size_t(index)].samples.setAt(qsizetype(offset), value);
}

void ChannelStore::appendVirtualFrame(const QHash<int, float> &values)
{
    for (int i = 0; i < count(); ++i) {
        Channel &channel = m_channels[size_t(i)];
        channel.samples.push(channel.virtualChannel ? values.value(i, kNaN) : kNaN);
    }
    ++m_totalFrames;
}

void ChannelStore::setCapacity(qsizetype capacity)
{
    capacity = qBound(kMinCapacity, capacity, kMaxCapacity);
    if (capacity == m_capacity)
        return;
    m_capacity = capacity;
    for (Channel &channel : m_channels)
        channel.samples.resizeKeepingNewest(capacity);
    emit channelsChanged();  // 能往回翻多远变了，波形、时间轴都要重画
    emit capacityChanged();
}

void ChannelStore::clear()
{
    for (Channel &channel : m_channels) {
        channel.samples.clear();
        channel.lastDisplayValue = kNaN;
    }
    m_gapCount = 0;
    m_sessionStart = 0;
    m_totalFrames = 0;
    emit dataCleared();
    emit channelsChanged();
}

void ChannelStore::setAlias(int index, const QString &alias)
{
    if (index < 0)
        return;
    const QString trimmed = alias.trimmed();
    if (trimmed.isEmpty())
        m_aliases.remove(index);
    else
        m_aliases.insert(index, trimmed);
    if (index < count())
        refreshName(index);
    emit channelsChanged();
}

bool ChannelStore::usesTemplate(int index) const
{
    if (!m_templateCount || index < 0 || index >= count() || channel(index).virtualChannel)
        return false;
    const auto end = m_actualIndices.begin() + qMin(m_templateCount, actualChannelCount());
    return std::find(m_actualIndices.begin(), end, index) != end;
}

void ChannelStore::setAliases(const QHash<int, QString> &aliases, int templateCount)
{
    m_templateCount = qBound(0, templateCount, kMaxChannels);
    m_aliases.clear();
    for (auto it = aliases.cbegin(); it != aliases.cend(); ++it) {
        if (it.key() >= 0 && !it.value().trimmed().isEmpty())
            m_aliases.insert(it.key(), it.value().trimmed());
    }
    for (int i = 0; i < count(); ++i)
        refreshName(i);
    emit channelsChanged();
}

void ChannelStore::setUnit(int index, const QString &unit)
{
    if (index < 0)
        return;
    const QString trimmed = unit.trimmed();
    if (trimmed.isEmpty())
        m_units.remove(index);
    else
        m_units.insert(index, trimmed);
    if (index < count())
        refreshUnit(index);
    emit channelsChanged();
}

void ChannelStore::setUnits(const QHash<int, QString> &units)
{
    m_units.clear();
    for (auto it = units.cbegin(); it != units.cend(); ++it) {
        if (it.key() >= 0 && !it.value().trimmed().isEmpty())
            m_units.insert(it.key(), it.value().trimmed());
    }
    for (int i = 0; i < count(); ++i)
        refreshUnit(i);
    emit channelsChanged();
}

void ChannelStore::refreshName(int index)
{
    Channel &channel = m_channels[size_t(index)];
    const auto &label = channel.generatedName.isEmpty() ? channel.deviceName : channel.generatedName;
    channel.name = m_aliases.value(index, usesTemplate(index) ? channel.address : label);
    invalidateNameIndex();
}

void ChannelStore::refreshUnit(int index)
{
    Channel &channel = m_channels[size_t(index)];
    channel.unit = m_units.value(index, usesTemplate(index) ? QString() : channel.deviceUnit);
}

void ChannelStore::reset()
{
    m_staticEndpoint.clear();
    m_staticDeviceId.clear();
    m_awaitingDeviceId = false;
    m_pendingStaticNames.clear();
    m_pendingStaticValues.clear();
    m_readErrors.clear();
    m_generatedNames.clear();
    m_addressLabels.clear();
    m_addresses.clear();  // 换了数据源：地址由新的连接方式重新给
    m_channels.clear();
    m_actualIndices.clear();
    m_gapCount = 0;
    m_sessionStart = 0;
    m_totalFrames = 0;
    invalidateNameIndex();
    emit dataCleared();
    emit channelsChanged();
}

void ChannelStore::ensureActualChannels(int wanted)
{
    ensureChannels(qBound(0, wanted, kMaxChannels));
}

QString ChannelStore::readError(int channel) const
{
    if (m_readErrors.isEmpty())
        return {};
    const auto it = std::find(m_actualIndices.begin(), m_actualIndices.end(), channel);
    return it == m_actualIndices.end() ? QString() : m_readErrors.value(int(it - m_actualIndices.begin()));
}

// 只推进时间网格，不触发解码、自动化或实际收包统计。
void ChannelStore::appendGap(qint64 frames)
{
    if (frames <= 0)
        return;
    for (auto &channel : m_channels)
        channel.samples.pushConstant(kNaN, qsizetype(qMin<qint64>(frames, m_capacity)));
    m_totalFrames += frames;
    m_gapCount += frames;
}

void ChannelStore::beginLiveSession(const QStringList &addresses)
{
    m_sessionStart = m_totalFrames;
    // 保持控件绑定的槽位不动，仅更换输入列到槽位的映射。优先匹配仍存在的寄存器。
    if (!m_addresses.isEmpty() && !addresses.isEmpty() && addresses != m_addresses) {
        ensureActualChannels(addresses.size());
        auto remaining = m_actualIndices;
        std::vector<int> order(remaining.size(), -1);
        for (int i = 0; i < qMin(actualChannelCount(), int(addresses.size())); ++i) {
            auto it = std::find_if(remaining.begin(), remaining.end(), [&](int slot) {
                return channel(slot).address == addresses.at(i);
            });
            if (it != remaining.end()) {
                order[i] = *it;
                remaining.erase(it);
            }
        }
        auto next = remaining.begin();
        for (int &slot : order)
            if (slot < 0)
                slot = *next++;
        m_actualIndices = std::move(order);
    } else if (addresses.isEmpty()) {
        std::sort(m_actualIndices.begin(), m_actualIndices.end());
    }
    setAddresses(addresses);
    emit liveSessionStarted();
}

void ChannelStore::setAddresses(const QStringList &addresses)
{
    m_readErrors.clear();
    m_generatedNames.clear();
    m_addressLabels.clear();
    m_addresses = addresses;
    for (int n = 0; n < actualChannelCount(); ++n) {
        const int slot = actualChannelIndex(n);
        m_channels[size_t(slot)].lastDisplayValue = kNaN;
        m_channels[size_t(slot)].generatedName.clear();
        m_channels[size_t(slot)].addressLabel.clear();
        m_channels[size_t(slot)].address = m_addresses.value(n, defaultAddress(n));
        refreshName(slot);
    }
    invalidateNameIndex();
    emit channelsChanged();
}

// 只改变显示，写入和脚本查找仍用稳定的设备地址。
void ChannelStore::setAddressLabels(const QHash<QString, QString> &labels, const QStringList &generatedNames)
{
    if (labels == m_addressLabels && generatedNames == m_generatedNames)
        return;
    m_addressLabels = labels;
    m_generatedNames = generatedNames;
    for (int n = 0; n < actualChannelCount(); ++n) {
        const int slot = actualChannelIndex(n);
        auto &channel = m_channels[size_t(slot)];
        channel.addressLabel = labels.value(channel.address);
        channel.generatedName = generatedNames.value(n);
        refreshName(slot);
    }
    emit channelsChanged();
}

int ChannelStore::findChannel(const QString &key) const
{
    if (key.isEmpty())
        return -1;
    if (!m_nameIndexValid) {
        m_nameIndex.clear();
        m_nameIndex.reserve(count() * 2);
        // 按优先级倒序 + 下标倒序写入，保证同名/冲突时与原三轮线性查找结果完全一致(name > address > deviceName，靠前者优先)
        for (int i = count() - 1; i >= 0; --i) {
            if (!m_channels[size_t(i)].deviceName.isEmpty())
                m_nameIndex.insert(m_channels[size_t(i)].deviceName, i);
        }
        for (int i = count() - 1; i >= 0; --i) {
            if (!m_channels[size_t(i)].address.isEmpty())
                m_nameIndex.insert(m_channels[size_t(i)].address, i);
        }
        for (int i = count() - 1; i >= 0; --i) {
            if (!m_channels[size_t(i)].name.isEmpty())
                m_nameIndex.insert(m_channels[size_t(i)].name, i);
        }
        m_nameIndexValid = true;
    }
    return m_nameIndex.value(key, -1);
}

float ChannelStore::displayValue(int index, qsizetype skipNewest, qsizetype lookback) const
{
    // 只对实时设备通道保持读数。历史回看和计算仍使用真实采样。
    if (skipNewest == 0 && index >= 0 && index < count()) {
        const auto &channel = m_channels[size_t(index)];
        if (!channel.virtualChannel && std::isfinite(channel.lastDisplayValue))
            return channel.lastDisplayValue;
    }
    return valueBefore(index, skipNewest, lookback);
}

float ChannelStore::valueBefore(int index, qsizetype skipNewest, qsizetype lookback) const
{
    if (index < 0 || index >= count())
        return std::numeric_limits<float>::quiet_NaN();
    if (m_channels[size_t(index)].staticChannel)  // 静态通道：记住的值(设备没发波形、缓冲区是空的也有)
        return m_channels[size_t(index)].heldValue;
    const RingBuffer<float> &samples = m_channels[size_t(index)].samples;
    if (skipNewest == 0)
        lookback = qMin<qint64>(lookback, m_totalFrames - m_sessionStart);
    const qsizetype size = samples.size() - qMax<qsizetype>(0, skipNewest);
    for (qsizetype i = size - 1; i >= 0 && i >= size - lookback; --i) {
        const float value = samples.at(i);
        if (std::isfinite(value))
            return value;
    }
    return std::numeric_limits<float>::quiet_NaN();
}

int ChannelStore::trimEmptyActualChannels(int keep, qsizetype recentFrames)
{
    int removed = 0;
    for (int number = actualChannelCount() - 1; number >= qMax(0, keep); --number) {
        const int index = m_actualIndices[size_t(number)];
        bool hasData = false;
        const qsizetype size = m_channels[size_t(index)].samples.size();
        const qsizetype from = recentFrames > 0 ? qMax<qsizetype>(0, size - recentFrames) : 0;
        m_channels[size_t(index)].samples.forEach(from, size - from, [&](float v) {
            hasData = hasData || std::isfinite(v);
        });
        if (hasData)
            continue;
        m_channels.erase(m_channels.begin() + index);
        m_actualIndices.erase(m_actualIndices.begin() + number);
        removeOverridesAt(index);
        for (int &actual : m_actualIndices) {
            if (actual > index)
                --actual;
        }
        invalidateNameIndex();
        ++removed;
        emit virtualChannelRemoved(index);
    }
    if (removed > 0)
        emit channelsChanged();
    return removed;
}

void ChannelStore::ensureChannels(int wanted)
{
    if (wanted <= actualChannelCount())
        return;

    // 新通道先补上 NaN，跟老通道的缓冲区一样长，下标才对得上
    const qsizetype backlog = bufferedFrames();
    while (actualChannelCount() < wanted) {
        Channel channel;
        channel.address = m_addresses.value(actualChannelCount(), defaultAddress(actualChannelCount()));
        channel.addressLabel = m_addressLabels.value(channel.address);
        channel.generatedName = m_generatedNames.value(actualChannelCount());
        channel.deviceName = channel.address;
        channel.unit = m_units.value(count());
        channel.color = QColor(kPalette[count() % kPaletteSize]);
        channel.name = m_aliases.value(count(), channel.deviceName);
        channel.samples.setCapacity(m_capacity);
        for (qsizetype i = 0; i < backlog; ++i)
            channel.samples.push(kNaN);
        m_actualIndices.push_back(count());
        m_channels.push_back(std::move(channel));
    }
    invalidateNameIndex();
    emit channelsChanged();
}
