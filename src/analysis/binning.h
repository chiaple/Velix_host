#pragma once

#include <QList>
#include <array>
#include <deque>
#include <limits>
#include <vector>

#include "data/ringbuffer.h"

// 把一段数据分成几格，算每格的平均值和整段的最小 / 最大值：热力图(每格一个颜色)、柱状图(自动量程)用。
// 数据很多时(缓冲区几十万帧)按步长隔着取，最多看 maxSamples 个点：画出来是颜色和柱子的高低，不需要每个点都算
namespace Binning {

struct Result
{
    QList<float> means;  // 每格的平均值；这一格全是空值(NaN)时是 NaN
    float minimum = 0;   // 整段的最小 / 最大(只算有效值)；整段都是空值时 valid 是 false
    float maximum = 0;
    bool valid = false;
};

// samples 里第 first 帧起的 count 帧分成 bins 格(bins ≥ 1)。超出缓冲区的部分当空值
Result summarize(const RingBuffer<float> &samples, qsizetype first, qsizetype count, int bins,
                 qsizetype maxSamples = 8192);

// 波形显示降采样：每组保留首点、末点与极值，按原始时间顺序输出。
// offset 是相对 first 的采样下标；NaN 标记保留断线。firstFrame 用来固定分组边界，平移时不闪动。
struct EnvelopePoint
{
    qsizetype offset = 0;
    float value = 0;
};
std::vector<EnvelopePoint> orderedEnvelope(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                          qint64 firstFrame, double framesPerBin);
std::vector<EnvelopePoint> orderedEnvelope(const std::vector<float> &samples, qsizetype first, qsizetype count,
                                          qint64 firstFrame, double framesPerBin);

// 按绝对采样分组复用历史包络；输出与 orderedEnvelope 一致，不丢尖峰或 NaN 断线。
class EnvelopeCache
{
public:
    struct Bin
    {
        qint64 number = 0;
        qint64 firstFrame = 0;
        qsizetype count = 0;
        quint64 revision = 0;
        float low = std::numeric_limits<float>::max();
        float high = std::numeric_limits<float>::lowest();
        quint8 inlineCount = 0;
        std::array<EnvelopePoint, 4> inlinePts{};
        std::vector<EnvelopePoint> extraPts;

        bool hasFinite() const { return low <= high; }
        qsizetype pointCount() const { return extraPts.empty() ? qsizetype(inlineCount) : qsizetype(extraPts.size()); }
        const EnvelopePoint &pointAt(qsizetype i) const
        {
            return extraPts.empty() ? inlinePts[size_t(i)] : extraPts[size_t(i)];
        }
    };

    const std::deque<Bin> &updateBins(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                      qint64 firstFrame, double framesPerBin);
    std::vector<EnvelopePoint> update(const RingBuffer<float> &samples, qsizetype first, qsizetype count,
                                      qint64 firstFrame, double framesPerBin);

    const std::deque<Bin> &bins() const { return m_bins; }
    float low() const { return m_low; }
    float high() const { return m_high; }
    bool hasFinite() const { return m_low <= m_high; }
    quint64 revision() const { return m_revision; }
    quint64 recomputedSamples() const { return m_recomputed; }

private:
    std::deque<Bin> m_bins;
    const void *m_lastSamples = nullptr;
    double m_framesPerBin = 0;
    quint64 m_revision = 0;
    float m_low = std::numeric_limits<float>::max();
    float m_high = std::numeric_limits<float>::lowest();
    quint64 m_recomputed = 0;
};

}  // namespace Binning
