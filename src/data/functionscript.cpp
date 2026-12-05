#include "data/functionscript.h"

#include <QCoreApplication>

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
    m_lastOutputs = QList<float>(definition.outputs.size(), std::numeric_limits<float>::quiet_NaN());
    m_values.assign(size_t(definition.outputs.size()), std::numeric_limits<double>::quiet_NaN());
    m_lastRunTime = -1.0;
    m_sampleRate = qBound(kMinRate, definition.sampleRate, kMaxRate);
    if (definition.legacyJavaScript) {
        if (error)
            *error = QCoreApplication::translate("FunctionManager",
                                                 "此 function 由旧版 JavaScript 编写，已停用。请打开编辑窗口改写为公式(原代码保留在注释中)");
        return false;
    }
    QStringList keys;
    for (const FunctionOutput &output : definition.outputs)
        keys.append(output.key);
    m_compiled = m_program.compile(definition.code, keys, error);
    return m_compiled;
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
    m_program.evaluate(columns ? *columns : noColumns, row ? row->constData() : nullptr, row ? int(row->size()) : 0,
                       time, rate, frame, variables, m_values.data());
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

bool FunctionScript::check(const FunctionDefinition &definition, QString *error, int *line)
{
    FunctionScript script;
    QString message;
    const bool ok = script.compile(definition, &message);
    if (error)
        *error = message;
    if (line)
        *line = ok ? 0 : errorLine(message);
    return ok;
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
