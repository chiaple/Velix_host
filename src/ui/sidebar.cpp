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

// AI 标签的图标：对称的「节点网」——四角实心点带一段拐弯的括号、两侧空心圆加往里的小横线、
// 中间一列(点、环、点、小碗)、再加几条斜连线。整个画在 16x16 的坐标里(跟原图网格对齐)，最后缩成 18px
QIcon aiIcon()
{
    const qreal dpr = qMax<qreal>(2.0, qApp ? qApp->devicePixelRatio() : 1.0);
    QPixmap pixmap(QSize(kAiIconSize, kAiIconSize) * dpr);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(kAiIconSize / 16.0, kAiIconSize / 16.0);  // 16x16 的坐标 → 18px
    QLinearGradient gradient(QPointF(1, 15), QPointF(15, 1));
    gradient.setColorAt(0.0, Theme::color(QStringLiteral("logBlue")));
    gradient.setColorAt(0.55, Theme::color(QStringLiteral("logPurple")));
    gradient.setColorAt(1.0, Theme::color(QStringLiteral("logPink")));
    const QPen pen(QBrush(gradient), 0.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    auto dot = [&painter, &gradient](QPointF c, qreal r) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QBrush(gradient));
        painter.drawEllipse(c, r, r);
        painter.setBrush(Qt::NoBrush);
    };
    auto ring = [&painter, &pen](QPointF c, qreal r) {
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(c, r, r);
    };
    const qreal cx = 8.0;

    // 一个角上的一整套(角点、括号、两组侧圆和横线、两条斜线)，转四次铺满四个角
    for (int q = 0; q < 4; ++q) {
        painter.save();
        painter.translate(cx, 8.0);
        painter.rotate(90.0 * q);
        painter.translate(-cx, -8.0);
        dot(QPointF(1.75, 1.75), 0.72);
        QPainterPath bracket;
        bracket.moveTo(2.5, 1.75);
        bracket.lineTo(4.4, 1.75);
        bracket.quadTo(5.0, 1.75, 5.0, 2.35);
        bracket.lineTo(5.0, 2.7);
        painter.setPen(pen);
        painter.drawPath(bracket);
        for (qreal y : {4.2, 7.9}) {
            ring(QPointF(3.6, y), 0.55);
            painter.setPen(pen);
            painter.drawLine(QPointF(4.2, y), QPointF(5.6, y));
        }
        painter.drawLine(QPointF(4.4, 4.7), QPointF(6.6, 6.3));
        painter.drawLine(QPointF(4.4, 7.4), QPointF(6.6, 8.9));
        painter.restore();
    }

    // 中间那一列：画上半，再转 180 度画下半
    for (int half = 0; half < 2; ++half) {
        painter.save();
        if (half == 1) {
            painter.translate(cx, 8.0);
            painter.rotate(180);
            painter.translate(-cx, -8.0);
        }
        dot(QPointF(cx, 1.75), 0.62);
        painter.setPen(pen);
        painter.drawLine(QPointF(cx, 2.45), QPointF(cx, 3.3));
        ring(QPointF(cx, 4.35), 0.62);
        painter.setPen(pen);
        painter.drawLine(QPointF(cx, 5.55), QPointF(cx, 6.0));
        dot(QPointF(cx, 6.35), 0.36);
        QPainterPath cup;
        cup.moveTo(cx - 0.72, 7.2);
        cup.quadTo(cx, 8.2, cx + 0.72, 7.2);
        painter.setPen(pen);
        painter.drawPath(cup);
        painter.restore();
    }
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
