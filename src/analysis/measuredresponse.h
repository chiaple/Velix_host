#pragma once
#include <QString>
#include <QVector>
#include <vector>
#include <limits>
namespace MeasuredResponse {
struct Options {
    int segmentSize = 1024;
    double minimumHz = 0.1;
    double maximumHz = 0; // 0 表示 Nyquist
    double minimumCoherence = 0.8;
    double minimumInputDb = -40; // 相对输入频谱峰值的功率门限
};
struct Point {
    double hz = 0;
    double magnitudeDb = std::numeric_limits<double>::quiet_NaN();
    double phaseDeg = std::numeric_limits<double>::quiet_NaN();
    double coherence = 0;
    double inputDb = -std::numeric_limits<double>::infinity();
    bool accepted = false;
};
struct Result {
    QVector<Point> points;
    QString error;
    int segments = 0;
    int attemptedSegments = 0;
    int validPoints = 0;
    double binHz = 0;
};
// Welch（Hann 窗、50% 重叠）H1 = sum(Y*conj(X))/sum(|X|²)。
// 完整保留频率轴；激励不足或相干度不达标的点为 NaN，不能连接成虚假的响应。
// 任一输入 / 输出非有限的分段整段跳过，不压缩采样时间。
Result calculate(const std::vector<float> &input, const std::vector<float> &output,
                 double sampleRate, const Options &options = {});
}
