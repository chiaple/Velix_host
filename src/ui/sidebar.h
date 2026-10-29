#pragma once

#include <QWidget>

class QLabel;
class QTabWidget;
class ChannelPanel;
class CommandPanel;
class ConsolePanel;
class FilePanel;
class FlowPanel;

// 右侧边栏：「通道」「命令行」「指令」「自动化」「文件」五个标签页竖着放，左边的工作台就能占满整个高度。
// 右上角 » 收起成一条窄边，工作台占满整个窗口；窄边上的 « 再展开。
//
// 停在「通道」标签或者收起来的时候，设备发来的文字照样进命令行，只是看不见。所以记一个未读条数：
// 显示在「命令行」标签上和窄边上，同时发 unreadChanged，主窗口在状态栏显示最新一条
class SideBar : public QWidget
{
    Q_OBJECT

public:
    enum Tab { ChannelsTab = 0, ConsoleTab = 1, CommandsTab = 2, FlowsTab = 3, FilesTab = 4 };

    SideBar(ChannelPanel *channels, ConsolePanel *console, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
            QWidget *parent = nullptr);

    int currentTab() const;
    void setCurrentTab(int tab);
    void showConsole();  // 展开并切到命令行，状态栏里点最新回复时用

    // 收起：只剩一条窄边。宽度由主窗口的分隔条管，这里只告诉它自己最宽、最窄多少
    bool isCollapsed() const { return m_collapsed; }
    void setCollapsed(bool collapsed);

    // 标签栏最左边放一个别人给的控件(主窗口放"展开工作台"的 »)
    void setLeftCornerWidget(QWidget *widget);

    // 设备发来一行文字。命令行正看着就不管，看不见就记成未读
    void noteReceived(const QString &line);

signals:
    void unreadChanged(int count, const QString &lastLine);  // count 为 0 表示都看过了
    void collapsedChanged(bool collapsed);

private:
    bool isConsoleVisible() const;
    void markRead();
    void refreshTabTexts();

    QTabWidget *m_tabs;
    QWidget *m_strip;       // 收起后剩下的窄边
    QLabel *m_stripBadge;   // 窄边上的未读数
    bool m_collapsed = false;
    int m_channelCount = 0;
    int m_unread = 0;
};
