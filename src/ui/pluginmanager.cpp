#include "ui/pluginmanager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QPluginLoader>
#include <QSettings>
#include <QStandardPaths>

#include "data/plugincrashguard.h"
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

bool PluginManager::developerMode()
{
    return QSettings().value(QStringLiteral("plugins/developerMode"), false).toBool();
}

void PluginManager::setDeveloperMode(bool on)
{
    QSettings().setValue(QStringLiteral("plugins/developerMode"), on);
}

QStringList PluginManager::developerFolders()
{
    return QSettings().value(QStringLiteral("plugins/developerFolders")).toStringList();
}

void PluginManager::setDeveloperFolders(const QStringList &folders)
{
    QSettings settings;
    if (folders.isEmpty())
        settings.remove(QStringLiteral("plugins/developerFolders"));
    else
        settings.setValue(QStringLiteral("plugins/developerFolders"), folders);
}

QStringList PluginManager::loadFolders()
{
    QStringList folders = developerMode() ? developerFolders() : QStringList();
    folders += defaultFolders();
    folders.removeDuplicates();
    return folders;
}

QStringList PluginManager::disabledPlugins()
{
    return QSettings().value(QStringLiteral("plugins/disabled")).toStringList();
}

void PluginManager::setDisabledPlugins(const QStringList &paths)
{
    QSettings settings;
    if (paths.isEmpty())
        settings.remove(QStringLiteral("plugins/disabled"));
    else
        settings.setValue(QStringLiteral("plugins/disabled"), paths);
}

void PluginManager::load(const QStringList &folders)
{
    for (const QString &folder : folders) {
        const QDir dir(folder);
        if (!dir.exists())
            continue;
        // 直接放在文件夹里的库，和安装包装进来的(每个插件一个子文件夹；. 开头的是等待重启的，不加载)
        QFileInfoList candidates = dir.entryInfoList(QDir::Files, QDir::Name);
        for (const QString &sub : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            if (!sub.startsWith(QLatin1Char('.')))
                candidates += QDir(dir.filePath(sub)).entryInfoList(QDir::Files, QDir::Name);
        }
        for (const QFileInfo &file : std::as_const(candidates)) {
            if (!QLibrary::isLibrary(file.fileName()))
                continue;
            const QString path = QDir::toNativeSeparators(file.absoluteFilePath());
            if (m_disabled.contains(path)) {
                m_skipped << path;
                continue;
            }
            auto *loader = new QPluginLoader(file.absoluteFilePath());
            // 加载时崩溃(插件的初始化代码出错)：下次启动看到标记还在，就知道是这个插件
            PluginCrashGuard::beginLoading(path);
            QObject *instance = loader->instance();
            PluginCrashGuard::endLoading();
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
            // 登记这个库：运行时崩溃在它里面能认出来
            PluginCrashGuard::registerModule(path, reinterpret_cast<const void *>(
                                                       QLibrary(file.absoluteFilePath()).resolve("qt_plugin_instance")));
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
