#include "data/frametime.h"

#include <QObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace FrameTime {

QString format(double seconds, double resolution)
{
    // 选单位：给了 resolution 就按它的 10 倍挑(刻度间隔 0.5 ms → ms，20 µs → µs)，
    // 同一条横轴上的刻度单位就都一样；没给就按数值本身的大小
    const double basis = resolution > 0.0 ? resolution * 10.0 : std::abs(seconds);
    double scale = 1.0;
    QString unit = QStringLiteral("s");
    if (basis > 0.0 && basis < 1e-3) {
        scale = 1e6;
        unit = QStringLiteral("µs");
    } else if (basis > 0.0 && basis < 1.0) {
        scale = 1e3;
        unit = QStringLiteral("ms");
    }
    const double value = seconds * scale;
    if (resolution <= 0.0)
        return QStringLiteral("%1 %2").arg(QString::number(value, 'g', 4), unit);
    // 小数位刚好能分辨 resolution：刻度间隔 0.5 ms → 1 位小数，2 ms → 不要小数
    const double step = resolution * scale;
    const int decimals = qBound(0, int(std::ceil(-std::log10(step) - 1e-9)), 6);
    // 很接近 0 的(浮点误差，比如 -0.0000001)写成 0，不写 "-0"
    const double shown = std::abs(value) < step * 1e-6 ? 0.0 : value;
    return QStringLiteral("%1 %2").arg(QString::number(shown, 'f', decimals), unit);
}

QString formatRange(double first, double last)
{
    const double basis = std::max(std::abs(first), std::abs(last));
    double scale = 1.0;
    QString unit = QStringLiteral("s");
    if (basis < 1e-3) {
        scale = 1e6;
        unit = QStringLiteral("µs");
    } else if (basis < 1.0) {
        scale = 1e3;
        unit = QStringLiteral("ms");
    }
    // 这段有多长(换成选好的单位)，大约分辨到它的百分之一：长 3.4 s → 1 位小数，长 100 ms → 不要小数。
    // 最多 3 位、最少 0 位
    const double span = std::abs(last - first) * scale;
    const int decimals = span > 0.0 ? qBound(0, int(std::ceil(-std::log10(span / 100.0))) - 1, 3) : 0;
    return QStringLiteral("%1 ~ %2 %3")
        .arg(QString::number(first * scale, 'f', decimals), QString::number(last * scale, 'f', decimals), unit);
}

bool parseWindow(const QString &text, double intervalUs, qint64 *frames)
{
    QString cleaned = text.trimmed();
    cleaned.remove(QLatin1Char(','));  // 千分位的逗号
    // 数字(可以有小数) + 可选空格 + 可选单位
    static const QRegularExpression pattern(QStringLiteral(R"(^([0-9]*\.?[0-9]+)\s*(us|µs|ms|s|点)?$)"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = pattern.match(cleaned);
    if (!match.hasMatch())
        return false;
    const double number = match.captured(1).toDouble();
    const QString unit = match.captured(2).toLower();
    double result = number;  // 没有单位、或者写了「点」：就是点数
    if (unit == QLatin1String("s") || unit == QLatin1String("ms") || unit == QLatin1String("us")
        || unit == QStringLiteral("µs")) {
        if (intervalUs <= 0.0)
            return false;  // 没设 Δt 不知道一帧多长，换算不了
        const double us = number * (unit == QLatin1String("s") ? 1e6 : unit == QLatin1String("ms") ? 1e3 : 1.0);
        result = us / intervalUs;
    }
    if (!std::isfinite(result) || result < 1.0 || result > 1e12)
        return false;
    if (frames)
        *frames = qint64(std::llround(result));
    return true;
}

QString formatInterval(double microseconds)
{
    return format(microseconds * 1e-6);
}

QList<double> windowPresets()
{
    return {0.001, 0.005, 0.01, 0.05, 0.1, 0.5, 1, 2, 5, 10, 30, 60};
}

bool mismatched(double setMicroseconds, double measuredMicroseconds)
{
    if (setMicroseconds <= 0.0 || measuredMicroseconds <= 0.0)
        return false;
    return std::abs(measuredMicroseconds - setMicroseconds) > setMicroseconds * kMismatchRatio;
}

double mismatchSeverity(double setMicroseconds, double measuredMicroseconds)
{
    if (!mismatched(setMicroseconds, measuredMicroseconds))
        return 0.0;
    const double ratio = std::abs(measuredMicroseconds - setMicroseconds) / setMicroseconds;
    return std::clamp((ratio - kMismatchRatio) / (kSevereRatio - kMismatchRatio), 0.0, 1.0);
}

} // namespace FrameTime
