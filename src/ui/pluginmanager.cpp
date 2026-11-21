#include "ui/pluginmanager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QPluginLoader>
#include <QStandardPaths>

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
            auto *tile = qobject_cast<VelixTilePlugin *>(instance);
            QString problem;
            if (!instance)
                problem = loader->errorString();
            else if (!tile)
                problem = tr("不是 Velix 控件插件");
            else if (tile->apiVersion() != VELIX_PLUGIN_API_VERSION)
                problem = tr("插件接口版本 %1，这个版本的上位机要 %2").arg(tile->apiVersion()).arg(VELIX_PLUGIN_API_VERSION);
            else if (tilePlugin(tile->type()))
                problem = tr("类型名 %1 跟已经加载的插件重复").arg(tile->type());
            if (!problem.isEmpty()) {
                m_errors << tr("%1：%2").arg(QDir::toNativeSeparators(file.absoluteFilePath()), problem);
                loader->unload();
                delete loader;
                continue;
            }
            m_loaders << loader;
            m_tiles << tile;
            m_loaded << tr("%1  %2").arg(tile->name(), QDir::toNativeSeparators(file.absoluteFilePath()));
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
