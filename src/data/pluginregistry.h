#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "velix/velixprocessor.h"
#include "velix/velixprotocol.h"

// 加载进来的协议插件和信号处理插件(控件插件归界面那边的 PluginManager)。
// PluginManager 启动时登记一次，之后只读：后台线程(function 在后台算)读也不用加锁。
// 插件对象由 QPluginLoader 管，程序退出前一直在
namespace PluginRegistry {

void registerProtocol(const VelixProtocolPlugin *plugin);
void registerProcessor(const VelixProcessorPlugin *plugin);
void clear();  // 测试用

QList<const VelixProtocolPlugin *> protocols();
const VelixProtocolPlugin *protocol(const QString &type);
QList<const VelixProcessorPlugin *> processors();
const VelixProcessorPlugin *processor(const QString &type);

} // namespace PluginRegistry
