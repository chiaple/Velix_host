#include "data/functionmanager.h"

#include <QJSEngine>
#include <QJSValue>
#include <QHash>

#include <limits>

#include "data/channelstore.h"
#include "data/virtualchannelmanager.h"

struct FunctionManager::Runtime
{
    FunctionDefinition definition;
    QList<int> outputIndices;
    std::unique_ptr<QJSEngine> engine;
    VirtualContext *context = nullptr;
    QJSValue contextObject;
    QJSValue function;
    QString error;
};

FunctionManager::FunctionManager(ChannelStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
    m_clock.start();
}

FunctionManager::~FunctionManager() = default;

bool FunctionManager::addFunction(const FunctionDefinition &definition, QString *error)
{
    if (definition.outputs.isEmpty()) {
        if (error)
            *error = tr("function 至少要有一个输出");
        return false;
    }
    auto runtime = std::make_unique<Runtime>();
    runtime->definition = definition;
    runtime->engine = std::make_unique<QJSEngine>();
    runtime->context = new VirtualContext();
    QJSEngine::setObjectOwnership(runtime->context, QJSEngine::JavaScriptOwnership);
    runtime->context->setState(runtime->engine->newObject());
    runtime->contextObject = runtime->engine->newQObject(runtime->context);
    runtime->engine->globalObject().setProperty(QStringLiteral("ctx"), runtime->contextObject);

    const QJSValue result = runtime->engine->evaluate(definition.code,
                                                       QStringLiteral("function.js"), 1);
    if (result.isError() || runtime->engine->hasError()) {
        if (error)
            *error = runtime->engine->catchError().toString();
        return false;
    }
    runtime->function = runtime->engine->globalObject().property(QStringLiteral("tick"));
    if (!runtime->function.isCallable()) {
        if (error)
            *error = tr("代码里必须定义 function tick(ctx)");
        return false;
    }

    for (const FunctionOutput &output : definition.outputs) {
        const int index = m_store->addVirtualChannel(output.name.isEmpty() ? output.key : output.name,
                                                     output.unit, output.color);
        runtime->outputIndices.append(index);
    }
    m_functions.push_back(std::move(runtime));
    return true;
}

FunctionDefinition FunctionManager::definition(int functionIndex) const
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size()))
        return {};
    return m_functions[size_t(functionIndex)]->definition;
}

bool FunctionManager::removeFunction(int functionIndex, QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    const QList<int> indices = m_functions[size_t(functionIndex)]->outputIndices;
    for (auto it = indices.crbegin(); it != indices.crend(); ++it)
        m_store->removeVirtualChannel(*it);
    m_functions.erase(m_functions.begin() + functionIndex);
    return true;
}

int FunctionManager::functionForOutputChannel(int storeIndex) const
{
    for (int i = 0; i < int(m_functions.size()); ++i) {
        if (m_functions[size_t(i)]->outputIndices.contains(storeIndex))
            return i;
    }
    return -1;
}

bool FunctionManager::updateFunction(int functionIndex, const FunctionDefinition &definition,
                                     QString *error)
{
    if (functionIndex < 0 || functionIndex >= int(m_functions.size())) {
        if (error)
            *error = tr("function 不存在");
        return false;
    }
    removeFunction(functionIndex, error);
    return addFunction(definition, error);
}

void FunctionManager::clear()
{
    m_functions.clear();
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
    m_functions.clear();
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

    const qint64 firstFrame = m_store->totalFrames() - frames.size();
    for (qsizetype fi = 0; fi < frames.size(); ++fi) {
        const QList<float> &row = frames.at(fi);
        QHash<QString, float> values;
        for (int i = 0; i < row.size() && i < m_store->count(); ++i) {
            const ChannelStore::Channel &channel = m_store->channel(i);
            if (channel.virtualChannel)
                continue;
            values.insert(channel.name, row.at(i));
            values.insert(channel.deviceName, row.at(i));
        }
        const qint64 frame = firstFrame + fi;
        const double time = seconds + double(fi) / 1000.0;
        for (const auto &runtime : m_functions) {
            if (!runtime->definition.enabled)
                continue;
            runtime->context->setFrame(frame);
            runtime->context->setTime(time);
            runtime->context->setRate(1000.0);
            runtime->context->setValues(values);
            const QJSValue result = runtime->function.call({runtime->contextObject});
            runtime->context->clearValues();
            if (result.isError() || !result.isObject()) {
                // 返回数字时按单输出处理
                if (result.isNumber() && !runtime->outputIndices.isEmpty())
                    m_store->setSampleAtFrame(runtime->outputIndices.first(), frame,
                                              float(result.toNumber()));
                continue;
            }
            for (int oi = 0; oi < runtime->definition.outputs.size(); ++oi) {
                if (oi >= runtime->outputIndices.size())
                    break;
                const QJSValue value = result.property(runtime->definition.outputs.at(oi).key);
                if (value.isNumber())
                    m_store->setSampleAtFrame(runtime->outputIndices.at(oi), frame,
                                              float(value.toNumber()));
            }
        }
    }
}
