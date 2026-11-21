#pragma once

#include <QHash>
#include <QJSValue>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

#include "data/functiondefinition.h"

class QJSEngine;
class ScriptWatchdog;

// 自动化变量的一份快照(名字 → 值)：function 在后台线程算时不能直接去读主线程的流程，
// 主线程每批帧拷一份交过去(见 FunctionManager::setVariableSource)
using FunctionVariables = QHash<QString, QString>;

// function 脚本里的 ctx：这一帧的设备数据(ctx.value("通道名"))、帧号、时间、采样率、跨帧状态
class FunctionContext : public QObject
{
    Q_OBJECT
    Q_PROPERTY(qint64 frame READ frame)
    Q_PROPERTY(double time READ time)
    Q_PROPERTY(double rate READ rate)
    Q_PROPERTY(QJSValue state READ state)

public:
    explicit FunctionContext(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    // 按名字找这一帧里是第几路：名字 → 第几路的表一批帧建一次，每帧只换指向的那一行
    Q_INVOKABLE double value(const QString &name) const
    {
        if (!m_columns || !m_row)
            return 0.0;
        const int column = m_columns->value(name, -1);
        return column >= 0 && column < m_row->size() ? double(m_row->at(column)) : 0.0;
    }
    // 自动化的变量：ctx.var("阈值")。值像数就是数，不然是文字；没有这个变量是 undefined
    Q_INVOKABLE QJSValue var(const QString &name) const;
    qint64 frame() const { return m_frame; }
    double time() const { return m_time; }
    double rate() const { return m_rate; }
    QJSValue state() const { return m_state; }

    void setFrame(qint64 frame) { m_frame = frame; }
    void setTime(double time) { m_time = time; }
    void setRate(double rate) { m_rate = rate; }
    // columns：名字(地址、设备给的名字、显示的名字)→ 帧里第几路；row：这一帧；variables：变量快照。
    // 都由调用的人保管，算完 clearValues
    void setValues(const QHash<QString, int> *columns, const QList<float> *row, const FunctionVariables *variables)
    {
        m_columns = columns;
        m_row = row;
        m_variables = variables;
    }
    void setState(const QJSValue &state) { m_state = state; }
    void clearValues()
    {
        m_columns = nullptr;
        m_row = nullptr;
        m_variables = nullptr;
    }

private:
    qint64 m_frame = 0;
    double m_time = 0.0;
    double m_rate = 0.0;
    const QHash<QString, int> *m_columns = nullptr;
    const QList<float> *m_row = nullptr;
    const FunctionVariables *m_variables = nullptr;
    QJSValue m_state;
};

// 一个编译好的 function 脚本：自己的 JS 引擎、ctx、包了 try/catch 的 tick。
// 在哪个线程编译就只能在哪个线程跑、在哪个线程删(QJSEngine 不能跨线程用)：
// 平时在主线程；设了「function 最长延时」时在 FunctionManager 的后台线程
class FunctionScript
{
public:
    FunctionScript();
    ~FunctionScript();

    // 编译：建引擎、执行代码、找到 tick。全程在看门狗下面(代码最外层写了死循环也能打断)
    bool compile(const FunctionDefinition &definition, ScriptWatchdog &watchdog, QString *error);
    int sampleRate() const { return m_sampleRate; }  // tick.sampleRate，没写用定义里的

    // 跑一次。成功时对每个有值的输出调 write(第几个输出, 值)；出错(抛异常、超时)返回 false，error 里写原因。
    // 跟随输入设了隔开算(everyFrames / everyMs)时，不到点的帧不跑脚本，输出沿用上一次的值
    bool run(ScriptWatchdog &watchdog, qint64 frame, double time, double rate, const QHash<QString, int> *columns,
             const QList<float> *row, const FunctionVariables *variables, QString *error,
             const std::function<void(int output, float value)> &write);

    // 编辑窗口用：只编译看看(语法错误、没写 tick)，不建通道。line 是出错的行(没有行号时 0)
    static bool check(const FunctionDefinition &definition, QString *error, int *line = nullptr);
    // 错误说明里的「第 N 行」，没有返回 0
    static int errorLine(const QString &error);
    // 代码里 ctx.value("名字") 用到的通道名(按出现顺序，不重复)：「试一下」按它列输入
    static QStringList referencedChannels(const QString &code);
    // 「试一下」：用给的输入值跑一次(ctx.state 跨次保留)，返回每路输出的值(没返回的是 NaN)
    bool tryOnce(ScriptWatchdog &watchdog, qint64 frame, const QHash<QString, double> &inputs, QList<double> *outputs,
                 QString *error);

private:
    bool due(qint64 frame, double time);  // 跟随输入隔开算：这一帧要不要算

    FunctionDefinition m_definition;
    QList<float> m_lastOutputs;  // 上一次算出的每路输出(隔开算时没算的帧沿用)；NaN = 还没有
    double m_lastRunTime = -1.0;  // 按时间隔开：上次算的那一帧的时间
    std::unique_ptr<QJSEngine> m_engine;
    FunctionContext *m_context = nullptr;  // 由 QJSEngine 接管(JavaScriptOwnership)，不能再删一次
    QJSValue m_contextObject;
    QJSValue m_function;
    int m_sampleRate = 1000;
};
