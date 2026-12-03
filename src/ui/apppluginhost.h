#pragma once

#include <QJsonObject>
#include <QVector>
#include <QWidget>

#include "data/appplugin.h"

class ChannelStore;
class QLineEdit;
class QTimer;
class QToolButton;
class WebViewHost;

// 侧边栏应用级插件沙盒宿主：
// - 每个插件拥有独立隔离的 WebViewHost 沙盒（独立持久 Cookie / 无痕会话 + 权限边界 + 域名白名单）；
// - 支持网页应用迷你导航栏（前进/后退/刷新/网址栏/手机桌面 UA 切换/清理沙盒 Cookie）；
// - 本地扩展仅在声明对应权限时才注入受限 window.velix JS SDK（绝不向第三方网页暴露硬件指令）。
class AppPluginHostWidget : public QWidget
{
    Q_OBJECT

public:
    AppPluginHostWidget(const AppPlugin &plugin,
                        AppPluginStore *store,
                        ChannelStore *channels,
                        QWidget *parent = nullptr);

    QString pluginId() const { return m_plugin.id; }
    const AppPlugin &plugin() const { return m_plugin; }
    void reloadPlugin(const AppPlugin &plugin);

signals:
    void commandRequested(const QByteArray &data);
    void openMarketplaceRequested();

private:
    bool hasPermission(const QString &perm) const;
    void loadCurrentPlugin();
    QString buildLocalBootstrap() const;
    void pushChannelsIfChanged(bool force = false);
    void pushTheme();
    void onBridgeMessage(const QJsonObject &message);
    void updateUaButtonUi();

    AppPlugin m_plugin;
    AppPluginStore *m_store = nullptr;
    ChannelStore *m_channels = nullptr;

    QWidget *m_navBar = nullptr;
    QLineEdit *m_urlEdit = nullptr;
    QToolButton *m_uaBtn = nullptr;
    WebViewHost *m_web = nullptr;

    QJsonObject m_state;
    QVector<double> m_lastValues;
    int m_lastChannelCount = -1;
    bool m_pageLoaded = false;
    QTimer *m_channelTimer = nullptr;
};
