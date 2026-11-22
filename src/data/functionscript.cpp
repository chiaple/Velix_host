#include "data/functionscript.h"
#include "data/pluginregistry.h"

#include <QCoreApplication>
#include <QJSEngine>
#include <QRegularExpression>

#include <cmath>
#include <limits>

#include "data/scriptwatchdog.h"

namespace {
constexpr int kMinRate = 1;
constexpr int kMaxRate = 10000;
}  // namespace

QJSValue FunctionContext::var(const QString &name) const
{
    if (!m_variables || !m_variables->contains(name))
        return QJSValue(QJSValue::UndefinedValue);
    const QString text = m_variables->value(name);
    bool ok = false;
    const double number = text.trimmed().toDouble(&ok);
    if (ok && !text.trimmed().isEmpty())
        return QJSValue(number);
    return QJSValue(text);
}

FunctionScript::FunctionScript() = default;
FunctionScript::~FunctionScript() = default;

bool FunctionScript::compile(const FunctionDefinition &definition, ScriptWatchdog &watchdog, QString *error)
{
    m_definition = definition;
    m_lastOutputs = QList<float>(definition.outputs.size(), std::numeric_limits<float>::quiet_NaN());
    m_lastRunTime = -1.0;
    m_engine = std::make_unique<QJSEngine>();
    m_context = new FunctionContext();
    QJSEngine::setObjectOwnership(m_context, QJSEngine::JavaScriptOwnership);
    m_context->setState(m_engine->newObject());  // ctx.state：跨帧保存的东西
    m_contextObject = m_engine->newQObject(m_context);
    m_engine->globalObject().setProperty(QStringLiteral("ctx"), m_contextObject);
    PluginRegistry::installScriptBridge(m_engine.get());  // plugins.create(…)：信号处理插件

    QString message;
    watchdog.execute(m_engine.get(), [&] {
        QStringList stack;
        const QJSValue result = m_engine->evaluate(definition.code, QStringLiteral("function.js"), 1, &stack);
        if (result.isError() || m_engine->hasError() || !stack.isEmpty()) {
            // 语法错误时 evaluate 返回的就是错误对象，toString 是 "SyntaxError: …"，带行号
            message = scriptErrorText(m_engine->hasError() ? m_engine->catchError() : result);
            return;
        }
        const QJSValue tick = m_engine->globalObject().property(QStringLiteral("tick"));
        if (!tick.isCallable()) {
            message = QCoreApplication::translate("FunctionManager", "代码里必须定义 function tick(ctx)");
            return;
        }
        // getter 也可能执行用户脚本，所以也放在看门狗下面
        const QJSValue rate = tick.property(QStringLiteral("sampleRate"));
        m_sampleRate = rate.isNumber() ? qBound(kMinRate, rate.toInt(), kMaxRate)
                                       : qBound(kMinRate, definition.sampleRate, kMaxRate);
        if (m_engine->hasError()) {
            message = scriptErrorText(m_engine->catchError());
            return;
        }
        // 包一层：区分正常返回和抛异常(throw 字符串、数字时 call 拿到的不是 Error，分不出来)；
        // 返回值在 JS 里就换成数字，getter 之类的用户代码也在看门狗保护范围内跑完。
        //   返回对象 {a: 1, b: 2} → {ok, values: {a, b}}  多个输出
        //   返回别的(数、布尔…)    → {ok, single: +r}       一路输出，跟以前的虚拟通道一样转成数
        // 只有一路输出时，返回的对象里没有这个输出的 key 也当成一个数(+r，跟以前的虚拟通道一样)
        const QJSValue wrap = m_engine->evaluate(QStringLiteral(R"JS(
            (function(fn, singleKey) {
                return function(ctx) {
                    try {
                        var r = fn(ctx);
                        if (r === null || typeof r !== 'object' || (singleKey !== null && !(singleKey in r)))
                            return {ok: true, single: +r};
                        var values = {};
                        for (var key in r) values[key] = +r[key];
                        return {ok: true, values: values};
                    } catch (e) {
                        try { return {ok: false, message: '' + e, line: +(e && e.lineNumber) || 0}; }
                        catch (_) { return {ok: false, message: '脚本抛出无法读取的异常', line: 0}; }
                    }
                };
            })
        )JS"));
        m_function = wrap.call({tick, definition.outputs.size() == 1 ? QJSValue(definition.outputs.first().key)
                                                                      : QJSValue(QJSValue::NullValue)});
    }, message);
    if (!message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    return true;
}

bool FunctionScript::run(ScriptWatchdog &watchdog, qint64 frame, double time, double rate,
                         const QHash<QString, int> *columns, const QList<float> *row,
                         const FunctionVariables *variables, QString *error,
                         const std::function<void(int, float)> &write)
{
    if (!m_engine)
        return false;
    if (!due(frame, time)) {
        for (int oi = 0; oi < m_lastOutputs.size(); ++oi) {
            if (!std::isnan(m_lastOutputs.at(oi)))
                write(oi, m_lastOutputs.at(oi));
        }
        return true;
    }
    m_context->setFrame(frame);
    m_context->setTime(time);
    m_context->setRate(rate);
    m_context->setValues(columns, row, variables);
    QString message;
    QJSValue result;
    const bool ok = watchdog.execute(m_engine.get(), [&] {
        result = m_function.call({m_contextObject});
        if (result.isError())
            message = scriptErrorText(result);
        else if (!result.property(QStringLiteral("ok")).toBool()) {
            const QString text = result.property(QStringLiteral("message")).toString();
            const int line = result.property(QStringLiteral("line")).toInt();
            message = line > 0 ? QCoreApplication::translate("FunctionManager", "第 %1 行：%2").arg(line).arg(text) : text;
            if (message.isEmpty())
                message = QCoreApplication::translate("FunctionManager", "脚本抛出空异常");
        }
        if (m_engine->hasError())
            message = scriptErrorText(m_engine->catchError());
    }, message);
    m_context->clearValues();
    if (!ok || !message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    // 返回一个数：写进第一个输出；返回对象：按每个输出的 key 取
    const QJSValue single = result.property(QStringLiteral("single"));
    const QJSValue outputs = result.property(QStringLiteral("values"));
    for (int oi = 0; oi < m_definition.outputs.size(); ++oi) {
        const QJSValue value = oi == 0 && single.isNumber() ? single
                                                            : outputs.property(m_definition.outputs.at(oi).key);
        const float number = value.isNumber() ? float(value.toNumber()) : std::numeric_limits<float>::quiet_NaN();
        m_lastOutputs[oi] = number;
        if (value.isNumber())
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
    ScriptWatchdog watchdog;
    FunctionScript script;
    QString message;
    const bool ok = script.compile(definition, watchdog, &message);
    if (error)
        *error = message;
    if (line)
        *line = ok ? 0 : errorLine(message);
    return ok;
}

int FunctionScript::errorLine(const QString &error)
{
    static const QRegularExpression pattern(QStringLiteral("第 (\\d+) 行"));
    const auto match = pattern.match(error);
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

QStringList FunctionScript::referencedChannels(const QString &code)
{
    static const QRegularExpression pattern(QStringLiteral("ctx\\.value\\(\\s*([\"'`])((?:(?!\\1).)*)\\1\\s*\\)"));
    QStringList names;
    for (auto it = pattern.globalMatch(code); it.hasNext();) {
        const QString name = it.next().captured(2);
        if (!name.isEmpty() && !names.contains(name))
            names.append(name);
    }
    return names;
}

bool FunctionScript::tryOnce(ScriptWatchdog &watchdog, qint64 frame, const QHash<QString, double> &inputs,
                             QList<double> *outputs, QString *error)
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
    const bool ok = run(watchdog, frame, rate > 0 ? double(frame) / rate : 0.0, rate, &columns, &row, &variables, error,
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
