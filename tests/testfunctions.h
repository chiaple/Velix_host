#pragma once

// 测试里建「一路输出」的 function(以前的虚拟通道)用的小工具。
// 默认「持续生成」：这些测试大多是按以前虚拟通道一直会自己出数写的
#include <QColor>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/pluginregistry.h"

// 内置运算的图形
inline QJsonObject graphStep(const QString &op, const QString &value = {}, const QString &value2 = {})
{
    return {{QStringLiteral("op"), op}, {QStringLiteral("value"), value}, {QStringLiteral("value2"), value2}};
}

inline QJsonObject channelGraph(const QString &channel, const QJsonArray &steps = {})
{
    return {{QStringLiteral("source"), QStringLiteral("channel")}, {QStringLiteral("channel"), channel},
            {QStringLiteral("steps"), steps}};
}

// 通道 × k
inline QJsonObject scaledGraph(const QString &channel, double k)
{
    return channelGraph(channel, {graphStep(QStringLiteral("*"), QString::number(k))});
}

inline QJsonObject constantGraph(double value, const QJsonArray &steps = {})
{
    return {{QStringLiteral("source"), QStringLiteral("constant")}, {QStringLiteral("constant"), value},
            {QStringLiteral("steps"), steps}};
}

// 时间(秒)
inline QJsonObject timeGraph(const QJsonArray &steps = {})
{
    return {{QStringLiteral("source"), QStringLiteral("time")}, {QStringLiteral("steps"), steps}};
}

// 计数：第几次算(从 1 起)
inline QJsonObject counterGraph(const QJsonArray &more = {})
{
    QJsonArray steps{graphStep(QStringLiteral("accumulate"))};
    for (const QJsonValue &step : more)
        steps.append(step);
    return constantGraph(1, steps);
}

inline FunctionDefinition singleFunction(const QString &name, const QString &unit, const QColor &color,
                                         const QJsonObject &graph,
                                         FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate,
                                         int sampleRate = 1000)
{
    FunctionDefinition def;
    def.runMode = mode;
    def.sampleRate = sampleRate;
    def.id = name;
    def.name = name;
    def.kind = FunctionDefinition::Kind::Graph;
    def.graph = graph;
    def.outputs = {{FunctionDefinition::outputKey(0), name, unit, color}};
    return def;
}

inline bool addSingle(FunctionManager &functions, const QString &name, const QString &unit, const QColor &color,
                      const QJsonObject &graph, QString *error = nullptr,
                      FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate, int sampleRate = 1000)
{
    return functions.addFunction(singleFunction(name, unit, color, graph, mode, sampleRate), error);
}

// 已停用的(以前手写的脚本 / 公式)
inline FunctionDefinition retiredFunction(const QString &name, const QString &code)
{
    FunctionDefinition def = singleFunction(name, {}, Qt::red, {});
    def.kind = FunctionDefinition::Kind::Retired;
    def.graph = {};
    def.code = code;
    return def;
}

// 测试用的慢信号处理插件：每次算都忙等 ms 毫秒(参数 {"ms": 5, "add": 1})，返回第一个输入 + add。
// 内置运算本身很快，测后台排队、跳帧、进度框这些「function 算不过来」的情况用它
class SlowTestProcessor : public VelixProcessor
{
public:
    SlowTestProcessor(int ms, double add) : m_ms(ms), m_add(add) {}
    QList<double> process(const QList<double> &inputs) override
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < m_ms) {
        }
        return {inputs.value(0) + m_add};
    }

private:
    int m_ms;
    double m_add;
};

class SlowTestPlugin : public VelixProcessorPlugin
{
public:
    QString type() const override { return QStringLiteral("slow"); }
    QString name() const override { return QStringLiteral("慢"); }
    VelixProcessor *create(const QJsonObject &params) const override
    {
        return new SlowTestProcessor(params.value(QStringLiteral("ms")).toInt(1), params.value(QStringLiteral("add")).toDouble());
    }
};

inline void registerSlowTestPlugin()
{
    static SlowTestPlugin plugin;
    if (!PluginRegistry::processor(plugin.type()))
        PluginRegistry::registerProcessor(&plugin);
}

// 慢 function：等 ms 毫秒后得到 input + add(input 是通道名或数字)
inline FunctionDefinition slowFunction(const QString &name, int ms, const QString &input, double add = 0.0,
                                       FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate)
{
    registerSlowTestPlugin();
    FunctionDefinition def = singleFunction(name, {}, Qt::red, {}, mode);
    def.kind = FunctionDefinition::Kind::Plugin;
    def.graph = {};
    def.pluginType = QStringLiteral("slow");
    def.pluginParams = QJsonObject{{QStringLiteral("ms"), ms}, {QStringLiteral("add"), add}};
    def.pluginInputs = {input};
    return def;
}

// 测试用的直通插件：输入原样作为输出(几个输入就几路输出)，测多路输出用
class PassTestProcessor : public VelixProcessor
{
public:
    QList<double> process(const QList<double> &inputs) override { return inputs; }
};

class PassTestPlugin : public VelixProcessorPlugin
{
public:
    QString type() const override { return QStringLiteral("pass"); }
    QString name() const override { return QStringLiteral("直通"); }
    VelixProcessor *create(const QJsonObject &) const override { return new PassTestProcessor; }
};

// 多路输出的 function：第 i 路输出 = inputs[i](通道名或数字)；outputs 是各路的通道名
inline FunctionDefinition passFunction(const QString &name, const QStringList &inputs, const QStringList &outputs)
{
    static PassTestPlugin plugin;
    if (!PluginRegistry::processor(plugin.type()))
        PluginRegistry::registerProcessor(&plugin);
    FunctionDefinition def = singleFunction(name, {}, Qt::red, {});
    def.kind = FunctionDefinition::Kind::Plugin;
    def.graph = {};
    def.pluginType = plugin.type();
    def.pluginInputs = inputs;
    def.outputs.clear();
    for (int i = 0; i < outputs.size(); ++i)
        def.outputs.append({FunctionDefinition::outputKey(i), outputs.at(i), {}, QColor("#3b82f6")});
    return def;
}
