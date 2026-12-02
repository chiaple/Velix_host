#pragma once

#include <QWidget>

class QTabWidget;
class AgentPanel;
class ChannelPanel;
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

signals:
    void collapsedChanged(bool collapsed);

private:
    QTabWidget *m_tabs;
    QWidget *m_strip;       // 收起后剩下的窄边
    bool m_collapsed = false;
};
