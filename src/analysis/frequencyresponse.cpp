#include "analysis/frequencyresponse.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

namespace FrequencyResponse {
namespace {
    constexpr double pi = 3.14159265358979323846;
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    struct Polar
    {
        double logMagnitude, phase;
        bool zero;
    };
    Polar polynomial(QList<double> coefficients, std::complex<double> x)
    {
        while (coefficients.size() > 1 && coefficients.first() == 0)
            coefficients.removeFirst();
        double scale = 0;
        for (double c : coefficients)
            scale = std::max(scale, std::abs(c));
        if (scale == 0)
            return {0, 0, true};
        const int degree = int(coefficients.size()) - 1;
        const bool reciprocal = std::abs(x) > 1;
        const auto variable = reciprocal ? 1.0 / x : x;
        if (reciprocal)
            std::reverse(coefficients.begin(), coefficients.end());
        std::complex<double> value(0, 0);
        double bound = 0;
        for (double c : coefficients) {
            value = value * variable + c / scale;
            bound = bound * std::abs(variable) + std::abs(c / scale);
        }
        const double magnitude = std::abs(value);
        if (magnitude <= bound * std::numeric_limits<double>::epsilon() * 8)
            return {0, 0, true};
        return {std::log(magnitude) + std::log(scale) + (reciprocal ? degree * std::log(std::abs(x)) : 0),
            std::arg(value) + (reciprocal ? degree * std::arg(x) : 0), false};
    }
    struct Anchor
    {
        int order = 0;
        double sign = 1;
        double logHz = 0;
    };
    Anchor lowFrequencyAnchor(QList<double> c, Domain domain, double minimumHz, double sampleRate)
    {
        Anchor result;
        result.logHz = std::log(minimumHz);
        if (std::all_of(c.begin(), c.end(), [](double value) { return value == 0; }))
            return result;
        if (domain == Domain::S) {
            while (c.size() > 1 && c.last() == 0) {
                c.removeLast();
                ++result.order;
            }
            result.sign = c.last();
            // 让非零常数项在起点占主导，之后沿频率连续跟踪相位。
            for (int i = 0; i < c.size() - 1; ++i) {
                if (c[i] == 0)
                    continue;
                const double logRadius =
                    (std::log(std::abs(c.last())) - std::log(std::abs(c[i])) - std::log(100.0 * c.size())) /
                    (c.size() - 1 - i);
                result.logHz = std::min(result.logHz, logRadius - std::log(2 * pi));
            }
        } else {
            double scale = 0;
            for (double value : c)
                scale = std::max(scale, std::abs(value));
            for (double &value : c)
                value /= scale;
            // 抽出 (1-z^-1) 因子，保留 DC 极点/零点的整圈相位信息。
            while (c.size() > 1) {
                double sum = 0, bound = 0;
                for (double value : c) {
                    sum += value;
                    bound += std::abs(value);
                }
                if (std::abs(sum) > bound * std::numeric_limits<double>::epsilon() * 16)
                    break;
                QList<double> quotient;
                double accumulated = 0;
                for (int i = 0; i < c.size() - 1; ++i) {
                    accumulated += c[i];
                    quotient.append(accumulated);
                }
                c = quotient;
                ++result.order;
            }
            result.sign = 0;
            for (double value : c)
                result.sign += value;
            result.logHz = std::min(result.logHz, std::log(sampleRate) + std::log(1e-5));
        }
        return result;
    }
    QString polynomialText(const QList<double> &coefficients, Domain domain)
    {
        QString text;
        for (int i = 0; i < coefficients.size(); ++i) {
            const double c = coefficients[i];
            if (c == 0)
                continue;
            const int power = domain == Domain::S ? int(coefficients.size()) - i - 1 : -i;
            if (!text.isEmpty())
                text += c < 0 ? " - " : " + ";
            else if (c < 0)
                text += '-';
            if (power == 0 || std::abs(c) != 1)
                text += QString::number(std::abs(c), 'g', 7);
            if (power != 0) {
                text += domain == Domain::S ? "s" : "z";
                if (power != 1)
                    text += '^' + QString::number(power);
            }
        }
        return text.isEmpty() ? QStringLiteral("0") : text;
    }
} // namespace

bool parseCoefficients(const QString &text, QList<double> *out, QString *error)
{
    QString input = text.trimmed();
    if (input.startsWith('[') && input.endsWith(']'))
        input = input.mid(1, input.size() - 2);
    const auto tokens = input.split(QRegularExpression(QStringLiteral("[\\s,;，]+")), Qt::SkipEmptyParts);
    if (tokens.isEmpty() || tokens.size() > 33) {
        *error = QCoreApplication::translate("FrequencyResponse", "请填写 1～33 个有限实数系数，用空格或逗号分隔。");
        return false;
    }
    QList<double> parsed;
    for (const auto &token : tokens) {
        bool ok = false;
        const double value = token.toDouble(&ok);
        if (!ok || !std::isfinite(value)) {
            *error = QCoreApplication::translate("FrequencyResponse", "无法识别系数：%1").arg(token);
            return false;
        }
        parsed.append(value);
    }
    *out = parsed;
    error->clear();
    return true;
}

QString validate(const Model &model)
{
    if (model.domain != Domain::S && model.domain != Domain::Z)
        return QCoreApplication::translate("FrequencyResponse", "传递函数类型必须为 s 或 z。");
    for (const auto &coefficients : {model.numerator, model.denominator}) {
        if (coefficients.isEmpty() || coefficients.size() > 33)
            return QCoreApplication::translate("FrequencyResponse", "分子、分母分别需要 1～33 个系数。");
        for (double c : coefficients)
            if (!std::isfinite(c))
                return QCoreApplication::translate("FrequencyResponse", "系数必须是有限实数。");
    }
    if (std::none_of(model.denominator.begin(), model.denominator.end(), [](double c) { return c != 0; }))
        return QCoreApplication::translate("FrequencyResponse", "分母不能全部为零。");
    if (!std::isfinite(model.minimumHz) || !std::isfinite(model.maximumHz) || model.minimumHz < 1e-9 ||
        model.maximumHz > 1e12 || model.minimumHz >= model.maximumHz)
        return QCoreApplication::translate("FrequencyResponse", "频率范围需满足 0 < 起始频率 < 终止频率（1e-9～1e12 Hz）。");
    if (model.points < 64 || model.points > 4096)
        return QCoreApplication::translate("FrequencyResponse", "频点数应为 64～4096。");
    if (model.domain == Domain::Z &&
        (!std::isfinite(model.sampleRate) || model.sampleRate <= 0 || model.maximumHz > model.sampleRate * 0.5))
        return QCoreApplication::translate("FrequencyResponse", "z 域需填写有效采样率，终止频率不能超过采样率的一半。");
    return {};
}
QString expression(const Model &model)
{
    return QStringLiteral("H(%1) = (%2) / (%3)")
        .arg(model.domain == Domain::S ? "s" : "z", polynomialText(model.numerator, model.domain),
            polynomialText(model.denominator, model.domain));
}
Point evaluate(const Model &model, double hz)
{
    if (!std::isfinite(hz) || hz <= 0 || !validate(model).isEmpty())
        return {hz, nan, nan};
    if (model.domain == Domain::Z && hz > model.sampleRate * 0.5)
        return {hz, nan, nan};
    auto numerator = model.numerator, denominator = model.denominator;
    std::complex<double> variable(0, 2 * pi * hz);
    if (model.domain == Domain::Z) {
        variable = std::polar(1.0, -2 * pi * hz / model.sampleRate);
        std::reverse(numerator.begin(), numerator.end());
        std::reverse(denominator.begin(), denominator.end());
    }
    const auto n = polynomial(numerator, variable), d = polynomial(denominator, variable);
    if (d.zero)
        return {hz, nan, nan};
    if (n.zero)
        return {hz, -std::numeric_limits<double>::infinity(), nan};
    return {hz, 20 / std::log(10.0) * (n.logMagnitude - d.logMagnitude),
        std::remainder(n.phase - d.phase, 2 * pi) * 180 / pi};
}
Result calculate(const Model &model)
{
    Result result;
    result.error = validate(model);
    if (!result.error.isEmpty())
        return result;
    const double low = std::log(model.minimumHz), span = std::log(model.maximumHz) - low;
    const int order = std::max(1, int(model.numerator.size() + model.denominator.size()) - 2);
    const auto numeratorAnchor = lowFrequencyAnchor(model.numerator, model.domain, model.minimumHz, model.sampleRate);
    const auto denominatorAnchor =
        lowFrequencyAnchor(model.denominator, model.domain, model.minimumHz, model.sampleRate);
    const double initialPhase = 90.0 * (numeratorAnchor.order - denominatorAnchor.order) +
        ((numeratorAnchor.sign < 0) != (denominatorAnchor.sign < 0) ? 180.0 : 0.0);
    bool previousValid = false, seeded = false;
    double previousRaw = 0, unwrapped = initialPhase, previousHz = model.minimumHz;
    auto unwrap = [&](const Point &point) {
        if (!std::isfinite(point.phaseDeg)) {
            previousValid = false;
            return nan;
        }
        unwrapped = previousValid
            ? unwrapped + std::remainder(point.phaseDeg - previousRaw, 360.0)
            : point.phaseDeg + 360.0 * std::round(((seeded ? unwrapped : initialPhase) - point.phaseDeg) / 360.0);
        previousRaw = point.phaseDeg;
        previousValid = true;
        seeded = true;
        return unwrapped;
    };
    const double anchorLog = std::max(-650.0, std::min(numeratorAnchor.logHz, denominatorAnchor.logHz));
    if (anchorLog < low) {
        const int steps = std::clamp(int(std::ceil((low - anchorLog) * order * 4)), 1, 16384);
        for (int i = 0; i < steps; ++i)
            unwrap(evaluate(model, std::exp(anchorLog + (low - anchorLog) * i / steps)));
    }
    result.points.reserve(model.points);
    for (int i = 0; i < model.points; ++i) {
        const double hz = i == model.points - 1 ? model.maximumHz : std::exp(low + span * i / (model.points - 1));
        if (i > 0) {
            // 内部补点展开相位，避免纯延迟、高阶模型在稀疏频点间漏掉整圈相位。
            const int steps =
                std::clamp(int(std::ceil(std::max(4.0 * order * std::log(hz / previousHz),
                               model.domain == Domain::Z ? 8.0 * order * (hz - previousHz) / model.sampleRate : 1.0))),
                    1, 256);
            for (int j = 1; j < steps; ++j)
                unwrap(evaluate(model, std::exp(std::log(previousHz) + std::log(hz / previousHz) * j / steps)));
        }
        Point point = evaluate(model, hz);
        point.phaseDeg = unwrap(point);
        result.points.append(point);
        previousHz = hz;
    }
    return result;
}
QJsonObject Model::toJson() const
{
    QJsonArray b, a;
    for (double c : numerator)
        b.append(c);
    for (double c : denominator)
        a.append(c);
    return {{"domain",
                domain == Domain::S       ? "s"
                    : domain == Domain::Z ? "z"
                                          : "invalid"},
        {"numerator", b}, {"denominator", a}, {"sampleRate", sampleRate}, {"minimumHz", minimumHz},
        {"maximumHz", maximumHz}, {"points", points}};
}
Model Model::fromJson(const QJsonObject &json)
{
    Model model;
    const QString domain = json.value("domain").toString("s");
    model.domain = domain == QLatin1String("s") ? Domain::S
        : domain == QLatin1String("z")          ? Domain::Z
                                                : Domain::Invalid;
    auto read = [&](const QString &key, QList<double> &values) {
        if (!json.contains(key))
            return;
        values.clear();
        for (const auto &entry : json.value(key).toArray())
            values.append(entry.isDouble() ? entry.toDouble() : nan);
    };
    read("numerator", model.numerator);
    read("denominator", model.denominator);
    model.sampleRate = json.value("sampleRate").toDouble(model.sampleRate);
    model.minimumHz = json.value("minimumHz").toDouble(model.minimumHz);
    model.maximumHz = json.value("maximumHz").toDouble(model.maximumHz);
    model.points = json.value("points").toInt(model.points);
    return model;
}
} // namespace FrequencyResponse
