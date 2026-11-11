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
        m_size = kept;
        m_head = capacity > 0 ? kept % capacity : 0;
    }

    qsizetype capacity() const { return qsizetype(m_data.size()); }
    qsizetype size() const { return m_size; }
    bool isEmpty() const { return m_size == 0; }

    void push(const T &value)
    {
        if (m_data.empty())
            return;
        m_data[size_t(m_head)] = value;
        m_head = (m_head + 1) % capacity();
        if (m_size < capacity())
            ++m_size;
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
        m_data[size_t((m_head - m_size + index + capacity()) % capacity())] = value;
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

private:
    std::vector<T> m_data;
    qsizetype m_head = 0;  // 下一个数据写到哪里
    qsizetype m_size = 0;  // 当前存了多少个
};
