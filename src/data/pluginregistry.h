#pragma once

#include <QJSValue>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include "velix/velixprocessor.h"
#include "velix/velixprotocol.h"

class QJSEngine;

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

// 给 function 脚本的引擎装上全局对象 plugins：plugins.create(类型, 参数) / plugins.list()
void installScriptBridge(QJSEngine *engine);

} // namespace PluginRegistry

// plugins.create 返回的对象：process(数组) → 数组、reset()。由 JS 引擎管(没人引用了就删)
class ScriptProcessor : public QObject
{
    Q_OBJECT

public:
    ScriptProcessor(QJSEngine *engine, VelixProcessor *processor);
    ~ScriptProcessor() override;
    Q_INVOKABLE QJSValue process(const QJSValue &inputs);
    Q_INVOKABLE void reset();

private:
    QJSEngine *m_engine;
    VelixProcessor *m_processor;
};

class ScriptPlugins : public QObject
{
    Q_OBJECT

public:
    explicit ScriptPlugins(QJSEngine *engine) : m_engine(engine) {}
    Q_INVOKABLE QJSValue create(const QString &type, const QJSValue &params = QJSValue());
    Q_INVOKABLE QStringList list() const;

private:
    QJSEngine *m_engine;
};
