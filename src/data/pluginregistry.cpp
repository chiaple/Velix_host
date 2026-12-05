#include "data/pluginregistry.h"

#include <QCoreApplication>
#include <QJSEngine>
#include <QJsonValue>

namespace PluginRegistry {
namespace {

QList<const VelixProtocolPlugin *> &protocolList()
{
    static QList<const VelixProtocolPlugin *> list;
    return list;
}

QList<const VelixProcessorPlugin *> &processorList()
{
    static QList<const VelixProcessorPlugin *> list;
    return list;
}

} // namespace

void registerProtocol(const VelixProtocolPlugin *plugin)
{
    if (plugin && !protocol(plugin->type()))
        protocolList().append(plugin);
}

void registerProcessor(const VelixProcessorPlugin *plugin)
{
    if (plugin && !processor(plugin->type()))
        processorList().append(plugin);
}

void clear()
{
    protocolList().clear();
    processorList().clear();
}

QList<const VelixProtocolPlugin *> protocols()
{
    return protocolList();
}

const VelixProtocolPlugin *protocol(const QString &type)
{
    for (const VelixProtocolPlugin *plugin : protocolList()) {
        if (plugin->type() == type)
            return plugin;
    }
    return nullptr;
}

QList<const VelixProcessorPlugin *> processors()
{
    return processorList();
}

const VelixProcessorPlugin *processor(const QString &type)
{
    for (const VelixProcessorPlugin *plugin : processorList()) {
        if (plugin->type() == type)
            return plugin;
    }
    return nullptr;
}

void installScriptBridge(QJSEngine *engine)
{
    auto *plugins = new ScriptPlugins(engine);  // JavaScriptOwnership：引擎删掉时一起删
    engine->globalObject().setProperty(QStringLiteral("plugins"), engine->newQObject(plugins));
}

} // namespace PluginRegistry

ScriptProcessor::ScriptProcessor(QJSEngine *engine, VelixProcessor *processor)
    : m_engine(engine)
    , m_processor(processor)
{
}

ScriptProcessor::~ScriptProcessor()
{
    delete m_processor;
}

QJSValue ScriptProcessor::process(const QJSValue &inputs)
{
    QList<double> values;
    if (inputs.isArray()) {
        const int length = inputs.property(QStringLiteral("length")).toInt();
        values.reserve(length);
        for (int i = 0; i < length; ++i)
            values.append(inputs.property(quint32(i)).toNumber());
    } else if (inputs.isNumber()) {
        values.append(inputs.toNumber());
    }
    const QList<double> outputs = m_processor->process(values);
    QJSValue array = m_engine->newArray(quint32(outputs.size()));
    for (int i = 0; i < outputs.size(); ++i)
        array.setProperty(quint32(i), outputs.at(i));
    return array;
}

void ScriptProcessor::reset()
{
    m_processor->reset();
}

QJSValue ScriptPlugins::create(const QString &type, const QJSValue &params)
{
    const VelixProcessorPlugin *plugin = PluginRegistry::processor(type);
    if (!plugin) {
        m_engine->throwError(QJSValue::ReferenceError,
                             QCoreApplication::translate("PluginRegistry", "没有装信号处理插件「%1」(「设置」→「插件」看装了哪些)").arg(type));
        return {};
    }
    const QJsonObject json = params.isObject() ? QJsonValue::fromVariant(params.toVariant()).toObject() : QJsonObject();
    VelixProcessor *processor = plugin->create(json);
    if (!processor) {
        m_engine->throwError(QCoreApplication::translate("PluginRegistry", "信号处理插件「%1」没能新建处理器(参数不对？)").arg(type));
        return {};
    }
    return m_engine->newQObject(new ScriptProcessor(m_engine, processor));
}

QStringList ScriptPlugins::list() const
{
    QStringList types;
    for (const VelixProcessorPlugin *plugin : PluginRegistry::processors())
        types << plugin->type();
    return types;
}
