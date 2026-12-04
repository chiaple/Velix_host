#include "ui/pluginmanager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QPluginLoader>
#include <QStandardPaths>

#include "data/pluginregistry.h"
#include "velix/velixplugin.h"

PluginManager::PluginManager(QObject *parent)
    : QObject(parent)
{
}

PluginManager::~PluginManager()
{
    // 插件做的控件都删掉以后才能卸载(主窗口先关工作台再删这个)；不卸载也行，程序要退出了
    qDeleteAll(m_loaders);
}

QStringList PluginManager::defaultFolders()
{
    QStringList folders{QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("plugins")),
                        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))};
    const QString extra = qEnvironmentVariable("VELIX_PLUGIN_PATH");
    if (!extra.isEmpty())
        folders += extra.split(QDir::listSeparator(), Qt::SkipEmptyParts);
    folders.removeDuplicates();
    return folders;
}

void PluginManager::load(const QStringList &folders)
{
    for (const QString &folder : folders) {
        const QDir dir(folder);
        if (!dir.exists())
            continue;
        for (const QFileInfo &file : dir.entryInfoList(QDir::Files, QDir::Name)) {
            if (!QLibrary::isLibrary(file.fileName()))
                continue;
            auto *loader = new QPluginLoader(file.absoluteFilePath());
            QObject *instance = loader->instance();
            // 一个插件可以同时是控件、协议、信号处理里的一种或几种
            auto *tile = qobject_cast<VelixTilePlugin *>(instance);
            auto *protocol = qobject_cast<VelixProtocolPlugin *>(instance);
            auto *processor = qobject_cast<VelixProcessorPlugin *>(instance);
            QString problem;
            if (!instance)
                problem = loader->errorString();
            else if (!tile && !protocol && !processor)
                problem = tr("不是 Velix 插件(控件、协议、信号处理都不是)");
            else if (tile && (tile->apiVersion() < VELIX_PLUGIN_API_MIN_VERSION || tile->apiVersion() > VELIX_PLUGIN_API_VERSION))
                problem = tr("插件接口版本 %1，这个版本的上位机支持 %2 ~ %3")
                              .arg(tile->apiVersion()).arg(VELIX_PLUGIN_API_MIN_VERSION).arg(VELIX_PLUGIN_API_VERSION);
            else if (protocol && protocol->apiVersion() != VELIX_PROTOCOL_API_VERSION)
                problem = tr("协议插件接口版本 %1，这个版本的上位机要 %2").arg(protocol->apiVersion()).arg(VELIX_PROTOCOL_API_VERSION);
            else if (processor && processor->apiVersion() != VELIX_PROCESSOR_API_VERSION)
                problem = tr("信号处理插件接口版本 %1，这个版本的上位机要 %2").arg(processor->apiVersion()).arg(VELIX_PROCESSOR_API_VERSION);
            else if (tile && tilePlugin(tile->type()))
                problem = tr("类型名 %1 跟已经加载的插件重复").arg(tile->type());
            else if (protocol && PluginRegistry::protocol(protocol->type()))
                problem = tr("类型名 %1 跟已经加载的插件重复").arg(protocol->type());
            else if (processor && PluginRegistry::processor(processor->type()))
                problem = tr("类型名 %1 跟已经加载的插件重复").arg(processor->type());
            if (!problem.isEmpty()) {
                m_errors << tr("%1：%2").arg(QDir::toNativeSeparators(file.absoluteFilePath()), problem);
                loader->unload();
                delete loader;
                continue;
            }
            m_loaders << loader;
            QStringList kinds;
            if (tile) {
                m_tiles << tile;
                kinds << tr("控件「%1」").arg(tile->name());
            }
            if (protocol) {
                PluginRegistry::registerProtocol(protocol);
                kinds << tr("协议「%1」").arg(protocol->name());
            }
            if (processor) {
                PluginRegistry::registerProcessor(processor);
                kinds << tr("信号处理「%1」(plugins.create(\"%2\"))").arg(processor->name(), processor->type());
            }
            m_loaded << tr("%1  %2").arg(kinds.join(QStringLiteral("、")), QDir::toNativeSeparators(file.absoluteFilePath()));
        }
    }
}

VelixTilePlugin *PluginManager::tilePlugin(const QString &type) const
{
    for (VelixTilePlugin *plugin : m_tiles) {
        if (plugin->type() == type)
            return plugin;
    }
    return nullptr;
}
