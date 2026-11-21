#pragma once

#include "ui/tile.h"

class ChannelStore;
class VelixTilePlugin;
class VelixTileWidget;
class PluginHost;

// 插件做的控件：标题栏、拖动、关闭这些跟内置控件一样，里面放插件的 VelixTileWidget。
// 存进布局的类型是「plugin:插件的类型名」，设置交给插件自己存
class PluginTile : public Tile
{
    Q_OBJECT

public:
    PluginTile(const QString &title, VelixTilePlugin *plugin, ChannelStore *store, QWidget *parent = nullptr);
    ~PluginTile() override;

    static QString typePrefix() { return QStringLiteral("plugin:"); }
    QString typeName() const override;
    QSize defaultGridSize() const override;
    VelixTileWidget *pluginWidget() const { return m_widget; }

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    VelixTilePlugin *m_plugin;
    PluginHost *m_host;
    VelixTileWidget *m_widget;
};
