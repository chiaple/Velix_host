#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

#include "data/functiondefinition.h"
#include "data/functiongraph.h"

class VelixProcessor;

// 一个编译好的 function：内置运算编成 FunctionGraph，C++ 插件建一个 VelixProcessor。
// 数据路径上只跑 C++(2026-12-05 定)。已停用的(以前手写的 JavaScript / 公式)编译时报错，配置原样保留。
// 在哪个线程编译就在哪个线程跑：平时在主线程；设了「function 最长延时」时在 FunctionManager 的后台线程
class FunctionScript
{
public:
    FunctionScript();
    ~FunctionScript();

    bool compile(const FunctionDefinition &definition, QString *error);
    int sampleRate() const { return m_sampleRate; }

    // 算一帧。对每个有值的输出调 write(第几个输出, 值)。
    // 跟随输入设了隔开算(everyFrames / everyMs)时，不到点的帧不算，输出沿用上一次的值
    bool run(qint64 frame, double time, double rate, const QHash<QString, int> *columns,
             const QList<float> *row, const FunctionVariables *variables,
             const std::function<void(int output, float value)> &write);

    // 编辑窗口用：只编译看看，不建通道
    static bool check(const FunctionDefinition &definition, QString *error);
    // 用到的通道名(按出现顺序，不重复)：「测试」按它列输入
    static QStringList referencedChannels(const FunctionDefinition &definition);
    // 「试一下」：用给的输入值算一次(滤波等状态跨次保留)，返回每路输出的值(没有值的是 NaN)
    bool tryOnce(qint64 frame, const QHash<QString, double> &inputs, QList<double> *outputs);

private:
    bool due(qint64 frame, double time);  // 跟随输入隔开算：这一帧要不要算

    FunctionDefinition m_definition;
    FunctionGraph m_graph;
    std::unique_ptr<VelixProcessor> m_processor;  // C++ 插件
    FunctionOperands m_inputs;                    // 插件的输入
    QList<double> m_inputValues;
    bool m_compiled = false;
    std::vector<double> m_values;  // 这一帧算出的每路输出
    QList<float> m_lastOutputs;    // 上一次算出的每路输出(隔开算时没算的帧沿用)；NaN = 还没有
    double m_lastRunTime = -1.0;   // 按时间隔开：上次算的那一帧的时间
    int m_sampleRate = 1000;
};
