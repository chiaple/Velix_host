#include "data/functionmanager.h"

#include <QJSEngine>
#include <QJSValue>
#include <QHash>

#include <cmath>
#include <limits>

#include "data/channelstore.h"
#include "data/scriptwatchdog.h"
#include "data/virtualchannelmanager.h"

struct FunctionManager::Runtime
{
    FunctionDefinition definition;
    QList<int> outputIndices;  // 每个输出在 ChannelStore 里的编号，跟 definition.outputs 一一对应
    std::unique_ptr<QJSEngine> engine;
    VirtualContext *context = nullptr;  // 由 QJSEngine 接管(JavaScriptOwnership)，不能再删一次
    QJSValue contextObject;
    QJSValue function;  // 包了一层 try/catch 的 tick，见 compile
    QString error;      // 非空：出过错，暂停执行，避免每帧都报一遍
};

FunctionManager::FunctionManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_watchdog(std::make_unique<ScriptWatchdog>())
{
    m_clock.start();
    // 数据中心删了一个虚拟通道(别的 function 的输出、或者侧边栏的虚拟通道)：
    // 它后面的通道编号都往前挪了一位，这边记着的输出编号跟着减一
    connect(store, &ChannelStore::virtualChannelRemoved, this, [this](int index) {
        for (const auto &runtime : m_functions) {
            for (int &output : runtime->outputIndices) {
                if (output > index)
                    --output;
                else if (output == index)
                    output = -1;  // 自己的输出被删了(不是从这里删的)：不再往那里写
            }
        }
    });
}

FunctionManager::~FunctionManager() = default;

// 编译脚本：建一个独立的 JS 引擎，执行代码，找到 tick，再包一层 try/catch。
// 全程在看门狗下面：代码最外层就写了死循环也能打断
bool FunctionManager::compile(const FunctionDefinition &definition, Runtime &runtime, QString *error)
{
    if (definition.outputs.isEmpty()) {
        if (error)
            *error = tr("function 至少要有一个输出");
        return false;
    }
    runtime.definition = definition;
    runtime.engine = std::make_unique<QJSEngine>();
    runtime.context = new VirtualContext();
    QJSEngine::setObjectOwnership(runtime.context, QJSEngine::JavaScriptOwnership);
    runtime.context->setState(runtime.engine->newObject());  // ctx.state：跨帧保存的东西
    runtime.contextObject = runtime.engine->newQObject(runtime.context);
    runtime.engine->globalObject().setProperty(QStringLiteral("ctx"), runtime.contextObject);

    QString message;
    m_watchdog->execute(runtime.engine.get(), [&] {
        QStringList stack;
        const QJSValue result = runtime.engine->evaluate(definition.code, QStringLiteral("function.js"), 1, &stack);
        if (result.isError() || runtime.engine->hasError() || !stack.isEmpty()) {
            // 语法错误时 evaluate 返回的就是错误对象，toString 是 "SyntaxError: …"，带行号
            message = scriptErrorText(runtime.engine->hasError() ? runtime.engine->catchError() : result);
            return;
        }
        const QJSValue tick = runtime.engine->globalObject().property(QStringLiteral("tick"));
        if (!tick.isCallable()) {
            message = tr("代码里必须定义 function tick(ctx)");
            return;
        }
        // 包一层：区分正常返回和抛异常(throw 字符串、数字时 call 拿到的不是 Error，分不出来)；
        // 返回值在 JS 里就换成数字，getter 之类的用户代码也在看门狗保护范围内跑完。
        //   返回一个数        → {ok, single: 数}       只有一个输出时用
        //   返回 {a: 1, b: 2} → {ok, values: {a, b}}  多个输出
        const QJSValue wrap = runtime.engine->evaluate(QStringLiteral(R"JS(
            (function(fn) {
                return function(ctx) {
                    try {
                        var r = fn(ctx);
                        if (typeof r === 'number') return {ok: true, single: r};
                        if (r === null || typeof r !== 'object') return {ok: true};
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
        runtime.function = wrap.call({tick});
    }, message);
    if (!message.isEmpty()) {
        if (error)
            *error = message;
        return false;
    }
    return true;
}

bool FunctionManager::addFunction(const FunctionDefinition &definition, QString *error)
{
    auto runtime = std::make_unique<Runtime>();
    if (!compile(definition, *runtime, error))
        return false;  // 脚本有错：不建通道，什么都不留下
    for (const FunctionOutput &output : definition.outputs) {
        runtime->outputIndices.append(
            m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name, output.unit, output.color));
    }
    m_functions.push_back(std::move(runtime));
    return true;
}

bool FunctionManager::updateFunction(int functionIndex, const FunctionDefinition &definition, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    // 先在一边编译新的：写错了直接返回，原来那个照常运行
    auto fresh = std::make_unique<Runtime>();
    if (!compile(definition, *fresh, error))
        return false;

    // 输出通道尽量沿用(编号不变，工作台上绑了这个通道的图不受影响)：
    // 少了的删掉，前面几个改名字、单位、颜色，新的多出来的往后加
    Runtime &old = *m_functions[size_t(functionIndex)];
    const qsizetype keep = qMin(old.outputIndices.size(), definition.outputs.size());
    // 多出来的旧输出从后往前删。old 还在 m_functions 里，删的时候 virtualChannelRemoved 会顺便调整它记着的编号
    for (qsizetype i = old.outputIndices.size() - 1; i >= keep; --i) {
        if (old.outputIndices.at(i) >= 0)
            m_store->removeVirtualChannel(old.outputIndices.at(i));
    }
    fresh->outputIndices = old.outputIndices.mid(0, keep);  // 调整过的编号直接抄
    for (qsizetype i = 0; i < keep; ++i) {
        const FunctionOutput &output = definition.outputs.at(i);
        if (fresh->outputIndices.at(i) >= 0)
            m_store->updateVirtualChannel(fresh->outputIndices.at(i), output.name.isEmpty() ? output.key : output.name,
                                          output.unit, output.color);
    }
    for (qsizetype i = keep; i < definition.outputs.size(); ++i) {
        const FunctionOutput &output = definition.outputs.at(i);
        fresh->outputIndices.append(
            m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name, output.unit, output.color));
    }
    m_functions[size_t(functionIndex)] = std::move(fresh);
    emit functionStateChanged(functionIndex, QString());  // 改好了：之前要是出错暂停，现在恢复
    return true;
}

void FunctionManager::removeOutputs(Runtime &runtime)
{
    // 从后往前删：同一个 function 的输出编号是递增的，先删后面的，前面的编号不受影响。
    // 删的过程中 virtualChannelRemoved 会调整所有 function(包括这个)记着的编号
    for (qsizetype i = runtime.outputIndices.size() - 1; i >= 0; --i) {
        const int index = runtime.outputIndices.at(i);
        if (index >= 0)
            m_store->removeVirtualChannel(index);
    }
    runtime.outputIndices.clear();
}

bool FunctionManager::removeFunction(int functionIndex, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    removeOutputs(*m_functions[size_t(functionIndex)]);
    m_functions.erase(m_functions.begin() + functionIndex);
    return true;
}

FunctionDefinition FunctionManager::definition(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return {};
    return m_functions[size_t(functionIndex)]->definition;
}

QString FunctionManager::functionError(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return {};
    return m_functions[size_t(functionIndex)]->error;
}

int FunctionManager::functionForOutputChannel(int storeIndex) const
{
    for (int i = 0; i < int(m_functions.size()); ++i) {
        if (storeIndex >= 0 && m_functions[size_t(i)]->outputIndices.contains(storeIndex))
            return i;
    }
    return -1;
}

void FunctionManager::clear()
{
    m_functions.clear();
    m_lastActualTime = -1.0;
}

QJsonArray FunctionManager::functions() const
{
    QJsonArray array;
    for (const auto &runtime : m_functions)
        array.append(runtime->definition.toJson());
    return array;
}

void FunctionManager::setDefinitions(const QJsonArray &functions)
{
    // 先删掉现在的输出通道：不然读一次布局 / 回放一次就多出一套同名通道
    while (!m_functions.empty())
        removeFunction(int(m_functions.size()) - 1);
    m_lastActualTime = -1.0;
    for (const QJsonValue &value : functions) {
        FunctionDefinition definition;
        QString error;
        if (FunctionDefinition::fromJson(value.toObject(), &definition, &error))
            addFunction(definition, &error);
    }
}

void FunctionManager::processFrames(const QList<QList<float>> &frames)
{
    processFramesAt(frames, double(m_clock.nsecsElapsed()) / 1e9);
}

const FunctionManager::Runtime *FunctionManager::runtime(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return nullptr;
    return m_functions[size_t(functionIndex)].get();
}

void FunctionManager::processFramesAt(const QList<QList<float>> &frames, double seconds)
{
    if (frames.isEmpty() || m_functions.empty())
        return;

    // 跟虚拟通道一样：这一批帧均匀分布在上一批到这一批之间，ctx.rate 按收到的帧数估算(第一批未知，是 0)
    const double span = m_lastActualTime >= 0 ? seconds - m_lastActualTime : 0.0;
    const double rate = span > 0 ? double(frames.size()) / span : 0.0;
    const double start = span > 0 ? m_lastActualTime : seconds;
    m_lastActualTime = seconds;

    const qint64 firstFrame = m_store->totalFrames() - frames.size();
    for (qsizetype fi = 0; fi < frames.size(); ++fi) {
        const QList<float> &row = frames.at(fi);
        // 帧里的第 i 路不一定是数据中心的第 i 个通道(虚拟通道、function 的输出可能排在前面)，按实际通道的编号找
        QHash<QString, float> values;
        for (int i = 0; i < row.size() && i < m_store->actualChannelCount(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
            values.insert(channel.name, row.at(i));
            values.insert(channel.deviceName, row.at(i));
        }
        const qint64 frame = firstFrame + fi;
        const double time = rate > 0 ? start + double(fi + 1) / rate : seconds;
        for (int fn = 0; fn < int(m_functions.size()); ++fn) {
            Runtime &runtime = *m_functions[size_t(fn)];
            if (!runtime.definition.enabled || !runtime.error.isEmpty())
                continue;
            runtime.context->setFrame(frame);
            runtime.context->setTime(time);
            runtime.context->setRate(rate);
            runtime.context->setValues(values);
            QJSValue result;
            const bool ok = m_watchdog->execute(runtime.engine.get(), [&] {
                result = runtime.function.call({runtime.contextObject});
                if (result.isError())
                    runtime.error = scriptErrorText(result);
                else if (!result.property(QStringLiteral("ok")).toBool()) {
                    const QString message = result.property(QStringLiteral("message")).toString();
                    const int line = result.property(QStringLiteral("line")).toInt();
                    runtime.error = line > 0 ? tr("第 %1 行：%2").arg(line).arg(message) : message;
                    if (runtime.error.isEmpty())
                        runtime.error = tr("脚本抛出空异常");
                }
            }, runtime.error);
            runtime.context->clearValues();
            if (!ok || !runtime.error.isEmpty()) {
                emit functionStateChanged(fn, runtime.error);  // 暂停，等用户改好代码(updateFunction 会恢复)
                continue;
            }
            // 返回一个数：写进第一个输出；返回对象：按每个输出的 key 取
            const QJSValue single = result.property(QStringLiteral("single"));
            const QJSValue outputs = result.property(QStringLiteral("values"));
            for (int oi = 0; oi < runtime.definition.outputs.size() && oi < runtime.outputIndices.size(); ++oi) {
                const QJSValue value = oi == 0 && single.isNumber()
                                           ? single
                                           : outputs.property(runtime.definition.outputs.at(oi).key);
                if (value.isNumber())
                    m_store->setSampleAtFrame(runtime.outputIndices.at(oi), frame, float(value.toNumber()));
            }
        }
    }
}
