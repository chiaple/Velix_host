#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

#include "data/formulajit.h"

class VelixProcessor;

// 自动化变量的一份快照(名字 → 值)：function 在后台线程算时不能直接去读主线程的流程，
// 主线程每批帧拷一份交过去(见 FunctionManager::setVariableSource)
using FunctionVariables = QHash<QString, QString>;

// function 的公式(2026-12-05 起替代 JavaScript，数据路径上只跑 C++)。
// 编译成字节码，再由 JIT(data/formulajit.h)翻译成本机机器码，每帧直接执行，不分配内存、不查字符串；
// 这台机器用不了 JIT 时在一个 double 栈上解释字节码，结果一样。
//
// 写法(每行一条，# 后面是注释；括号里、运算符后面可以换行；也可以用 ; 隔开)：
//   Ialpha = Ia                         给输出赋值(名字是输出的键)
//   Ibeta  = (Ia + 2 * Ib) / sqrt(3)
//   p = [母线 电压] * [母线 电流]        不是输出的名字是中间量，后面的行能用
//   Ia * 2                              只有一路输出时可以只写一个公式
//   x, v = plugin("kalman2", '{"q": 0.01}', pos)   信号处理插件，多路结果依次赋给左边
// 名字先找前面赋过值的中间量 / 输出，再找常量(pi、e、t、frame、rate)，都不是就是通道名；
// 通道名里有空格、符号的写成 [名字]。没有这个通道时取 0。
// 运算：+ - * / % ^(乘方) 比较 < <= > >= == != 逻辑 && || ! 以及 条件 ? 值1 : 值2
// 函数见 FormulaProgram::functionHelp()。滤波、窗口类函数每个写的位置各有一份状态，跨帧保留；
// 窗口点数必须写成数字(编译时分配缓冲)
class FormulaProgram
{
public:
    FormulaProgram();
    ~FormulaProgram();
    FormulaProgram(const FormulaProgram &) = delete;
    FormulaProgram &operator=(const FormulaProgram &) = delete;

    // 编译。outputKeys：输出的键，按顺序。失败返回 false，error 写「第 N 行：原因」，line 是出错的行
    bool compile(const QString &source, const QStringList &outputKeys, QString *error = nullptr, int *line = nullptr);

    // 算一帧。columns：通道名 → row 里第几个(变了会自动重新查，没变时不查)；
    // time：这一帧的时间(秒)；rate：采样率(Hz，0 = 按相邻两帧的时间差算)；
    // out：每路输出一个值，NaN 表示这一帧没有值
    void evaluate(const QHash<QString, int> &columns, const float *row, int rowSize, double time, double rate,
                  qint64 frame, const FunctionVariables *variables, double *out);
    void reset();  // 清掉滤波、窗口的状态，从头开始

    int outputCount() const { return int(m_outputs.size()); }
    bool usesJit() const { return m_jit.isValid(); }  // 正在用机器码执行(否则解释字节码)

    // 测试用：关掉 JIT，之后编译的公式都解释执行(核对两边结果一样、比较速度)
    static void setJitEnabled(bool enabled);
    static bool jitEnabled();
    QStringList referencedChannels() const { return m_channelNames; }

    // 不编译、只看写了哪些通道(编辑窗口「试一下」列输入用)
    static QStringList referencedChannels(const QString &source);
    // 错误说明里的「第 N 行」，没有返回 0
    static int errorLine(const QString &error);

    struct FunctionInfo
    {
        QString name;       // 函数名
        QString signature;  // 写法，比如 lowpass(x, 截止频率)
        QString summary;    // 说明
        QString category;   // 数学 / 滤波 / 窗口统计 / 频谱 / 信号发生 / 其他
    };
    static QList<FunctionInfo> functionHelp();

    struct Instruction;
    struct State;
    struct Plugin;

private:
    void bindChannels(const QHash<QString, int> &columns);
    void bindVariables(const FunctionVariables *variables);
    void buildJit();

    std::vector<Instruction> m_code;
    std::vector<double> m_stack;
    std::vector<double> m_locals;
    std::vector<int> m_outputs;          // 每路输出对应的中间量编号
    QStringList m_channelNames;          // 用到的通道
    std::vector<int> m_channelColumns;   // 每个通道在帧里第几个(-1 = 没有)
    std::vector<double> m_channelValues; // 这一帧各通道的值(没有的取 0)
    QHash<QString, int> m_boundColumns;  // 上次查通道用的表(跟传进来的共享数据就不用重新查)
    bool m_bound = false;
    QStringList m_variableNames;         // var("名字") 用到的变量
    std::vector<double> m_variableValues;
    FunctionVariables m_boundVariables;
    bool m_variablesBound = false;
    std::vector<std::unique_ptr<State>> m_states;
    std::vector<std::unique_ptr<Plugin>> m_plugins;
    double m_lastTime = -1.0;
    FormulaJit::Program m_jit;
    std::vector<double> m_scratch;       // JIT 调用函数时放参数
};
