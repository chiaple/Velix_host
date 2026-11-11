#pragma once

#include <QList>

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

}  // namespace Binning
