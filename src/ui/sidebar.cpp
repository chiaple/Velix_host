#include "ui/sidebar.h"

#include <QTabWidget>
#include <QVBoxLayout>

#include "ui/channelpanel.h"
#include "ui/consolepanel.h"

SideBar::SideBar(ChannelPanel *channels, ConsolePanel *console, QWidget *parent)
    : QWidget(parent)
    , m_tabs(new QTabWidget(this))
{
    // addTab 会把面板的父对象改成标签页控件，面板跟着侧边栏一起显示、一起销毁
    m_tabs->addTab(channels, tr("通道"));
    m_tabs->addTab(console, tr("命令行"));

    // 通道数写在标签上，跟原来面板标题里的"通道 7"一样
    connect(channels, &ChannelPanel::countChanged, this, [this](int count) {
        m_channelCount = count;
        refreshTabTexts();
    });
    // 切到命令行就算看过了
    connect(m_tabs, &QTabWidget::currentChanged, this, [this] {
        if (isConsoleVisible())
            markRead();
    });

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_tabs);

    setMinimumWidth(240);
    refreshTabTexts();
}

int SideBar::currentTab() const
{
    return m_tabs->currentIndex();
}

void SideBar::setCurrentTab(int tab)
{
    m_tabs->setCurrentIndex(qBound(0, tab, m_tabs->count() - 1));
}

void SideBar::showConsole()
{
    setCurrentTab(ConsoleTab);
}

bool SideBar::isConsoleVisible() const
{
    return m_tabs->currentIndex() == ConsoleTab;
}

void SideBar::noteReceived(const QString &line)
{
    if (isConsoleVisible())
        return;
    ++m_unread;
    refreshTabTexts();
    emit unreadChanged(m_unread, line);
}

void SideBar::markRead()
{
    if (m_unread == 0)
        return;
    m_unread = 0;
    refreshTabTexts();
    emit unreadChanged(0, QString());
}

void SideBar::refreshTabTexts()
{
    m_tabs->setTabText(ChannelsTab, m_channelCount > 0 ? tr("通道 %1").arg(m_channelCount) : tr("通道"));
    const QString unread = m_unread > 99 ? QStringLiteral("99+") : QString::number(m_unread);
    m_tabs->setTabText(ConsoleTab, m_unread > 0 ? tr("命令行 (%1)").arg(unread) : tr("命令行"));
    m_tabs->setTabToolTip(ConsoleTab, m_unread > 0 ? tr("有 %1 条设备回复还没看").arg(m_unread) : QString());
}
