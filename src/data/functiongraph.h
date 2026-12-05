#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

#include "data/signalops.h"

// 自动化变量的一份快照(名字 → 值)：function 在后台线程算时不能直接去读主线程的流程，
// 主线程每批帧拷一份交过去(见 FunctionManager::setVariableSource)
using FunctionVariables = QHash<QString, QString>;

// function 里填的一个值：数字、通道名，或者 ${变量名}(自动化变量)。空的当 0；没有这个通道时取 0。
// 通道名是纯数字(比如 Modbus 地址 40001)时写成 [40001]
class FunctionOperands
{
public:
    // 加一个值，返回编号。channelOnly：一定是通道名(信号源选的通道)
    int add(const QString &text, bool channelOnly = false);
    void clear();
    // 每帧开头调一次：按这一帧的通道表、变量取好所有值(通道表、变量没换时不重新查名字)
    void load(const QHash<QString, int> &columns, const float *row, int rowSize, const FunctionVariables *variables);
    double value(int index) const { return m_values[size_t(index)]; }
    bool isConstant(int index) const { return m_items[size_t(index)].kind == Item::Constant; }
    QStringList channels() const;  // 用到的通道名(按出现顺序，不重复)

    // 这段文字会被当成什么：数字 → true(number 里是值)
    static bool parseNumber(const QString &text, double *number);

private:
    struct Item
    {
        enum Kind { Constant, Channel, Variable } kind = Constant;
        QString name;
        double constant = 0.0;
        int column = -1;
    };
    std::vector<Item> m_items;
    std::vector<double> m_values;
    QHash<QString, int> m_boundColumns;
    bool m_bound = false;
    FunctionVariables m_boundVariables;
    bool m_variablesBound = false;
    std::vector<double> m_variableValues;  // 跟 m_items 一样长；不是变量的不用
};

// function 的「内置运算」：信号源 → 若干处理步骤(从上到下) → 可选的条件分支 → 一路输出。
// 全部是编译好的 C++，每帧直接算，不解释字符串。图形 JSON(图形编辑器生成、保存在 FunctionDefinition::graph)：
//   source      channel | sine | square | triangle | noise | constant | time
//   channel / amplitude / frequency(Hz) / phase(弧度) / constant / sampleRate(持续生成的采样率)
//   steps       [{op, value, value2}]，op 见 operations()；value / value2 是数字、通道名或 ${变量}
//   condition   {enabled, op: > >= < <= == !=, value, true, false}
class FunctionGraph
{
public:
    // 处理步骤：键、显示名、要填几个值、两个值各是什么(界面的占位提示)、默认值
    struct Operation
    {
        QString key;
        QString title;
        int arguments = 0;
        QString hint1;
        QString hint2;
        QString default1;
        QString default2;
    };
    static const QList<Operation> &operations();
    static const Operation *operation(const QString &key);

    FunctionGraph();
    ~FunctionGraph();
    FunctionGraph(const FunctionGraph &) = delete;
    FunctionGraph &operator=(const FunctionGraph &) = delete;

    bool compile(const QJsonObject &graph, QString *error = nullptr);
    void reset();  // 滤波等状态从头开始
    double evaluate(const QHash<QString, int> &columns, const float *row, int rowSize, double time, double rate,
                    const FunctionVariables *variables);
    QStringList referencedChannels() const { return m_operands.channels(); }

    // 图形里选的信号源
    static QString source(const QJsonObject &graph) { return graph.value(QStringLiteral("source")).toString(); }

private:
    struct Step;
    FunctionOperands m_operands;
    std::vector<Step> m_steps;
    std::vector<std::unique_ptr<SignalState>> m_states;
    int m_source = 0;
    int m_sourceOperand = -1;
    double m_amplitude = 1.0;
    double m_frequency = 1.0;
    double m_phase = 0.0;
    double m_lastTime = -1.0;
    bool m_compiled = false;
};
