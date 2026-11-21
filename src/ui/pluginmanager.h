#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

class QPluginLoader;
class VelixTilePlugin;

// 找插件、加载插件：启动时扫一遍插件文件夹(数据文件夹里的 plugins、程序旁边的 plugins，
// 还有环境变量 VELIX_PLUGIN_PATH 写的)，接口版本对得上的控件插件记下来。
// 加载不了的(Qt 版本 / 编译器不一样、不是插件、接口版本不对、类型名重复)只记原因，不影响程序
class PluginManager : public QObject
{
    Q_OBJECT

public:
    explicit PluginManager(QObject *parent = nullptr);
    ~PluginManager() override;

    static QStringList defaultFolders();
    void load(const QStringList &folders);

    const QList<VelixTilePlugin *> &tilePlugins() const { return m_tiles; }
    VelixTilePlugin *tilePlugin(const QString &type) const;
    QStringList loaded() const { return m_loaded; }  // 「LED(插件例子)  …/libled.so」
    QStringList errors() const { return m_errors; }

private:
    QList<QPluginLoader *> m_loaders;
    QList<VelixTilePlugin *> m_tiles;
    QStringList m_loaded;
    QStringList m_errors;
};
