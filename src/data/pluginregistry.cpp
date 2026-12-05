#include "data/pluginregistry.h"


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

} // namespace PluginRegistry
