#pragma once

// 测试里建「一路输出」的 function(以前的虚拟通道)用的小工具。
// 默认「持续生成」：这些测试大多是按以前虚拟通道一直会自己出数写的
#include <QColor>
#include <QString>

#include "data/functiondefinition.h"
#include "data/functionmanager.h"

inline FunctionDefinition singleFunction(const QString &name, const QString &unit, const QColor &color,
                                         const QString &code,
                                         FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate,
                                         int sampleRate = 1000)
{
    FunctionDefinition def;
    def.runMode = mode;
    def.sampleRate = sampleRate;
    def.id = name;
    def.name = name;
    def.code = code;
    def.outputs = {{QStringLiteral("value"), name, unit, color}};
    return def;
}

inline bool addSingle(FunctionManager &functions, const QString &name, const QString &unit, const QColor &color,
                      const QString &code, QString *error = nullptr,
                      FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate, int sampleRate = 1000)
{
    return functions.addFunction(singleFunction(name, unit, color, code, mode, sampleRate), error);
}

// 测试用的慢信号处理插件：每次算都忙等 ms 毫秒(参数 {"ms": 5})，原样返回第一个输入。
// 公式本身很快，测后台排队、跳帧、进度框这些「function 算不过来」的情况用它：plugin("slow", '{"ms": 5}', A)
#include <QElapsedTimer>
#include <QJsonObject>

#include "data/pluginregistry.h"

class SlowTestProcessor : public VelixProcessor
{
public:
    explicit SlowTestProcessor(int ms) : m_ms(ms) {}
    QList<double> process(const QList<double> &inputs) override
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < m_ms) {
        }
        return {inputs.value(0)};
    }

private:
    int m_ms;
};

class SlowTestPlugin : public VelixProcessorPlugin
{
public:
    QString type() const override { return QStringLiteral("slow"); }
    QString name() const override { return QStringLiteral("慢"); }
    VelixProcessor *create(const QJsonObject &params) const override
    {
        return new SlowTestProcessor(params.value(QStringLiteral("ms")).toInt(1));
    }
};

inline void registerSlowTestPlugin()
{
    static SlowTestPlugin plugin;
    if (!PluginRegistry::processor(plugin.type()))
        PluginRegistry::registerProcessor(&plugin);
}

// 慢公式：等 ms 毫秒后得到 expression 的值
inline QString slowFormula(int ms, const QString &expression)
{
    registerSlowTestPlugin();
    return QStringLiteral("v = plugin(\"slow\", '{\"ms\": %1}', %2)\nvalue = v").arg(ms).arg(expression);
}
