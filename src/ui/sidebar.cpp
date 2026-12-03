#include "ui/sidebar.h"

#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "data/channelstore.h"
#include "ui/agentpanel.h"
#include "ui/apppluginhost.h"
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/theme.h"

namespace {

constexpr int kExpandedMinWidth = 280;
constexpr int kActivityBarWidth = 48;
constexpr int kActivityButtonSize = 38;
constexpr int kAiIconSize = 18;

QPainterPath sparkle(QPointF c, qreal r)
{
    QPainterPath path;
    const qreal k = r * 0.18;
    path.moveTo(c.x(), c.y() - r);
    path.quadTo(c.x() + k, c.y() - k, c.x() + r, c.y());
    path.quadTo(c.x() + k, c.y() + k, c.x(), c.y() + r);
    path.quadTo(c.x() - k, c.y() + k, c.x() - r, c.y());
    path.quadTo(c.x() - k, c.y() - k, c.x(), c.y() - r);
    return path;
}

QIcon aiIcon()
{
    const qreal dpr = qMax<qreal>(2.0, qApp ? qApp->devicePixelRatio() : 1.0);
    QPixmap pixmap(QSize(kAiIconSize, kAiIconSize) * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QLinearGradient gradient(QPointF(1, kAiIconSize - 1), QPointF(kAiIconSize - 1, 1));
    gradient.setColorAt(0.0, Theme::color(QStringLiteral("logBlue")));
    gradient.setColorAt(0.55, Theme::color(QStringLiteral("logPurple")));
    gradient.setColorAt(1.0, Theme::color(QStringLiteral("logPink")));
    QPainterPath path = sparkle(QPointF(7.5, 10.5), 7.0);
    path.addPath(sparkle(QPointF(14.5, 4.0), 3.2));
    painter.fillPath(path, gradient);
    return QIcon(pixmap);
}

QToolButton *makeActivityButton(QWidget *parent, const QString &tip, bool checkable = true)
{
    auto *btn = new QToolButton(parent);
    btn->setObjectName(QStringLiteral("activityButton"));
    btn->setFixedSize(kActivityButtonSize, kActivityButtonSize);
    btn->setCheckable(checkable);
    btn->setAutoRaise(true);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setToolTip(tip);
    return btn;
}

void applyPluginButtonVisual(QToolButton *btn, const AppPlugin &plugin, bool inMain)
{
    const QString title = plugin.shortTitle.isEmpty() ? plugin.name : plugin.shortTitle;
    btn->setText(QString());
    btn->setIcon(QIcon());
    if (!plugin.iconPath.isEmpty() && QFileInfo::exists(plugin.iconPath)) {
        btn->setIcon(QIcon(plugin.iconPath));
        btn->setIconSize(QSize(20, 20));
    } else {
        QString glyph = plugin.iconGlyph.trimmed();
        if (glyph.isEmpty())
            glyph = title.isEmpty() ? QStringLiteral("🧩") : title.left(1);
        btn->setText(glyph);
        QFont f = btn->font();
        f.setPointSizeF(glyph.size() <= 2 ? 15.0 : 13.0);
        btn->setFont(f);
    }
    btn->setProperty("inMain", inMain);
    Theme::repolish(btn);

    QString tip = plugin.name;
    if (inMain)
        tip += QObject::tr("（正在主工作区宽屏显示）");
    if (!plugin.description.isEmpty())
        tip += QLatin1Char('\n') + plugin.description;
    tip += QObject::tr("\n\n左键切换 · 右键选择打开位置");
    btn->setToolTip(tip);
}

} // namespace

SideBar::SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
                 AgentPanel *agent, QWidget *parent)
    : QWidget(parent)
    , m_header(new QFrame(this))
    , m_titleLabel(new QLabel(this))
    , m_expandMainBtn(new QToolButton(this))
    , m_collapseBtn(new QToolButton(this))
    , m_stack(new QStackedWidget(this))
    , m_hasAgent(agent != nullptr)
{
    m_header->setObjectName(QStringLiteral("sidebarHeader"));
    m_header->setFixedHeight(36);

    auto *headerLayout = new QHBoxLayout(m_header);
    headerLayout->setContentsMargins(10, 4, 8, 4);
    headerLayout->setSpacing(6);

    m_leftCornerSlot = new QHBoxLayout;
    m_leftCornerSlot->setContentsMargins(0, 0, 0, 0);
    m_leftCornerSlot->setSpacing(2);

    m_titleLabel->setObjectName(QStringLiteral("sidebarTitle"));

    m_expandMainBtn->setObjectName(QStringLiteral("sidebarAction"));
    m_expandMainBtn->setAutoRaise(true);
    m_expandMainBtn->setFocusPolicy(Qt::NoFocus);
    Theme::setButtonIcon(m_expandMainBtn, QStringLiteral("expand-main"), QStringLiteral("mutedText"), 14,
                         QStringLiteral("text"));
    m_expandMainBtn->setToolTip(tr("在主工作区宽屏打开"));
    m_expandMainBtn->hide();
    connect(m_expandMainBtn, &QToolButton::clicked, this, [this] {
        const QString id = currentAppPlugin();
        if (!id.isEmpty())
            emit openInMainRequested(id);
    });

    m_collapseBtn->setObjectName(QStringLiteral("sidebarToggle"));
    m_collapseBtn->setAutoRaise(true);
    m_collapseBtn->setFocusPolicy(Qt::NoFocus);
    Theme::setButtonIcon(m_collapseBtn, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14,
                         QStringLiteral("text"));
    m_collapseBtn->setToolTip(tr("收起侧边栏，工作台占满整个窗口"));
    connect(m_collapseBtn, &QToolButton::clicked, this, [this] { setCollapsed(true); });

    headerLayout->addLayout(m_leftCornerSlot);
    headerLayout->addWidget(m_titleLabel, 1);
    headerLayout->addWidget(m_expandMainBtn);
    headerLayout->addWidget(m_collapseBtn);

    m_stack->addWidget(channels);
    m_stack->addWidget(commands);
    m_stack->addWidget(flows);
    m_stack->addWidget(files);
    if (agent)
        m_stack->addWidget(agent);

    connect(channels, &ChannelPanel::countChanged, this, [this](int count) {
        m_channelCount = count;
        if (m_stack->currentIndex() == ChannelsTab)
            updateHeader();
        emit channelCountChanged(count);
    });

    connect(m_stack, &QStackedWidget::currentChanged, this, [this](int index) {
        if (index >= 0 && index < kBuiltinTabCount)
            m_lastBuiltinTab = index;
        ensurePluginTabLoaded(index);
        updateHeader();
        emit currentTabChanged(index);
        emit currentAppPluginChanged();
    });

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_header);
    layout->addWidget(m_stack, 1);

    setMinimumWidth(kExpandedMinWidth);
    updateHeader();
}

void SideBar::setCollapsed(bool collapsed)
{
    if (collapsed == m_collapsed)
        return;
    m_collapsed = collapsed;
    emit collapsedChanged(collapsed);
    emit currentAppPluginChanged();
}

void SideBar::setLeftCornerWidget(QWidget *widget)
{
    if (!m_leftCornerSlot || !widget)
        return;
    while (QLayoutItem *item = m_leftCornerSlot->takeAt(0))
        delete item;
    widget->setParent(m_header);
    m_leftCornerSlot->addWidget(widget);
}

int SideBar::currentTab() const
{
    return m_stack->currentIndex();
}

void SideBar::setCurrentTab(int tab)
{
    if (m_stack->count() <= 0)
        return;
    m_stack->setCurrentIndex(qBound(0, tab, m_stack->count() - 1));
}

int SideBar::slotIndexOf(const QString &pluginId) const
{
    for (int i = 0; i < m_pluginSlots.size(); ++i) {
        if (m_pluginSlots.at(i).id == pluginId)
            return i;
    }
    return -1;
}

bool SideBar::isPluginInMain(const QString &pluginId) const
{
    const int idx = slotIndexOf(pluginId);
    return idx >= 0 && m_pluginSlots.at(idx).inMain;
}

std::optional<AppPlugin> SideBar::pluginMeta(const QString &pluginId) const
{
    if (!m_pluginStore)
        return std::nullopt;
    return m_pluginStore->find(pluginId);
}

void SideBar::updateHeader()
{
    const int idx = m_stack->currentIndex();
    if (idx == ChannelsTab) {
        m_titleLabel->setText(m_channelCount > 0 ? tr("通道 (%1)").arg(m_channelCount) : tr("通道"));
        m_expandMainBtn->hide();
        return;
    }
    if (idx == CommandsTab) {
        m_titleLabel->setText(tr("指令"));
        m_expandMainBtn->hide();
        return;
    }
    if (idx == FlowsTab) {
        m_titleLabel->setText(tr("自动化"));
        m_expandMainBtn->hide();
        return;
    }
    if (idx == FilesTab) {
        m_titleLabel->setText(tr("文件"));
        m_expandMainBtn->hide();
        return;
    }
    if (m_hasAgent && idx == AiTab) {
        m_titleLabel->setText(tr("AI 助手"));
        m_expandMainBtn->hide();
        return;
    }

    const int slotIdx = idx - kBuiltinTabCount;
    if (slotIdx >= 0 && slotIdx < m_pluginSlots.size()) {
        const PluginSlot &slot = m_pluginSlots.at(slotIdx);
        m_titleLabel->setText(slot.title.isEmpty() ? slot.id : slot.title);
        m_expandMainBtn->setVisible(!slot.inMain);
        return;
    }
    m_titleLabel->setText(tr("面板"));
    m_expandMainBtn->hide();
}

void SideBar::syncAppPlugins(AppPluginStore *store, ChannelStore *channels)
{
    m_pluginStore = store;
    m_pluginChannels = channels;

    const QString activePluginId = currentAppPlugin();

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

    // 移除已卸载/停用的面板（先通知主工作区关闭对应大页签，避免悬空）
    for (int i = m_pluginSlots.size() - 1; i >= 0; --i) {
        const PluginSlot slot = m_pluginSlots.at(i);
        if (!enabledMap.contains(slot.id)) {
            if (slot.inMain)
                emit appPluginRemoved(slot.id);
            if (slot.placeholder) {
                m_stack->removeWidget(slot.placeholder);
                slot.placeholder->deleteLater();
            }
            m_pluginSlots.removeAt(i);
        } else {
            const AppPlugin &updated = enabledMap.value(slot.id);
            m_pluginSlots[i].title = updated.shortTitle.isEmpty() ? updated.name : updated.shortTitle;
            if (m_pluginSlots[i].inMainLabel) {
                m_pluginSlots[i].inMainLabel->setText(
                    tr("「%1」正在主工作区宽屏显示").arg(m_pluginSlots[i].title));
            }
            if (slot.host && (slot.host->plugin().toManifestJson() != updated.toManifestJson()
                              || slot.host->plugin().html != updated.html)) {
                slot.host->reloadPlugin(updated);
            }
        }
    }

    // 追加新增插件占位页（保持懒加载，只在打开时构造 WebViewHost）
    for (const AppPlugin &p : enabledPlugins) {
        if (slotIndexOf(p.id) >= 0)
            continue;
        auto *placeholder = new QWidget(m_stack);
        auto *phLayout = new QVBoxLayout(placeholder);
        phLayout->setContentsMargins(0, 0, 0, 0);
        phLayout->setSpacing(0);

        auto *notice = new QWidget(placeholder);
        auto *noticeLayout = new QVBoxLayout(notice);
        noticeLayout->setContentsMargins(20, 20, 20, 20);
        noticeLayout->setSpacing(10);
        noticeLayout->addStretch();

        const QString title = p.shortTitle.isEmpty() ? p.name : p.shortTitle;
        auto *noticeLabel = new QLabel(tr("「%1」正在主工作区宽屏显示").arg(title), notice);
        noticeLabel->setAlignment(Qt::AlignCenter);
        noticeLabel->setWordWrap(true);
        noticeLabel->setProperty("role", "note");

        auto *dockBtn = new QPushButton(tr("停靠回侧边栏"), notice);
        const QString id = p.id;
        connect(dockBtn, &QPushButton::clicked, this, [this, id] { emit dockBackRequested(id); });

        noticeLayout->addWidget(noticeLabel);
        noticeLayout->addWidget(dockBtn, 0, Qt::AlignCenter);
        noticeLayout->addStretch();
        notice->hide();
        phLayout->addWidget(notice);

        m_stack->addWidget(placeholder);
        m_pluginSlots.append(PluginSlot{p.id, title, placeholder, notice, noticeLabel, nullptr, false});
    }

    if (!activePluginId.isEmpty() && !switchToAppPlugin(activePluginId)) {
        m_stack->setCurrentIndex(qBound(0, m_lastBuiltinTab, kBuiltinTabCount - 1));
    }
    updateHeader();
    emit appPluginsChanged();
    emit currentAppPluginChanged();
}

void SideBar::toggleAppPlugin(const QString &pluginId)
{
    if (!m_collapsed && currentAppPlugin() == pluginId)
        setCollapsed(true);
    else
        switchToAppPlugin(pluginId);
}

QStringList SideBar::appPluginIds() const
{
    QStringList ids;
    for (const PluginSlot &slot : m_pluginSlots)
        ids.append(slot.id);
    return ids;
}

QString SideBar::currentAppPlugin() const
{
    if (m_collapsed)
        return {};
    const int slotIdx = m_stack->currentIndex() - kBuiltinTabCount;
    if (slotIdx < 0 || slotIdx >= m_pluginSlots.size())
        return {};
    return m_pluginSlots.at(slotIdx).id;
}

bool SideBar::switchToAppPlugin(const QString &pluginId)
{
    const int slotIdx = slotIndexOf(pluginId);
    if (slotIdx < 0)
        return false;
    const int stackIdx = kBuiltinTabCount + slotIdx;
    if (m_collapsed)
        setCollapsed(false);
    m_stack->setCurrentIndex(stackIdx);
    ensurePluginTabLoaded(stackIdx);
    updateHeader();
    return true;
}

void SideBar::ensurePluginTabLoaded(int stackIndex)
{
    if (!m_pluginStore || stackIndex < kBuiltinTabCount)
        return;
    const int slotIdx = stackIndex - kBuiltinTabCount;
    if (slotIdx < 0 || slotIdx >= m_pluginSlots.size())
        return;
    PluginSlot &slot = m_pluginSlots[slotIdx];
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

AppPluginHostWidget *SideBar::takeAppPluginWidget(const QString &pluginId)
{
    const int slotIdx = slotIndexOf(pluginId);
    if (slotIdx < 0)
        return nullptr;
    ensurePluginTabLoaded(kBuiltinTabCount + slotIdx);
    PluginSlot &slot = m_pluginSlots[slotIdx];
    if (!slot.host)
        return nullptr;

    if (slot.placeholder && slot.placeholder->layout())
        slot.placeholder->layout()->removeWidget(slot.host);
    slot.inMain = true;
    if (slot.inMainNotice)
        slot.inMainNotice->show();
    if (m_stack->currentIndex() == kBuiltinTabCount + slotIdx)
        m_stack->setCurrentIndex(qBound(0, m_lastBuiltinTab, kBuiltinTabCount - 1));
    updateHeader();
    emit currentAppPluginChanged();
    return slot.host;
}

void SideBar::returnAppPluginWidget(const QString &pluginId, AppPluginHostWidget *widget)
{
    const int slotIdx = slotIndexOf(pluginId);
    if (slotIdx < 0 || !widget)
        return;
    PluginSlot &slot = m_pluginSlots[slotIdx];
    slot.host = widget;
    slot.inMain = false;
    if (slot.inMainNotice)
        slot.inMainNotice->hide();
    if (slot.placeholder && slot.placeholder->layout()) {
        widget->setParent(slot.placeholder);
        slot.placeholder->layout()->addWidget(widget);
        widget->show();
    }
    updateHeader();
    emit currentAppPluginChanged();
}

// ============================================================================
// ActivityBar：最右侧极窄垂直活动栏
// ============================================================================

ActivityBar::ActivityBar(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("activityBar"));
    setFixedWidth(kActivityBarWidth);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(4, 10, 4, 10);
    root->setSpacing(4);

    struct BuiltinSpec {
        int tab;
        const char *icon;
        QString label;
    };
    const QList<BuiltinSpec> builtins = {
        {SideBar::ChannelsTab, "channels", tr("通道")},
        {SideBar::CommandsTab, "commands", tr("指令")},
        {SideBar::FlowsTab, "automation", tr("自动化")},
        {SideBar::FilesTab, "files", tr("文件")},
    };

    for (const BuiltinSpec &spec : builtins) {
        QToolButton *btn = makeActivityButton(this, spec.label, true);
        Theme::setButtonIcon(btn, QString::fromLatin1(spec.icon), QStringLiteral("iconText"), 18,
                             QStringLiteral("text"));
        const int tab = spec.tab;
        connect(btn, &QToolButton::clicked, this, [this, tab] { emit builtinTabClicked(tab); });
        root->addWidget(btn, 0, Qt::AlignHCenter);
        m_builtinBtns.append(btn);
    }

    // AI 助手彩色图标
    QToolButton *aiBtn = makeActivityButton(this, tr("AI 助手"), true);
    aiBtn->setIcon(aiIcon());
    aiBtn->setIconSize(QSize(kAiIconSize, kAiIconSize));
    connect(aiBtn, &QToolButton::clicked, this, [this] { emit builtinTabClicked(SideBar::AiTab); });
    connect(Theme::notifier(), &Theme::Notifier::changed, aiBtn, [aiBtn] { aiBtn->setIcon(aiIcon()); });
    root->addWidget(aiBtn, 0, Qt::AlignHCenter);
    m_builtinBtns.append(aiBtn);

    m_pluginDivider = new QFrame(this);
    m_pluginDivider->setProperty("role", "activityDivider");
    m_pluginDivider->setFixedWidth(28);
    m_pluginDivider->hide();
    root->addWidget(m_pluginDivider, 0, Qt::AlignHCenter);

    m_pluginContainer = new QWidget(this);
    m_pluginLayout = new QVBoxLayout(m_pluginContainer);
    m_pluginLayout->setContentsMargins(0, 0, 0, 0);
    m_pluginLayout->setSpacing(4);
    root->addWidget(m_pluginContainer, 0, Qt::AlignHCenter);

    m_moreBtn = makeActivityButton(this, tr("更多扩展面板"), false);
    Theme::setButtonIcon(m_moreBtn, QStringLiteral("more"), QStringLiteral("iconText"), 16,
                         QStringLiteral("text"));
    connect(m_moreBtn, &QToolButton::clicked, this, &ActivityBar::showOverflowMenu);
    m_moreBtn->hide();
    root->addWidget(m_moreBtn, 0, Qt::AlignHCenter);

    root->addStretch(1);

    auto *bottomDivider = new QFrame(this);
    bottomDivider->setProperty("role", "activityDivider");
    bottomDivider->setFixedWidth(28);
    root->addWidget(bottomDivider, 0, Qt::AlignHCenter);

    m_marketBtn = makeActivityButton(this, tr("扩展管理与市场"), false);
    Theme::setButtonIcon(m_marketBtn, QStringLiteral("extensions"), QStringLiteral("iconText"), 18,
                         QStringLiteral("text"));
    connect(m_marketBtn, &QToolButton::clicked, this, &ActivityBar::marketplaceRequested);
    root->addWidget(m_marketBtn, 0, Qt::AlignHCenter);

    m_settingsBtn = makeActivityButton(this, tr("设置"), false);
    Theme::setButtonIcon(m_settingsBtn, QStringLiteral("settings"), QStringLiteral("iconText"), 18,
                         QStringLiteral("text"));
    connect(m_settingsBtn, &QToolButton::clicked, this, &ActivityBar::settingsRequested);
    root->addWidget(m_settingsBtn, 0, Qt::AlignHCenter);
}

void ActivityBar::rebuildPluginButtons(const SideBar *sideBar, const QStringList &mainStagePluginIds)
{
    const QStringList allIds = sideBar ? sideBar->appPluginIds() : QStringList();
    QStringList signatures;
    signatures.reserve(allIds.size());
    for (const QString &id : allIds) {
        const std::optional<AppPlugin> plugin = sideBar->pluginMeta(id);
        const QString title = plugin ? (plugin->shortTitle.isEmpty() ? plugin->name : plugin->shortTitle) : id;
        const QString iconKey = plugin ? (plugin->iconPath + QLatin1Char('|') + plugin->iconGlyph) : QString();
        const bool inMain = mainStagePluginIds.contains(id);
        signatures.append(QStringLiteral("%1|%2|%3|%4").arg(id, title, iconKey, inMain ? QStringLiteral("1") : QStringLiteral("0")));
    }
    if (signatures == m_lastPluginSignatures)
        return;
    m_lastPluginSignatures = signatures;

    for (const PluginButtonEntry &entry : std::as_const(m_pluginBtns))
        entry.button->deleteLater();
    m_pluginBtns.clear();
    m_overflowPluginIds.clear();

    m_pluginDivider->setVisible(!allIds.isEmpty());

    const int visibleCount = qMin(allIds.size(), kMaxVisiblePlugins);
    for (int i = 0; i < visibleCount; ++i) {
        const QString &id = allIds.at(i);
        const std::optional<AppPlugin> plugin = sideBar->pluginMeta(id);
        if (!plugin)
            continue;
        QToolButton *btn = makeActivityButton(m_pluginContainer, plugin->name, true);
        const bool inMain = mainStagePluginIds.contains(id);
        applyPluginButtonVisual(btn, *plugin, inMain);

        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(btn, &QToolButton::clicked, this, [this, id] { emit pluginActivated(id); });
        connect(btn, &QToolButton::customContextMenuRequested, this, [this, btn, id](const QPoint &pos) {
            QMenu menu(this);
            menu.addAction(tr("在主工作区打开（宽屏）"), this, [this, id] { emit openPluginInMainRequested(id); });
            menu.addAction(tr("在侧边栏打开"), this, [this, id] { emit openPluginInSidebarRequested(id); });
            menu.addSeparator();
            menu.addAction(tr("管理扩展…"), this, &ActivityBar::marketplaceRequested);
            menu.exec(btn->mapToGlobal(pos));
        });

        m_pluginLayout->addWidget(btn, 0, Qt::AlignHCenter);
        m_pluginBtns.append(PluginButtonEntry{id, btn});
    }

    for (int i = visibleCount; i < allIds.size(); ++i)
        m_overflowPluginIds.append(allIds.at(i));
    m_moreBtn->setVisible(!m_overflowPluginIds.isEmpty());
}

void ActivityBar::showOverflowMenu()
{
    if (!m_lastSideBar || m_overflowPluginIds.isEmpty())
        return;
    QMenu menu(this);
    for (const QString &id : std::as_const(m_overflowPluginIds)) {
        const std::optional<AppPlugin> plugin = m_lastSideBar->pluginMeta(id);
        if (!plugin)
            continue;
        const QString label = plugin->shortTitle.isEmpty() ? plugin->name : plugin->shortTitle;
        QAction *act = menu.addAction(label, this, [this, id] { emit pluginActivated(id); });
        if (!plugin->iconPath.isEmpty() && QFileInfo::exists(plugin->iconPath))
            act->setIcon(QIcon(plugin->iconPath));
    }
    menu.addSeparator();
    menu.addAction(tr("扩展管理与市场…"), this, &ActivityBar::marketplaceRequested);
    menu.exec(m_moreBtn->mapToGlobal(QPoint(0, m_moreBtn->height() / 2)));
}

void ActivityBar::syncFromSideBar(const SideBar *sideBar,
                                  const QStringList &mainStagePluginIds,
                                  const QString &activeMainPluginId)
{
    m_lastSideBar = sideBar;
    if (!sideBar)
        return;

    const int chCount = sideBar->channelCount();
    if (!m_builtinBtns.isEmpty())
        m_builtinBtns.first()->setToolTip(chCount > 0 ? tr("通道 (%1)").arg(chCount) : tr("通道"));

    const bool collapsed = sideBar->isCollapsed();
    const int curTab = sideBar->currentTab();
    for (int i = 0; i < m_builtinBtns.size(); ++i)
        m_builtinBtns.at(i)->setChecked(!collapsed && curTab == i);

    rebuildPluginButtons(sideBar, mainStagePluginIds);

    const QString activeSidebarPlugin = sideBar->currentAppPlugin();
    for (const PluginButtonEntry &entry : std::as_const(m_pluginBtns)) {
        const bool activeInSide = !collapsed && activeSidebarPlugin == entry.id;
        const bool activeInMain = !activeMainPluginId.isEmpty() && activeMainPluginId == entry.id;
        entry.button->setChecked(activeInSide || activeInMain);
    }
}
