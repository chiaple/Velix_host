#pragma once

#include <QFrame>
#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <optional>

#include "data/appplugin.h"

class QAbstractButton;
class QHBoxLayout;
class QLabel;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
class AgentPanel;
class AppPluginHostWidget;
class ChannelPanel;
class ChannelStore;
class CommandPanel;
class FilePanel;
class FlowPanel;

// 右侧边栏：「通道」「指令」「自动化」「文件」「AI」与扩展面板。
// 顶部不再放挤成一排的横向标签，而是改为「当前面板标题 + 宽屏展开 + 收起 »」单行头部，
// 所有切换入口统一交给最右侧极窄的 ActivityBar。
class SideBar : public QWidget
{
    Q_OBJECT

public:
    enum Tab { ChannelsTab = 0, CommandsTab = 1, FlowsTab = 2, FilesTab = 3, AiTab = 4 };

    SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
            AgentPanel *agent = nullptr, QWidget *parent = nullptr);

    int currentTab() const;
    void setCurrentTab(int tab);
    int lastBuiltinTab() const { return m_lastBuiltinTab; }
    int channelCount() const { return m_channelCount; }

    bool isCollapsed() const { return m_collapsed; }
    void setCollapsed(bool collapsed);

    // 标题栏最左边放一个外部控件(主窗口放"展开工作台"的 »)
    void setLeftCornerWidget(QWidget *widget);

    // 侧边栏应用插件与扩展面板（懒加载挂载在内置页之后，互不干扰）
    void syncAppPlugins(AppPluginStore *store, ChannelStore *channels);
    bool switchToAppPlugin(const QString &pluginId);
    void toggleAppPlugin(const QString &pluginId);
    QStringList appPluginIds() const;
    QString currentAppPlugin() const;
    bool isPluginInMain(const QString &pluginId) const;
    std::optional<AppPlugin> pluginMeta(const QString &pluginId) const;

    // 宽屏扩展停靠到主工作区 / 停靠回侧边栏（保留原 AppPluginHostWidget 实例与状态）
    AppPluginHostWidget *takeAppPluginWidget(const QString &pluginId);
    void returnAppPluginWidget(const QString &pluginId, AppPluginHostWidget *widget);

signals:
    void collapsedChanged(bool collapsed);
    void currentTabChanged(int index);
    void channelCountChanged(int count);
    void appPluginsChanged();        // 面板列表变了(装上、卸载、停用、扩展重新加载)
    void currentAppPluginChanged();  // 当前激活面板或收起状态变了
    void openMarketplaceRequested();
    void pluginCommandRequested(const QByteArray &data);
    void openInMainRequested(const QString &pluginId);
    void dockBackRequested(const QString &pluginId);
    void appPluginRemoved(const QString &pluginId);

private:
    static constexpr int kBuiltinTabCount = 5;

    struct PluginSlot
    {
        QString id;
        QString title;
        QWidget *placeholder = nullptr;
        QWidget *inMainNotice = nullptr;
        QLabel *inMainLabel = nullptr;
        AppPluginHostWidget *host = nullptr;
        bool inMain = false;
    };

    void ensurePluginTabLoaded(int stackIndex);
    void updateHeader();
    int slotIndexOf(const QString &pluginId) const;

    QFrame *m_header = nullptr;
    QHBoxLayout *m_leftCornerSlot = nullptr;
    QLabel *m_titleLabel = nullptr;
    QToolButton *m_expandMainBtn = nullptr;
    QToolButton *m_collapseBtn = nullptr;
    QStackedWidget *m_stack = nullptr;

    bool m_collapsed = false;
    bool m_hasAgent = false;
    int m_channelCount = 0;
    int m_lastBuiltinTab = ChannelsTab;
    AppPluginStore *m_pluginStore = nullptr;
    ChannelStore *m_pluginChannels = nullptr;
    QList<PluginSlot> m_pluginSlots;
};

// 极窄垂直活动栏（VS Code Activity Bar）：
//   顶部：通道 / 指令 / 自动化 / 文件 / AI 五个内置图标（再点一次激活项收起侧栏）
//   中部：扩展面板图标（最多固定 6 个，超出收入「⋯」更多菜单；右键支持主工作区宽屏打开）
//   底部：扩展市场、设置
class ActivityBar : public QFrame
{
    Q_OBJECT

public:
    explicit ActivityBar(QWidget *parent = nullptr);

    void syncFromSideBar(const SideBar *sideBar,
                         const QStringList &mainStagePluginIds,
                         const QString &activeMainPluginId);
    QToolButton *settingsButton() const { return m_settingsBtn; }

signals:
    void builtinTabClicked(int tab);
    void pluginActivated(const QString &pluginId);
    void openPluginInMainRequested(const QString &pluginId);
    void openPluginInSidebarRequested(const QString &pluginId);
    void marketplaceRequested();
    void settingsRequested();

private:
    static constexpr int kMaxVisiblePlugins = 6;

    struct PluginButtonEntry
    {
        QString id;
        QToolButton *button = nullptr;
    };

    void rebuildPluginButtons(const SideBar *sideBar, const QStringList &mainStagePluginIds);
    void showOverflowMenu();

    QList<QToolButton *> m_builtinBtns;
    QFrame *m_pluginDivider = nullptr;
    QWidget *m_pluginContainer = nullptr;
    QVBoxLayout *m_pluginLayout = nullptr;
    QList<PluginButtonEntry> m_pluginBtns;
    QStringList m_lastPluginSignatures;
    QStringList m_overflowPluginIds;
    QToolButton *m_moreBtn = nullptr;
    QToolButton *m_marketBtn = nullptr;
    QToolButton *m_settingsBtn = nullptr;
    const SideBar *m_lastSideBar = nullptr;
};
