#pragma once

#include <QWidget>

class QTabWidget;
class ChannelPanel;
class ConsolePanel;

// 右侧边栏：「通道」「命令行」两个标签页竖着放，左边的工作台就能占满整个高度。
//
// 停在「通道」标签时，设备发来的文字照样进命令行，只是看不见。所以记一个未读条数：
// 显示在「命令行」标签上，同时发 unreadChanged，主窗口在状态栏显示最新一条
class SideBar : public QWidget
{
    Q_OBJECT

public:
    enum Tab { ChannelsTab = 0, ConsoleTab = 1 };

    SideBar(ChannelPanel *channels, ConsolePanel *console, QWidget *parent = nullptr);

    int currentTab() const;
    void setCurrentTab(int tab);
    void showConsole();  // 切到命令行，状态栏里点最新回复时用

    // 设备发来一行文字。命令行正看着就不管，看不见就记成未读
    void noteReceived(const QString &line);

signals:
    void unreadChanged(int count, const QString &lastLine);  // count 为 0 表示都看过了

private:
    bool isConsoleVisible() const;
    void markRead();
    void refreshTabTexts();

    QTabWidget *m_tabs;
    int m_channelCount = 0;
    int m_unread = 0;
};
