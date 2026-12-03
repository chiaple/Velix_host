#pragma once

#include <QList>
#include <QWidget>

class QTabWidget;
class AgentPanel;
class AppPluginHostWidget;
class AppPluginStore;
class ChannelPanel;
class ChannelStore;
class CommandPanel;
class FilePanel;
class FlowPanel;

// 右侧边栏：「通道」「指令」「自动化」「文件」「AI」五个标签页竖着放，左边的工作台就能占满整个高度。
// 右上角 » 收起成一条窄边，工作台占满整个窗口；窄边上的 « 再展开。
// 命令行不在这里，在工作台上(命令行控件)。
// 插件、扩展的面板也显示在侧边栏里，但标签不在这里：入口在主窗口工具栏右上角(标签栏只到「AI」)，
// 面板页放在隐藏的标签里，切过去时标签栏上哪个都不选中
class SideBar : public QWidget
{
    Q_OBJECT

public:
    enum Tab { ChannelsTab = 0, CommandsTab = 1, FlowsTab = 2, FilesTab = 3, AiTab = 4 };

    SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
            AgentPanel *agent = nullptr, QWidget *parent = nullptr);

    int currentTab() const;
    void setCurrentTab(int tab);

    // 收起：只剩一条窄边。宽度由主窗口的分隔条管，这里只告诉它自己最宽、最窄多少
    bool isCollapsed() const { return m_collapsed; }
    void setCollapsed(bool collapsed);

    // 标签栏最左边放一个别人给的控件(主窗口放"展开工作台"的 »)
    void setLeftCornerWidget(QWidget *widget);

    // 侧边栏应用插件（懒加载挂载在内置标签 0..4 之后，互不干扰）
    void syncAppPlugins(AppPluginStore *store, ChannelStore *channels);
    bool switchToAppPlugin(const QString &pluginId);
    // 工具栏上的面板按钮：已经显示着这个面板时收起侧边栏，否则打开它(跟 VS Code 的活动栏一样)
    void toggleAppPlugin(const QString &pluginId);
    QStringList appPluginIds() const;
    // 侧边栏现在显示的面板(收起时、显示内置标签时是空的)
    QString currentAppPlugin() const;

signals:
    void collapsedChanged(bool collapsed);
    void appPluginsChanged();        // 面板列表变了(装上、卸载、停用、扩展重新加载)
    void currentAppPluginChanged();  // 显示的面板变了(切标签、收起、展开)
    void openMarketplaceRequested();
    void pluginCommandRequested(const QByteArray &data);

private:
    static constexpr int kBuiltinTabCount = 5;

    struct PluginTabSlot
    {
        QString id;
        QWidget *placeholder = nullptr;
        AppPluginHostWidget *host = nullptr;
    };

    void ensurePluginTabLoaded(int tabIndex);

    QTabWidget *m_tabs;
    QWidget *m_strip;       // 收起后剩下的窄边
    bool m_collapsed = false;
    AppPluginStore *m_pluginStore = nullptr;
    ChannelStore *m_pluginChannels = nullptr;
    QList<PluginTabSlot> m_pluginSlots;
};
