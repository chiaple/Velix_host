#include "ui/sidebar.h"

#include <QLabel>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"

namespace {

constexpr int kExpandedMinWidth = 320;  // 五个标签都要放得下(命令行的按钮太窄会自己分两行)
constexpr int kStripWidth = 32;  // 收起后窄边的宽度

} // namespace

SideBar::SideBar(ChannelPanel *channels, ConsolePanel *console, CommandPanel *commands, FlowPanel *flows,
                 FilePanel *files, QWidget *parent)
    : QWidget(parent)
    , m_tabs(new QTabWidget(this))
    , m_strip(new QWidget(this))
    , m_stripBadge(new QLabel(this))
{
    m_tabs->setObjectName(QStringLiteral("sidebarTabs"));  // 样式表里给侧边栏的标签收窄一点，五个才放得下
    // addTab 会把面板的父对象改成标签页控件，面板跟着侧边栏一起显示、一起销毁
    m_tabs->addTab(channels, tr("通道"));
    m_tabs->addTab(console, tr("命令行"));
    m_tabs->addTab(commands, tr("指令"));
    m_tabs->addTab(flows, tr("自动化"));
    m_tabs->addTab(files, tr("文件"));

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

    // 标签栏右边的 »：收起
    auto *collapse = new QToolButton(this);
    collapse->setObjectName(QStringLiteral("sidebarToggle"));
    collapse->setText(QStringLiteral("»"));
    collapse->setToolTip(tr("收起侧边栏，工作台占满整个窗口"));
    connect(collapse, &QToolButton::clicked, this, [this] { setCollapsed(true); });
    m_tabs->setCornerWidget(collapse, Qt::TopRightCorner);

    // 收起后的窄边：最上面一个 «，下面是未读数
    auto *expand = new QToolButton(m_strip);
    expand->setObjectName(QStringLiteral("sidebarToggle"));
    expand->setText(QStringLiteral("«"));
    expand->setToolTip(tr("展开侧边栏(通道、命令行、指令、流程、文件)"));
    connect(expand, &QToolButton::clicked, this, [this] { setCollapsed(false); });

    m_stripBadge->setProperty("role", "unreadBadge");
    m_stripBadge->setAlignment(Qt::AlignCenter);
    m_stripBadge->setToolTip(tr("设备回复还没看，点 « 展开"));

    auto *stripLayout = new QVBoxLayout(m_strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    stripLayout->setSpacing(6);
    stripLayout->addWidget(expand, 0, Qt::AlignHCenter);
    stripLayout->addWidget(m_stripBadge, 0, Qt::AlignHCenter);
    stripLayout->addStretch();
    m_strip->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_tabs);
    layout->addWidget(m_strip);

    setMinimumWidth(kExpandedMinWidth);
    refreshTabTexts();
}

void SideBar::setCollapsed(bool collapsed)
{
    if (collapsed == m_collapsed)
        return;
    m_collapsed = collapsed;
    m_tabs->setVisible(!collapsed);
    m_strip->setVisible(collapsed);

    // 收起时最宽最窄都是窄边那么宽，分隔条就只能给它这么多，剩下的全给工作台。
    // QWIDGETSIZE_MAX 是 Qt 规定的"不限制"
    setMinimumWidth(collapsed ? kStripWidth : kExpandedMinWidth);
    setMaximumWidth(collapsed ? kStripWidth : QWIDGETSIZE_MAX);

    if (isConsoleVisible())
        markRead();  // 展开时正好停在命令行：都看到了
    emit collapsedChanged(collapsed);
}

void SideBar::setLeftCornerWidget(QWidget *widget)
{
    m_tabs->setCornerWidget(widget, Qt::TopLeftCorner);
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
    setCollapsed(false);
}

bool SideBar::isConsoleVisible() const
{
    return !m_collapsed && m_tabs->currentIndex() == ConsoleTab;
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
    m_stripBadge->setText(unread);
    m_stripBadge->setVisible(m_unread > 0);
}
