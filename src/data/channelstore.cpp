#include "data/channelstore.h"

#include <cmath>
#include <limits>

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
    return m_channels.empty() ? 0 : m_channels.front().samples.size();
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
    if (!frames.isEmpty())
        emit actualInputStarting();
    for (const QList<float> &frame : frames) {
        ensureChannels(int(qMin<qsizetype>(frame.size(), kMaxChannels)));

        for (Channel &channel : m_channels)
            channel.samples.push(kNaN);
        for (int i = 0; i < actualChannelCount() && i < frame.size(); ++i) {
            auto &samples = m_channels[size_t(actualChannelIndex(i))].samples;
            samples.setAt(samples.size() - 1, frame[i]);
        }
        ++m_totalFrames;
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
    if (inserted)
        emit virtualChannelInserted(index);
    emit channelsChanged();
    return index;
}

void ChannelStore::removeVirtualChannel(int index)
{
    if (index < 0 || index >= count() || !m_channels[size_t(index)].virtualChannel)
        return;
    m_channels.erase(m_channels.begin() + index);
    for (int &actual : m_actualIndices) {
        if (actual > index)
            --actual;
    }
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
    for (Channel &channel : m_channels)
        channel.samples.clear();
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

void ChannelStore::setAliases(const QHash<int, QString> &aliases)
{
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
    channel.name = m_aliases.value(index, channel.deviceName);  // 没改过名就用设备给的
}

void ChannelStore::refreshUnit(int index)
{
    Channel &channel = m_channels[size_t(index)];
    channel.unit = m_units.value(index, channel.deviceUnit);  // 没改过就用设备/协议给的
}

void ChannelStore::reset()
{
    m_addresses.clear();  // 换了数据源：地址由新的连接方式重新给
    m_channels.clear();
    m_actualIndices.clear();
    m_totalFrames = 0;
    emit dataCleared();
    emit channelsChanged();
}

void ChannelStore::ensureActualChannels(int wanted)
{
    ensureChannels(qBound(0, wanted, kMaxChannels));
}

void ChannelStore::setAddresses(const QStringList &addresses)
{
    m_addresses = addresses;
    for (int n = 0; n < actualChannelCount(); ++n)
        m_channels[size_t(m_actualIndices[size_t(n)])].address = m_addresses.value(n, defaultAddress(n));
    emit channelsChanged();
}

int ChannelStore::findChannel(const QString &key) const
{
    if (key.isEmpty())
        return -1;
    for (int i = 0; i < count(); ++i) {
        if (m_channels[size_t(i)].name == key)
            return i;
    }
    for (int i = 0; i < count(); ++i) {
        if (m_channels[size_t(i)].address == key)
            return i;
    }
    for (int i = 0; i < count(); ++i) {
        if (m_channels[size_t(i)].deviceName == key)
            return i;
    }
    return -1;
}

float ChannelStore::latestValue(int index, qsizetype lookback) const
{
    if (index < 0 || index >= count())
        return std::numeric_limits<float>::quiet_NaN();
    const RingBuffer<float> &samples = m_channels[size_t(index)].samples;
    const qsizetype size = samples.size();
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
        for (int &actual : m_actualIndices) {
            if (actual > index)
                --actual;
        }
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
        channel.deviceName = QStringLiteral("CH%1").arg(actualChannelCount());
        channel.name = m_aliases.value(count(), channel.deviceName);
        channel.unit = m_units.value(count());
        channel.color = QColor(kPalette[count() % kPaletteSize]);
        channel.address = m_addresses.value(actualChannelCount(), defaultAddress(actualChannelCount()));
        channel.samples.setCapacity(m_capacity);
        for (qsizetype i = 0; i < backlog; ++i)
            channel.samples.push(kNaN);
        m_actualIndices.push_back(count());
        m_channels.push_back(std::move(channel));
    }
    emit channelsChanged();
}
