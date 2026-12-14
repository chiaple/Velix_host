#pragma once

#include <QFrame>
#include <QList>
#include <QPointer>
#include <QWidget>

class QAbstractButton;
class QHBoxLayout;
class QLabel;
class QStackedWidget;
class QToolButton;
class AgentPanel;
class ChannelPanel;
class CommandPanel;
class FilePanel;
class FlowPanel;

// 右侧边栏：「通道」「指令」「自动化」「文件」「AI」。
// 顶部只有一行当前面板标题，切换入口统一交给最右侧极窄的 ActivityBar。
class SideBar : public QWidget
{
    Q_OBJECT

public:
    enum Tab { ChannelsTab = 0, CommandsTab = 1, FlowsTab = 2, FilesTab = 3, AiTab = 4 };

    SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
            AgentPanel *agent = nullptr, QWidget *parent = nullptr);

    int currentTab() const;
    void setCurrentTab(int tab);
    int channelCount() const { return m_channelCount; }

    bool isCollapsed() const { return m_collapsed; }
    void setCollapsed(bool collapsed);

    // 标题栏最左边放一个外部控件(主窗口放"展开工作台"的 »)
    void setLeftCornerWidget(QWidget *widget);

signals:
    void collapsedChanged(bool collapsed);
    void currentTabChanged(int index);
    void channelCountChanged(int count);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateHeader();

    QFrame *m_header = nullptr;
    QHBoxLayout *m_leftCornerSlot = nullptr;
    QLabel *m_titleLabel = nullptr;
    QStackedWidget *m_stack = nullptr;
    QPointer<ChannelPanel> m_channels;
    QWidget *m_channelBar = nullptr;
    QWidget *m_aiBar = nullptr;

    bool m_collapsed = false;
    bool m_hasAgent = false;
    int m_channelCount = 0;
};

// 极窄垂直活动栏（VS Code Activity Bar）：
//   顶部：通道 / 指令 / 自动化 / 文件 / AI 五个内置图标（再点一次激活项收起侧栏）
//   底部：设置
class ActivityBar : public QFrame
{
    Q_OBJECT

public:
    explicit ActivityBar(QWidget *parent = nullptr);

    void syncFromSideBar(const SideBar *sideBar);
    QToolButton *settingsButton() const { return m_settingsBtn; }

signals:
    void builtinTabClicked(int tab);
    void settingsRequested();

private:
    QList<QToolButton *> m_builtinBtns;
    QToolButton *m_settingsBtn = nullptr;
};
