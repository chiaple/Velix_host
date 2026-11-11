#pragma once

#include <QList>
#include <QStringList>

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

// 插值细分：rows × columns 的格子每格再分成 factor × factor 小格，按双线性插值估出中间的值
// (像红外热像仪把 8×8 显示成平滑的温度场)。结果是 (rows·factor) × (columns·factor)，一行一行排。
// 空值(NaN)的格子不参与：只用周围有值的格子按权重补；落在空格子正中(只跟它有关)或周围全是空值的小格还是 NaN，
// 不编数。factor ≤ 1 原样返回
QList<double> upsample(const QList<double> &values, int rows, int columns, int factor);

// 从通道名里认出一组阵列，阵列图自动填起始通道和行列数用。认两种写法：
//   行列：T1-1、T1-2 … T6-8(前缀一样，后面「行 分隔 列」，分隔可以是 - _ . x × :)，按一行一行连着排
//   编号：T0、T1 … T63(前缀一样，编号一个接一个)：个数是平方数就排成正方形，不然排成最接近正方形的(列 ≥ 行)
// 有好几组时取格子最多的那组；至少 4 格才算。认不出 found 是 false
struct Detected
{
    bool found = false;
    int first = 0;
    int rows = 0;
    int columns = 0;
};
Detected detect(const QStringList &names);

}  // namespace ArrayGrid
