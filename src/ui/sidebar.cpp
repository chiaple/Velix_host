#include "ui/sidebar.h"

#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/agentpanel.h"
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
    // 跟侧栏其它图标一样是描边（不是实心色块），只是描的线是渐变：保留「彩色闪光」，又跟别的是一套
    painter.setPen(QPen(QBrush(gradient), 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(sparkle(QPointF(9.0, 10.0), 6.6));
    painter.drawPath(sparkle(QPointF(14.6, 4.2), 2.6));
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

} // namespace

SideBar::SideBar(ChannelPanel *channels, CommandPanel *commands, FlowPanel *flows, FilePanel *files,
                 AgentPanel *agent, QWidget *parent)
    : QWidget(parent)
    , m_header(new QFrame(this))
    , m_titleLabel(new QLabel(this))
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

    // 不放收起按钮：再点一次右侧活动栏里当前标签的图标就收起(MainWindow 里处理)
    headerLayout->addLayout(m_leftCornerSlot);
    headerLayout->addWidget(m_titleLabel, 1);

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
        updateHeader();
        emit currentTabChanged(index);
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

void SideBar::updateHeader()
{
    switch (m_stack->currentIndex()) {
    case ChannelsTab:
        m_titleLabel->setText(m_channelCount > 0 ? tr("通道 (%1)").arg(m_channelCount) : tr("通道"));
        break;
    case CommandsTab:
        m_titleLabel->setText(tr("指令"));
        break;
    case FlowsTab:
        m_titleLabel->setText(tr("自动化"));
        break;
    case FilesTab:
        m_titleLabel->setText(tr("文件"));
        break;
    case AiTab:
        m_titleLabel->setText(m_hasAgent ? tr("AI 助手") : tr("面板"));
        break;
    default:
        m_titleLabel->setText(tr("面板"));
        break;
    }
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

    root->addStretch(1);

    auto *bottomDivider = new QFrame(this);
    bottomDivider->setProperty("role", "activityDivider");
    bottomDivider->setFixedWidth(28);
    root->addWidget(bottomDivider, 0, Qt::AlignHCenter);

    m_settingsBtn = makeActivityButton(this, tr("设置"), false);
    Theme::setButtonIcon(m_settingsBtn, QStringLiteral("settings"), QStringLiteral("iconText"), 18,
                         QStringLiteral("text"));
    connect(m_settingsBtn, &QToolButton::clicked, this, &ActivityBar::settingsRequested);
    root->addWidget(m_settingsBtn, 0, Qt::AlignHCenter);
}

void ActivityBar::syncFromSideBar(const SideBar *sideBar)
{
    if (!sideBar)
        return;

    const int chCount = sideBar->channelCount();
    if (!m_builtinBtns.isEmpty())
        m_builtinBtns.first()->setToolTip(chCount > 0 ? tr("通道 (%1)").arg(chCount) : tr("通道"));

    const bool collapsed = sideBar->isCollapsed();
    const int curTab = sideBar->currentTab();
    for (int i = 0; i < m_builtinBtns.size(); ++i)
        m_builtinBtns.at(i)->setChecked(!collapsed && curTab == i);
}
