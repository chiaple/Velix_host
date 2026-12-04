#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

class QPluginLoader;
class VelixTilePlugin;

// 找插件、加载插件：启动时扫一遍插件文件夹(数据文件夹里的 plugins、程序旁边的 plugins，
// 还有环境变量 VELIX_PLUGIN_PATH 写的)，接口版本对得上的控件插件记下来。
// 加载不了的(Qt 版本 / 编译器不一样、不是插件、接口版本不对、类型名重复)只记原因，不影响程序。
// 加载时、运行时在插件里崩溃由 PluginCrashGuard 记下来，下次启动时提示停用
class PluginManager : public QObject
{
    Q_OBJECT

public:
    explicit PluginManager(QObject *parent = nullptr);
    ~PluginManager() override;

    static QStringList defaultFolders();  // 第一个是安装插件的文件夹
    // 开发者模式：另外直接加载开发文件夹(插件的编译目录)里的库，不用打包安装。
    // 开发文件夹先加载：跟装好的插件类型名相同时用正在开发的版本
    static bool developerMode();
    static void setDeveloperMode(bool on);
    static QStringList developerFolders();
    static void setDeveloperFolders(const QStringList &folders);
    // 启动时加载哪些文件夹：开发者模式开着时是开发文件夹 + defaultFolders
    static QStringList loadFolders();
    // 用户停用的插件(本机路径，存在设置里)：插件崩溃后用户选了「停用此插件」的
    static QStringList disabledPlugins();
    static void setDisabledPlugins(const QStringList &paths);

    void setDisabled(const QStringList &paths) { m_disabled = paths; }
    void load(const QStringList &folders);

    const QList<VelixTilePlugin *> &tilePlugins() const { return m_tiles; }
    VelixTilePlugin *tilePlugin(const QString &type) const;
    QStringList loaded() const { return m_loaded; }  // 「LED(插件例子)  …/libled.so」
    QStringList errors() const { return m_errors; }
    QStringList skipped() const { return m_skipped; }  // 停用了、这次没加载的

private:
    QList<QPluginLoader *> m_loaders;
    QList<VelixTilePlugin *> m_tiles;
    QStringList m_loaded;
    QStringList m_errors;
    QStringList m_disabled;
    QStringList m_skipped;
};
