#pragma once

#include <QString>

#include <algorithm>
#include <cmath>

// 波形和 3D 轨迹的测量读数共用同一套格式化，避免两边显示精度/正负号不一致。
namespace PlotValue {

// 读数用的数字：7 位有效数字(float 本身大约只有 7 位是准的)，无效值显示 —
inline QString formatValue(double value)
{
    return std::isfinite(value) ? QString::number(value, 'g', 7) : QStringLiteral("—");
}

// 两个值的差：小数位数按两个值里较大的那个定，去掉末尾 0，正数前面补 +
inline QString formatDelta(double a, double b)
{
    if (!std::isfinite(a) || !std::isfinite(b))
        return QStringLiteral("—");
    const double magnitude = std::max(std::abs(a), std::abs(b));
    const int intDigits = magnitude >= 1.0 ? int(std::floor(std::log10(magnitude))) + 1 : 1;
    const int decimals = std::clamp(7 - intDigits, 0, 6);
    QString text = QString::number(b - a, 'f', decimals);
    if (text.contains(u'.')) {
        while (text.endsWith(u'0'))
            text.chop(1);
        if (text.endsWith(u'.'))
            text.chop(1);
    }
    if (text == QStringLiteral("-0"))
        text = QStringLiteral("0");
    return (b - a > 0 && text != QStringLiteral("0") ? QStringLiteral("+") : QString()) + text;
}

} // namespace PlotValue
