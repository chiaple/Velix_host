#pragma once

#include <QList>

// 阵列图(一组通道排成 行 × 列 的格子)跟参考比：每格差多少、几格超出阈值、最大偏差；
// 下面的偏差柱子格子太多放不下时，几格并成一根取最大。空值(NaN)的格子不算
namespace ArrayGrid {

struct Comparison
{
    QList<double> diffs;   // 每格 |现在 − 参考|，有一边是空值时是 NaN
    int compared = 0;      // 两边都有值的格子数
    int over = 0;          // 偏差超过阈值的格子数
    double maxDiff = 0.0;
};

Comparison compare(const QList<double> &current, const QList<double> &reference, double threshold);

// values 按顺序分成 buckets 段，每段取最大(NaN 跳过，整段都是 NaN 时是 NaN)。buckets ≥ values 个数时原样返回
QList<double> bucketMax(const QList<double> &values, int buckets);

}  // namespace ArrayGrid
