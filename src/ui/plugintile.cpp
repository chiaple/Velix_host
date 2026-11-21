#include "ui/plugintile.h"

#include <cmath>

#include "data/channelstore.h"
#include "ui/theme.h"
#include "velix/velixplugin.h"

// 插件看到的上位机：读数据中心、发命令(交给控件的 commandRequested，跟按钮控件发命令一样)、取主题颜色
class PluginHost : public VelixHost
{
public:
    PluginHost(ChannelStore *store, PluginTile *tile)
        : m_store(store), m_tile(tile)
    {
    }

    int channelCount() const override { return m_store->count(); }
    QString channelName(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).name : QString();
    }
    QString channelUnit(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).unit : QString();
    }
    QColor channelColor(int channel) const override
    {
        return valid(channel) ? m_store->channel(channel).color : QColor();
    }
    double latestValue(int channel) const override
    {
        return valid(channel) ? double(m_store->latestValue(channel)) : std::nan("");
    }
    int findChannel(const QString &name) const override { return m_store->findChannel(name); }
    void sendCommand(const QByteArray &data) override { emit m_tile->commandRequested(data); }
    QColor themeColor(const QString &name) const override { return Theme::color(name); }

private:
    bool valid(int channel) const { return channel >= 0 && channel < m_store->count(); }
    ChannelStore *m_store;
    PluginTile *m_tile;
};

PluginTile::PluginTile(const QString &title, VelixTilePlugin *plugin, ChannelStore *store, QWidget *parent)
    : Tile(title, parent), m_plugin(plugin), m_host(new PluginHost(store, this)), m_widget(plugin->createWidget(m_host, this))
{
    if (m_widget) {
        setContent(m_widget);
        if (m_widget->hasSettings())
            enableSettings();
    }
}

PluginTile::~PluginTile()
{
    delete m_widget;  // 先删插件的控件(它还拿着 host)，再删 host
    m_widget = nullptr;
    delete m_host;
}

QString PluginTile::typeName() const
{
    return typePrefix() + m_plugin->type();
}

QSize PluginTile::defaultGridSize() const
{
    return m_plugin->defaultGridSize();
}

QJsonObject PluginTile::saveSettings() const
{
    return m_widget ? m_widget->saveSettings() : QJsonObject();
}

void PluginTile::loadSettings(const QJsonObject &settings)
{
    if (m_widget)
        m_widget->loadSettings(settings);
}

void PluginTile::openSettings()
{
    if (m_widget)
        m_widget->openSettings();
}
