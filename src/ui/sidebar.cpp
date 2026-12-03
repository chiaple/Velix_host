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

#include "data/appplugin.h"
#include "data/channelstore.h"
#include "ui/agentpanel.h"
#include "ui/apppluginhost.h"
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/theme.h"

#include <QHBoxLayout>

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
    m_tabs->setUsesScrollButtons(true);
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

    // 标签栏右上角：扩展市场入口 + 收起 »
    auto *marketBtn = new QToolButton(this);
    marketBtn->setObjectName(QStringLiteral("sidebarMarketButton"));
    marketBtn->setAutoRaise(true);
    marketBtn->setText(QStringLiteral("⊞"));
    marketBtn->setToolTip(tr("打开插件市场与扩展管理（资料查询、校验计算、进制换算等）"));
    connect(marketBtn, &QToolButton::clicked, this, &SideBar::openMarketplaceRequested);

    auto *collapse = new QToolButton(this);
    collapse->setObjectName(QStringLiteral("sidebarToggle"));
    collapse->setAutoRaise(true);
    Theme::setButtonIcon(collapse, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    collapse->setToolTip(tr("收起侧边栏，工作台占满整个窗口"));
    connect(collapse, &QToolButton::clicked, this, [this] { setCollapsed(true); });

    auto *rightCorner = new QWidget(this);
    auto *cornerLayout = new QHBoxLayout(rightCorner);
    cornerLayout->setContentsMargins(0, 0, 2, 0);
    cornerLayout->setSpacing(2);
    cornerLayout->addWidget(marketBtn);
    cornerLayout->addWidget(collapse);
    m_tabs->setCornerWidget(rightCorner, Qt::TopRightCorner);

    connect(m_tabs, &QTabWidget::currentChanged, this, &SideBar::ensurePluginTabLoaded);
    connect(m_tabs, &QTabWidget::currentChanged, this, &SideBar::currentAppPluginChanged);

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
    emit currentAppPluginChanged();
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

void SideBar::syncAppPlugins(AppPluginStore *store, ChannelStore *channels)
{
    m_pluginStore = store;
    m_pluginChannels = channels;

    QString activePluginId;
    const int curIdx = m_tabs->currentIndex();
    if (curIdx >= kBuiltinTabCount) {
        const int slotIdx = curIdx - kBuiltinTabCount;
        if (slotIdx >= 0 && slotIdx < m_pluginSlots.size())
            activePluginId = m_pluginSlots.at(slotIdx).id;
    }

    QList<AppPlugin> enabledPlugins;
    if (store) {
        for (const AppPlugin &p : store->installed()) {
            if (p.enabled)
                enabledPlugins.append(p);
        }
        enabledPlugins.append(store->provided());  // 扩展提供的面板排在插件后面
    }

    QMap<QString, AppPlugin> enabledMap;
    for (const AppPlugin &p : enabledPlugins)
        enabledMap.insert(p.id, p);

    // 先移除已卸载或已停用的插件标签（从后往前删除以保持索引准确）
    for (int i = m_pluginSlots.size() - 1; i >= 0; --i) {
        const PluginTabSlot slot = m_pluginSlots.at(i);
        if (!enabledMap.contains(slot.id)) {
            const int tabIdx = kBuiltinTabCount + i;
            if (tabIdx < m_tabs->count())
                m_tabs->removeTab(tabIdx);
            if (slot.placeholder)
                slot.placeholder->deleteLater();
            m_pluginSlots.removeAt(i);
        } else {
            const AppPlugin &updated = enabledMap.value(slot.id);
            const int tabIdx = kBuiltinTabCount + i;
            m_tabs->setTabText(tabIdx, updated.tabTitle());
            m_tabs->setTabToolTip(tabIdx, updated.name + QStringLiteral("\n") + updated.description);
            // 内容变了(扩展重新加载、插件更新)：已经打开的页面重新载入
            if (slot.host && (slot.host->plugin().toManifestJson() != updated.toManifestJson()
                              || slot.host->plugin().html != updated.html))
                slot.host->reloadPlugin(updated);
        }
    }

    // 追加新启用/新安装的插件标签（初始仅放轻量占位容器，点开时懒加载真实 WebView 沙盒）
    for (const AppPlugin &p : enabledPlugins) {
        bool exists = false;
        for (const PluginTabSlot &slot : std::as_const(m_pluginSlots)) {
            if (slot.id == p.id) {
                exists = true;
                break;
            }
        }
        if (exists)
            continue;
        auto *placeholder = new QWidget(m_tabs);
        auto *phLayout = new QVBoxLayout(placeholder);
        phLayout->setContentsMargins(0, 0, 0, 0);
        phLayout->setSpacing(0);
        const int idx = m_tabs->addTab(placeholder, p.tabTitle());
        m_tabs->setTabToolTip(idx, p.name + QStringLiteral("\n") + p.description);
        m_tabs->tabBar()->setTabVisible(idx, false);  // 入口在工具栏右上角
        m_pluginSlots.append(PluginTabSlot{p.id, placeholder, nullptr});
    }

    if (!activePluginId.isEmpty())
        switchToAppPlugin(activePluginId);
    emit appPluginsChanged();
    emit currentAppPluginChanged();
}

void SideBar::toggleAppPlugin(const QString &pluginId)
{
    if (currentAppPlugin() == pluginId)
        setCollapsed(true);
    else
        switchToAppPlugin(pluginId);
}

QStringList SideBar::appPluginIds() const
{
    QStringList ids;
    for (const PluginTabSlot &slot : m_pluginSlots)
        ids.append(slot.id);
    return ids;
}

QString SideBar::currentAppPlugin() const
{
    const int slotIdx = m_tabs->currentIndex() - kBuiltinTabCount;
    if (m_collapsed || slotIdx < 0 || slotIdx >= m_pluginSlots.size())
        return {};
    return m_pluginSlots.at(slotIdx).id;
}

bool SideBar::switchToAppPlugin(const QString &pluginId)
{
    for (int i = 0; i < m_pluginSlots.size(); ++i) {
        if (m_pluginSlots.at(i).id == pluginId) {
            const int tabIdx = kBuiltinTabCount + i;
            if (m_collapsed)
                setCollapsed(false);
            m_tabs->setCurrentIndex(tabIdx);
            ensurePluginTabLoaded(tabIdx);
            return true;
        }
    }
    return false;
}

void SideBar::ensurePluginTabLoaded(int tabIndex)
{
    if (!m_pluginStore || tabIndex < kBuiltinTabCount)
        return;
    const int slotIdx = tabIndex - kBuiltinTabCount;
    if (slotIdx < 0 || slotIdx >= m_pluginSlots.size())
        return;
    PluginTabSlot &slot = m_pluginSlots[slotIdx];
    if (slot.host || !slot.placeholder)
        return;
    const auto plugin = m_pluginStore->find(slot.id);
    if (!plugin)
        return;

    auto *host = new AppPluginHostWidget(*plugin, m_pluginStore, m_pluginChannels, slot.placeholder);
    connect(host, &AppPluginHostWidget::commandRequested, this, &SideBar::pluginCommandRequested);
    connect(host, &AppPluginHostWidget::openMarketplaceRequested, this, &SideBar::openMarketplaceRequested);
    if (slot.placeholder->layout())
        slot.placeholder->layout()->addWidget(host);
    slot.host = host;
}
