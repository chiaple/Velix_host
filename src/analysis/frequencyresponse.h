#pragma once
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QVector>

namespace FrequencyResponse {
enum class Domain { S, Z, Invalid };
struct Model {
    Domain domain = Domain::S;
    QList<double> numerator{62.83185307179586};
    QList<double> denominator{1, 62.83185307179586};
    double sampleRate = 1000;
    double minimumHz = 0.1;
    double maximumHz = 1000;
    int points = 600;
    QJsonObject toJson() const;
    static Model fromJson(const QJsonObject &json);
};
struct Point { double hz, magnitudeDb, phaseDeg; };
struct Result { QVector<Point> points; QString error; };
// s 域系数按降幂；z 域按 b0+b1*z^-1+b2*z^-2…，频率统一使用 Hz。
bool parseCoefficients(const QString &text, QList<double> *out, QString *error);
QString validate(const Model &model);
QString expression(const Model &model);
Point evaluate(const Model &model, double hz); // 相位为主值；无定义的值用 NaN，零增益为 -inf。
Result calculate(const Model &model);          // 对数频点，相位连续展开。
}
