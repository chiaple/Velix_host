#pragma once
#include <QString>
#include <QVector>
#include <QSet>
#include <vector>
namespace HarmonicDecomposition {
struct Component {
    int order = 0;
    double hz = 0, cosine = 0, sine = 0;
    double amplitude() const;
    double phaseDeg() const; // A*cos(2πft+φ)，相位参考分析窗口的首个样本。
    double value(double seconds) const;
};
struct Result {
    QString error;
    double sampleRate = 0, fundamentalHz = 0;
    QVector<Component> components; // 首项为直流，cosine 为带符号的直流值。
    QVector<double> original;
    QVector<double> reconstruct(const QSet<int> &orders) const;
    double rmsError(const QSet<int> &orders) const;
};
// 自动模式按 FFT 最高峰估计基频，可手动指定；用未加窗样本拟合，允许缺失样本。
Result analyze(const std::vector<float> &samples, double rate, double fundamentalHz = 0, int maximumOrder = 9);
}
