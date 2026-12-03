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
// 命令行不在这里，在工作台上(命令行控件)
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

signals:
    void collapsedChanged(bool collapsed);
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
