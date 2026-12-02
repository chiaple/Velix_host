#include "ui/sidebar.h"

#include <QGuiApplication>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/agentpanel.h"
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/theme.h"

namespace {

constexpr int kExpandedMinWidth = 340;  // 五个标签都要放得下
constexpr int kStripWidth = 32;  // 收起后窄边的宽度
constexpr int kAiIconSize = 18;

// 四角星(闪光)：中心 c，半径 r，四个尖角之间向内收的弧线
QPainterPath sparkle(QPointF c, qreal r)
{
    QPainterPath path;
    const qreal k = r * 0.18;  // 收腰的程度：越小越尖
    path.moveTo(c.x(), c.y() - r);
    path.quadTo(c.x() + k, c.y() - k, c.x() + r, c.y());
    path.quadTo(c.x() + k, c.y() + k, c.x(), c.y() + r);
    path.quadTo(c.x() - k, c.y() + k, c.x() - r, c.y());
    path.quadTo(c.x() - k, c.y() - k, c.x(), c.y() - r);
    return path;
}

// 「AI」标签的彩色图标：一大一小两个闪光，蓝 → 紫 → 粉渐变。颜色取主题色，夜间 / 白天各用各的
QIcon aiIcon()
{
    const qreal dpr = qMax<qreal>(2.0, qApp ? qApp->devicePixelRatio() : 1.0);
    QPixmap pixmap(QSize(kAiIconSize, kAiIconSize) * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    // 左下蓝 → 右上粉：大闪光偏蓝紫，右上的小闪光偏粉
    QLinearGradient gradient(QPointF(1, kAiIconSize - 1), QPointF(kAiIconSize - 1, 1));
    gradient.setColorAt(0.0, Theme::color(QStringLiteral("logBlue")));
    gradient.setColorAt(0.55, Theme::color(QStringLiteral("logPurple")));
    gradient.setColorAt(1.0, Theme::color(QStringLiteral("logPink")));
    QPainterPath path = sparkle(QPointF(7.5, 10.5), 7.0);
    path.addPath(sparkle(QPointF(14.5, 4.0), 3.2));
    painter.fillPath(path, gradient);
    return QIcon(pixmap);
}


} // namespace

SideBar::SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
                 AgentPanel *agent, QWidget *parent)
    : QWidget(parent)
    , m_tabs(new QTabWidget(this))
    , m_strip(new QWidget(this))
{
    m_tabs->setObjectName(QStringLiteral("sidebarTabs"));  // 样式表里给侧边栏的标签收窄一点
    // addTab 会把面板的父对象改成标签页控件，面板跟着侧边栏一起显示、一起销毁
    m_tabs->addTab(channels, tr("通道"));
    m_tabs->addTab(commands, tr("指令"));
    m_tabs->addTab(flows, tr("自动化"));
    m_tabs->addTab(files, tr("文件"));
    if (agent) {
        // AI 标签只放一个彩色图标，悬停显示名字；主题变了重画(颜色跟着主题走)
        const int index = m_tabs->addTab(agent, aiIcon(), QString());
        m_tabs->setTabToolTip(index, tr("AI 助手"));
        m_tabs->tabBar()->setIconSize(QSize(kAiIconSize, kAiIconSize));
        connect(Theme::notifier(), &Theme::Notifier::changed, this,
                [this, index] { m_tabs->setTabIcon(index, aiIcon()); });
    }

    // 通道数写在标签上，跟原来面板标题里的"通道 7"一样
    connect(channels, &ChannelPanel::countChanged, this, [this](int count) {
        m_tabs->setTabText(ChannelsTab, count > 0 ? tr("通道 %1").arg(count) : tr("通道"));
    });

    // 标签栏右边的 »：收起
    auto *collapse = new QToolButton(this);
    collapse->setObjectName(QStringLiteral("sidebarToggle"));
    collapse->setAutoRaise(true);
    Theme::setButtonIcon(collapse, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    collapse->setToolTip(tr("收起侧边栏，工作台占满整个窗口"));
    connect(collapse, &QToolButton::clicked, this, [this] { setCollapsed(true); });
    m_tabs->setCornerWidget(collapse, Qt::TopRightCorner);

    // 收起后的窄边：最上面一个 «
    auto *expand = new QToolButton(m_strip);
    expand->setObjectName(QStringLiteral("sidebarToggle"));
    expand->setAutoRaise(true);
    Theme::setButtonIcon(expand, QStringLiteral("chevrons-left"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    expand->setToolTip(tr("展开侧边栏(通道、指令、自动化、文件、AI)"));
    connect(expand, &QToolButton::clicked, this, [this] { setCollapsed(false); });

    auto *stripLayout = new QVBoxLayout(m_strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    stripLayout->setSpacing(6);
    stripLayout->addWidget(expand, 0, Qt::AlignHCenter);
    stripLayout->addStretch();
    m_strip->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_tabs);
    layout->addWidget(m_strip);

    setMinimumWidth(kExpandedMinWidth);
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
