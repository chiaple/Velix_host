#pragma once

#include <QtGlobal>

#include <vector>

// 环形缓冲区：容量固定，写满后新数据覆盖最老的数据，跟固件里 DMA 循环接收缓冲区是一个原理。
//
// template<typename T> 是模板：T 是类型参数，RingBuffer<float> 存 float，RingBuffer<int> 存 int，
// 一份代码对所有类型都适用，编译器会按用到的类型各生成一份
template <typename T>
class RingBuffer
{
public:
    explicit RingBuffer(qsizetype capacity = 0) { setCapacity(capacity); }

    // 改容量会清空数据
    void setCapacity(qsizetype capacity)
    {
        m_data.assign(size_t(capacity), T{});
        m_chunks.assign(size_t((capacity + kChunkSize - 1) / kChunkSize), ++m_revision);
        m_head = 0;
        m_size = 0;
    }

    // 改容量但留着数据：放不下时留最新的那些
    void resizeKeepingNewest(qsizetype capacity)
    {
        const qsizetype kept = qMin(m_size, capacity);
        std::vector<T> data(size_t(capacity), T{});
        qsizetype i = 0;
        forEach(m_size - kept, kept, [&](const T &value) { data[size_t(i++)] = value; });
        m_data = std::move(data);
        m_chunks.assign(size_t((capacity + kChunkSize - 1) / kChunkSize), ++m_revision);
        m_size = kept;
        m_head = capacity > 0 ? kept % capacity : 0;
    }

    qsizetype capacity() const { return qsizetype(m_data.size()); }
    qsizetype size() const { return m_size; }
    bool isEmpty() const { return m_size == 0; }

    // 只检查覆盖区间的块版本，供显示缓存判断采样是否改变。
    // 每块 256 个点，内存开销约 0.8%（float）；查询无需重新遍历全部采样。
    // 同一块的邻近写入可能让缓存提前失效，但实际变化绝不会被漏掉。
    // [from, from + count) 里最早一块版本号比 revision 新的(上次看过以后被改写过)：返回它相对 from 的位置(块开头，
    // 不小于 0)；都没改过返回 -1。画图时只重画改过的那段用
    qsizetype firstChangedSince(qsizetype from, qsizetype count, quint64 revision) const
    {
        if (from < 0 || from >= m_size || count <= 0 || m_data.empty()) return -1;
        count = qMin(count, m_size - from);
        const qsizetype start = (m_head - m_size + capacity()) % capacity();  // 逻辑下标 0 的物理位置
        qsizetype offset = 0;
        while (offset < count) {
            const qsizetype physical = (start + from + offset) % capacity();
            const qsizetype chunk = physical / kChunkSize;
            // 这一块在物理上剩下多少个(到块尾或者到环形缓冲区尾)
            const qsizetype inChunk = qMin(kChunkSize - physical % kChunkSize, capacity() - physical);
            if (m_chunks[size_t(chunk)] > revision)
                return qMax<qsizetype>(0, offset - physical % kChunkSize);
            offset += inChunk;
        }
        return -1;
    }

    quint64 rangeRevision(qsizetype from, qsizetype count) const
    {
        if (from < 0 || from >= m_size || count <= 0 || m_data.empty()) return 0;
        count = qMin(count, m_size - from);
        qsizetype physical = (m_head - m_size + from + capacity()) % capacity();
        quint64 result = 0;
        while (count > 0) {
            const qsizetype run = qMin(count, capacity() - physical);
            const qsizetype last = (physical + run - 1) / kChunkSize;
            for (qsizetype chunk = physical / kChunkSize; chunk <= last; ++chunk)
                result = qMax(result, m_chunks[size_t(chunk)]);
            count -= run;
            physical = 0;
        }
        return result;
    }

    void push(const T &value)
    {
        const qsizetype cap = capacity();
        if (cap <= 0)
            return;
        m_data[size_t(m_head)] = value;
        m_chunks[size_t(m_head / kChunkSize)] = ++m_revision;
        if (++m_head == cap)
            m_head = 0;
        if (m_size < cap)
            ++m_size;
    }

    void pushStrided(const T *src, qsizetype count, qsizetype stride)
    {
        const qsizetype cap = capacity();
        if (cap <= 0 || count <= 0 || !src)
            return;
        const qsizetype total = count;
        if (count > cap) {
            const qsizetype skip = count - cap;
            src += skip * stride;
            m_head = (m_head + skip) % cap;
            count = cap;
        }
        const quint64 rev = ++m_revision;
        qsizetype remaining = count;
        while (remaining > 0) {
            const qsizetype run = qMin(remaining, cap - m_head);
            T *dst = m_data.data() + m_head;
            if (stride == 1) {
                for (qsizetype i = 0; i < run; ++i)
                    dst[i] = src[i];
                src += run;
            } else {
                for (qsizetype i = 0; i < run; ++i) {
                    dst[i] = *src;
                    src += stride;
                }
            }
            const qsizetype firstChunk = m_head / kChunkSize;
            const qsizetype lastChunk = (m_head + run - 1) / kChunkSize;
            for (qsizetype c = firstChunk; c <= lastChunk; ++c)
                m_chunks[size_t(c)] = rev;
            m_head += run;
            if (m_head == cap)
                m_head = 0;
            remaining -= run;
        }
        m_size = qMin(cap, m_size + total);
    }

    void pushConstant(const T &value, qsizetype count)
    {
        const qsizetype cap = capacity();
        if (cap <= 0 || count <= 0)
            return;
        const qsizetype total = count;
        if (count > cap) {
            m_head = (m_head + (count - cap)) % cap;
            count = cap;
        }
        const quint64 rev = ++m_revision;
        qsizetype remaining = count;
        while (remaining > 0) {
            const qsizetype run = qMin(remaining, cap - m_head);
            T *dst = m_data.data() + m_head;
            for (qsizetype i = 0; i < run; ++i)
                dst[i] = value;
            const qsizetype firstChunk = m_head / kChunkSize;
            const qsizetype lastChunk = (m_head + run - 1) / kChunkSize;
            for (qsizetype c = firstChunk; c <= lastChunk; ++c)
                m_chunks[size_t(c)] = rev;
            m_head += run;
            if (m_head == cap)
                m_head = 0;
            remaining -= run;
        }
        m_size = qMin(cap, m_size + total);
    }

    void clear()
    {
        m_head = 0;
        m_size = 0;
    }

    // 第 index 个数据，0 是最老的，size() - 1 是最新的
    const T &at(qsizetype index) const
    {
        return m_data[size_t((m_head - m_size + index + capacity()) % capacity())];
    }

    const T &last() const { return at(m_size - 1); }

    // 改已经写进去的第 index 个数据(0 是最老的)。虚拟通道补算当前帧的值时用
    void setAt(qsizetype index, const T &value)
    {
        if (index < 0 || index >= m_size || m_data.empty())
            return;
        const qsizetype physical = (m_head - m_size + index + capacity()) % capacity();
        m_data[size_t(physical)] = value;
        m_chunks[size_t(physical / kChunkSize)] = ++m_revision;
    }

    // 依次对第 from 个起的 count 个数据调用 func(value)。
    // 跟循环调用 at() 结果一样，但不用每个数据都算一次取模，画波形时要遍历几十万个点，快不少
    template <typename Func>
    void forEach(qsizetype from, qsizetype count, Func func) const
    {
        if (count <= 0)
            return;
        qsizetype physical = (m_head - m_size + from + capacity()) % capacity();
        while (count > 0) {
            const qsizetype run = qMin(count, capacity() - physical);  // 到数组末尾前能连续读多少个
            for (qsizetype i = 0; i < run; ++i)
                func(m_data[size_t(physical + i)]);
            count -= run;
            physical = 0;  // 绕回数组开头
        }
    }

    // 数据的版本号按块记：每 kChunkSize 个一块，块里写了新数据整块的版本号都变(rangeRevision 看的就是这个)
    static constexpr qsizetype kChunkSize = 256;

private:
    quint64 m_revision = 0;
    std::vector<quint64> m_chunks;
    std::vector<T> m_data;
    qsizetype m_head = 0;  // 下一个数据写到哪里
    qsizetype m_size = 0;  // 当前存了多少个
};
