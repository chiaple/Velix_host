#include "data/functionscript.h"

#include <QCoreApplication>

#include "data/pluginregistry.h"

#include <cmath>
#include <limits>

namespace {
constexpr int kMinRate = 1;
constexpr int kMaxRate = 10000;
}  // namespace

FunctionScript::FunctionScript() = default;
FunctionScript::~FunctionScript() = default;

bool FunctionScript::compile(const FunctionDefinition &definition, QString *error)
{
    m_definition = definition;
    m_compiled = false;
    m_processor.reset();
    m_inputs.clear();
    m_lastOutputs = QList<float>(definition.outputs.size(), std::numeric_limits<float>::quiet_NaN());
    m_values.assign(size_t(definition.outputs.size()), std::numeric_limits<double>::quiet_NaN());
    m_lastRunTime = -1.0;
    m_sampleRate = qBound(kMinRate, definition.sampleRate, kMaxRate);
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    switch (definition.kind) {
    case FunctionDefinition::Kind::Retired:
        return fail(QCoreApplication::translate("FunctionManager",
                                                "此 function 使用已停用的脚本 / 公式编写，无法运行。"
                                                "请打开编辑窗口改为内置运算或 C++ 插件(原代码已保留)"));
    case FunctionDefinition::Kind::Graph:
        if (definition.outputs.isEmpty())
            return fail(QCoreApplication::translate("FunctionManager", "至少需要一路输出"));
        m_compiled = m_graph.compile(definition.graph, error);
        return m_compiled;
    case FunctionDefinition::Kind::Plugin: {
        if (definition.pluginType.isEmpty())
            return fail(QCoreApplication::translate("FunctionManager", "请选择信号处理插件"));
        const VelixProcessorPlugin *plugin = PluginRegistry::processor(definition.pluginType);
        if (!plugin)
            return fail(QCoreApplication::translate("FunctionManager", "信号处理插件「%1」未安装")
                            .arg(definition.pluginType));
        if (definition.outputs.isEmpty())
            return fail(QCoreApplication::translate("FunctionManager", "至少需要一路输出"));
        m_processor.reset(plugin->create(definition.pluginParams));
        if (!m_processor)
            return fail(QCoreApplication::translate("FunctionManager", "信号处理插件「%1」创建失败，请检查参数")
                            .arg(definition.pluginType));
        for (const QString &input : definition.pluginInputs)
            m_inputs.add(input);
        m_inputValues = QList<double>(definition.pluginInputs.size(), 0.0);
        m_compiled = true;
        return true;
    }
    }
    return false;
}

QStringList FunctionScript::referencedChannels(const FunctionDefinition &definition)
{
    if (definition.kind == FunctionDefinition::Kind::Plugin) {
        FunctionOperands inputs;
        for (const QString &input : definition.pluginInputs)
            inputs.add(input);
        return inputs.channels();
    }
    if (definition.kind == FunctionDefinition::Kind::Graph) {
        FunctionGraph graph;
        graph.compile(definition.graph);
        return graph.referencedChannels();
    }
    return {};
}

bool FunctionScript::run(qint64 frame, double time, double rate, const QHash<QString, int> *columns,
                         const QList<float> *row, const FunctionVariables *variables,
                         const std::function<void(int, float)> &write)
{
    if (!m_compiled)
        return false;
    if (!due(frame, time)) {
        for (int oi = 0; oi < m_lastOutputs.size(); ++oi) {
            if (!std::isnan(m_lastOutputs.at(oi)))
                write(oi, m_lastOutputs.at(oi));
        }
        return true;
    }
    static const QHash<QString, int> noColumns;
    const QHash<QString, int> &cols = columns ? *columns : noColumns;
    const float *data = row ? row->constData() : nullptr;
    const int size = row ? int(row->size()) : 0;
    if (m_processor) {
        m_inputs.load(cols, data, size, variables);
        for (int i = 0; i < m_inputValues.size(); ++i)
            m_inputValues[i] = m_inputs.value(i);
        const QList<double> results = m_processor->process(m_inputValues);
        for (size_t oi = 0; oi < m_values.size(); ++oi)
            m_values[oi] = int(oi) < results.size() ? results.at(int(oi)) : std::numeric_limits<double>::quiet_NaN();
    } else {
        m_values[0] = m_graph.evaluate(cols, data, size, time, rate, variables);
    }
    for (int oi = 0; oi < m_lastOutputs.size(); ++oi) {
        const float number = float(m_values[size_t(oi)]);
        m_lastOutputs[oi] = number;
        if (!std::isnan(number))
            write(oi, number);
    }
    return true;
}

bool FunctionScript::due(qint64 frame, double time)
{
    if (m_definition.runMode != FunctionDefinition::RunMode::FollowInput)
        return true;
    if (m_definition.everyMs > 0) {
        // 按帧的时间(设备数据到达的时间，回放时是录制的时间)，不按电脑现在的时钟：回放、CSV 也一样隔开
        if (m_lastRunTime >= 0 && time >= m_lastRunTime && (time - m_lastRunTime) * 1000.0 < m_definition.everyMs - 1e-6)
            return false;
        m_lastRunTime = time;
        return true;
    }
    // 按帧号对齐(第 0、N、2N … 帧算)：同一份数据每次打开算的都是同样那几帧
    return m_definition.everyFrames <= 1 || frame % m_definition.everyFrames == 0;
}

bool FunctionScript::check(const FunctionDefinition &definition, QString *error)
{
    FunctionScript script;
    return script.compile(definition, error);
}

bool FunctionScript::tryOnce(qint64 frame, const QHash<QString, double> &inputs, QList<double> *outputs)
{
    QHash<QString, int> columns;
    QList<float> row;
    for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
        columns.insert(it.key(), int(row.size()));
        row.append(float(it.value()));
    }
    QList<double> values(m_definition.outputs.size(), std::numeric_limits<double>::quiet_NaN());
    const FunctionVariables variables;
    // 「试一下」每次都算(不按计算频率跳过)：临时把隔开算关掉
    const int everyFrames = m_definition.everyFrames, everyMs = m_definition.everyMs;
    m_definition.everyFrames = 1;
    m_definition.everyMs = 0;
    const double rate = m_sampleRate;
    const bool ok = run(frame, rate > 0 ? double(frame) / rate : 0.0, rate, &columns, &row, &variables,
                        [&values](int output, float value) {
        if (output >= 0 && output < values.size())
            values[output] = double(value);
    });
    m_definition.everyFrames = everyFrames;
    m_definition.everyMs = everyMs;
    if (outputs)
        *outputs = values;
    return ok;
}
