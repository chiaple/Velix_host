#include "ui/agentpanel.h"

#include <QCheckBox>
#include <QGuiApplication>
#include <QClipboard>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QWheelEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int kTerminalAttachLines = 40;

// 自动换行的标签，缓存「给定宽度下的高度」。
// 对话区里任何一个标签变了，Qt 就会把所有自动换行的标签重新量一遍高度，而 QLabel 每次都把文字重排一遍：
// 回答一长、对话一多，逐字推出时每帧要排版几千字，滚动就卡。文字、格式、字体都没变时直接用上次的结果
class WrapLabel : public QLabel
{
public:
    explicit WrapLabel(const QString &text, QWidget *parent) : QLabel(text, parent) { init(); }
    explicit WrapLabel(QWidget *parent) : QLabel(parent) { init(); }

    int heightForWidth(int width) const override
    {
        const QString current = text();
        if (current != m_cachedText || textFormat() != m_cachedFormat) {
            m_cache.clear();
            m_cachedText = current;
            m_cachedFormat = textFormat();
        }
        auto it = m_cache.constFind(width);
        if (it != m_cache.cend()) {
            m_lastWidth = width;
            return it.value();
        }
        if (m_cache.size() > 8)
            m_cache.clear();
        const int height = QLabel::heightForWidth(width);
        m_cache.insert(width, height);
        m_lastWidth = width;
        return height;
    }

    // QLabel 算「理想尺寸」时要用几种宽度把文字反复排版来试，文字每变一次都重算，是逐字推出时最大的开销。
    // 这里的标签横向都是跟着卡片宽度走(Ignored)，用不到理想宽度：高度直接用上面缓存的结果
    QSize sizeHint() const override
    {
        // 布局真正用的是 heightForWidth；这里不为另一个宽度再排一遍版，直接借用最近算过的结果
        if (text() == m_cachedText && textFormat() == m_cachedFormat && m_lastWidth > 0)
            return {m_lastWidth, m_cache.value(m_lastWidth)};
        const int w = width() > 0 ? width() : 200;
        return {w, heightForWidth(w)};
    }
    QSize minimumSizeHint() const override { return {0, fontMetrics().height()}; }

protected:
    void changeEvent(QEvent *event) override
    {
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            m_cache.clear();
        QLabel::changeEvent(event);
    }

private:
    void init()
    {
        setWordWrap(true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // 横向跟着卡片宽度走
    }

    mutable QHash<int, int> m_cache;  // 宽度 → 高度
    mutable QString m_cachedText;
    mutable Qt::TextFormat m_cachedFormat = Qt::AutoText;
    mutable int m_lastWidth = -1;
};

} // namespace

AgentPanel::AgentPanel(const Ai::ToolHost &host, QWidget *parent)
    : QWidget(parent)
    , m_host(host)
    , m_client(new Ai::Client(this))
{
    // ---- 顶部栏：模型状态 + 配置 + 清空 ----
    m_modelLabel = new QLabel(this);
    m_modelLabel->setProperty("role", "commandContent");
    m_modelLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *configBtn = new QPushButton(tr("配置"), this);
    configBtn->setObjectName(QStringLiteral("aiConfigButton"));
    configBtn->setProperty("size", "small");
    connect(configBtn, &QPushButton::clicked, this, &AgentPanel::configureRequested);

    auto *clearBtn = new QPushButton(tr("清空"), this);
    clearBtn->setObjectName(QStringLiteral("aiClearButton"));
    clearBtn->setProperty("size", "small");
    connect(clearBtn, &QPushButton::clicked, this, &AgentPanel::clearConversation);

    auto *topRow = new QHBoxLayout;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(6);
    topRow->addWidget(m_modelLabel, 1);
    topRow->addWidget(configBtn);
    topRow->addWidget(clearBtn);

    // ---- 对话区 ----
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_chatBody = new QWidget;
    m_chatLayout = new QVBoxLayout(m_chatBody);
    m_chatLayout->setContentsMargins(0, 4, 0, 4);
    m_chatLayout->setSpacing(8);

    // 空状态欢迎卡 + 快捷提问
    m_welcome = new QFrame(m_chatBody);
    m_welcome->setProperty("role", "staticCard");
    auto *welcomeLayout = new QVBoxLayout(m_welcome);
    welcomeLayout->setContentsMargins(10, 10, 10, 10);
    welcomeLayout->setSpacing(8);
    auto *welcomeTitle = new QLabel(tr("Velix AI 调试助手"), m_welcome);
    welcomeTitle->setProperty("role", "sectionTitle");
    auto *welcomeDesc = new QLabel(
        tr("接入你自己的 API Key（DeepSeek / OpenAI / 通义千问 / Claude / 本地 Ollama）。\n"
           "只读查询自动执行，修改流程、变量或向设备发指令前会弹出确认卡片。"),
        m_welcome);
    welcomeDesc->setProperty("role", "note");
    welcomeDesc->setWordWrap(true);
    welcomeLayout->addWidget(welcomeTitle);
    welcomeLayout->addWidget(welcomeDesc);

    const QList<QPair<QString, QString>> quickPrompts = {
        {tr("分析最近终端日志"), tr("请查看最近的终端日志，帮我分析设备当前状态和可能的问题。")},
        {tr("检查并优化当前流程"), tr("请读取当前自动化方案，检查现有流程是否有潜在问题，并给出优化建议。")},
        {tr("生成新自动化流程"), tr("我想新建一个自动化流程，请先查看当前方案的全局变量和文件列表，再引导我描述需求。")},
    };
    for (const auto &[label, prompt] : quickPrompts) {
        auto *btn = new QPushButton(label, m_welcome);
        btn->setProperty("size", "small");
        connect(btn, &QPushButton::clicked, this, [this, prompt] { sendUserInput(prompt); });
        welcomeLayout->addWidget(btn);
    }

    m_chatLayout->addWidget(m_welcome);
    m_chatLayout->addStretch();
    m_scroll->setWidget(m_chatBody);

    // ---- 底部输入区 ----
    m_input = new QPlainTextEdit(this);
    m_input->setObjectName(QStringLiteral("aiPromptInput"));
    m_input->setPlaceholderText(tr("输入问题或需求（Enter 发送，Shift+Enter 换行）…"));
    m_input->setFixedHeight(72);
    m_input->installEventFilter(this);

    m_attachTerminal = new QCheckBox(tr("附带终端日志"), this);
    m_attachTerminal->setToolTip(tr("发送时自动附带最近 %1 行终端输出作为上下文").arg(kTerminalAttachLines));

    m_sendButton = new QPushButton(tr("发送"), this);
    m_sendButton->setObjectName(QStringLiteral("aiSendButton"));
    m_sendButton->setProperty("role", "primary");
    m_sendButton->setProperty("size", "small");
    connect(m_sendButton, &QPushButton::clicked, this, [this] {
        if (m_client->isBusy()) {
            m_client->abort();
            m_pendingTools.clear();
            flushReveal();
            m_streamingBody = nullptr;
            setBusy(false);
            appendErrorCard(tr("已停止生成"));
            return;
        }
        sendUserInput();
    });

    auto *bottomRow = new QHBoxLayout;
    bottomRow->setContentsMargins(0, 0, 0, 0);
    bottomRow->setSpacing(6);
    bottomRow->addWidget(m_attachTerminal);
    bottomRow->addStretch();
    bottomRow->addWidget(m_sendButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);
    layout->addLayout(topRow);
    layout->addWidget(m_scroll, 1);
    layout->addWidget(m_input);
    layout->addLayout(bottomRow);

    // ---- 客户端信号 ----
    m_revealTimer = new QTimer(this);
    m_revealTimer->setTimerType(Qt::PreciseTimer);
    m_revealTimer->setInterval(16);
    connect(m_revealTimer, &QTimer::timeout, this, &AgentPanel::revealTick);
    m_animClock.start();
    // 新内容出现时平滑地跟到底(弹簧式运动，见 followTick)；用户往上翻看时不自动跟随，自己滚回最底部后恢复
    m_followTimer = new QTimer(this);
    m_followTimer->setTimerType(Qt::PreciseTimer);
    m_followTimer->setInterval(16);
    connect(m_followTimer, &QTimer::timeout, this, &AgentPanel::followTick);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_scrollingByAnimation)
            return;  // 自动跟随在改位置：不是用户翻看
        // 用户自己滚回最底部才恢复跟随(往上翻的那一下已经在 eventFilter 里停掉了跟随)
        if (value >= m_scroll->verticalScrollBar()->maximum() - 2)
            m_stickToBottom = true;
    });
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
        if (m_stickToBottom)
            smoothScrollToBottom();
    });
    // 用户动了滚轮、拖了滚动条：停下自动跟随，交给用户
    m_scroll->viewport()->installEventFilter(this);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::sliderPressed, this, [this] { stopFollowing(); });

    connect(m_client, &Ai::Client::deltaText, this, [this](const QString &chunk) {
        if (!m_streamingBody) {
            flushReveal();  // 上一段回复还没显示完：先显示完再开新卡片
            m_streamingBody = appendReplyCard();
            m_revealBody = m_streamingBody;
            m_revealPlain.clear();
            m_activeLines.clear();
        }
        queueReveal(chunk);
    });
    connect(m_client, &Ai::Client::responseFinished, this, [this](const Ai::Message &assistantMsg) {
        m_streamingBody = nullptr;
        m_history.append(assistantMsg);
        if (assistantMsg.toolCalls.isEmpty()) {
            setBusy(false);
            return;
        }
        m_pendingTools = assistantMsg.toolCalls;
        processNextPendingTool();
    });
    connect(m_client, &Ai::Client::errorOccurred, this, [this](const QString &err) {
        flushReveal();
        m_streamingBody = nullptr;
        m_pendingTools.clear();
        setBusy(false);
        appendErrorCard(err);
    });

    refreshConfig();
}

void AgentPanel::refreshConfig()
{
    m_config = Ai::Config::load(false);  // 只看有没有 Key，不读出来：发消息时再读
    QString reason;
    if (m_config.isReady(&reason)) {
        m_modelLabel->setText(tr("模型：%1").arg(m_config.model));
        m_modelLabel->setToolTip(m_config.endpointUrl().toString());
    } else {
        m_modelLabel->setText(tr("未配置 API"));
        m_modelLabel->setToolTip(reason);
    }
}

bool AgentPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_scroll->viewport() && event->type() == QEvent::Wheel) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        const int dy = wheel->pixelDelta().y() != 0 ? wheel->pixelDelta().y() : wheel->angleDelta().y();
        if (dy > 0)
            stopFollowing();  // 往上滚：哪怕只动了一点，也不再把视图拉回底部(触控板轻轻一滚就会和跟随来回拉扯)
        return QWidget::eventFilter(watched, event);  // 滚轮照常滚；滚回最底部时 valueChanged 恢复跟随
    }
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
            && !(ke->modifiers() & Qt::ShiftModifier)) {
            if (!m_client->isBusy() && m_pendingTools.isEmpty() && !m_awaitingApproval)
                sendUserInput();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AgentPanel::sendUserInput(const QString &overridePrompt)
{
    if (m_client->isBusy() || !m_pendingTools.isEmpty() || m_awaitingApproval)
        return;

    m_config = Ai::Config::load();
    QString reason;
    if (!m_config.isReady(&reason)) {
        appendErrorCard(reason);
        return;
    }

    const QString text = overridePrompt.isEmpty() ? m_input->toPlainText().trimmed() : overridePrompt.trimmed();
    if (text.isEmpty())
        return;
    if (overridePrompt.isEmpty())
        m_input->clear();

    m_welcome->hide();
    appendMessageCard(tr("你"), text, true);

    QString contentForModel = text;
    if (m_attachTerminal->isChecked() && m_host.readRecentTerminal) {
        const QStringList lines = m_host.readRecentTerminal(kTerminalAttachLines);
        if (!lines.isEmpty()) {
            contentForModel += QStringLiteral("\n\n[Recent terminal output]\n") + lines.join(QLatin1Char('\n'));
        }
    }

    if (m_history.isEmpty()) {
        QString sys = Ai::defaultSystemPrompt();
        if (!m_config.extraSystemPrompt.trimmed().isEmpty())
            sys += QStringLiteral("\n\n## User Custom Instructions\n") + m_config.extraSystemPrompt.trimmed();
        m_history.append(Ai::Message{QStringLiteral("system"), sys, {}, {}, {}, {}});
    }
    m_history.append(Ai::Message{QStringLiteral("user"), contentForModel, {}, {}, {}, {}});
    m_stepCount = 0;
    startModelTurn();
}

void AgentPanel::startModelTurn()
{
    if (m_stepCount >= kMaxAgentSteps) {
        setBusy(false);
        appendErrorCard(tr("已达到单次对话最大工具调用步数（%1 步），请继续追问以接着执行").arg(kMaxAgentSteps));
        return;
    }
    ++m_stepCount;
    setBusy(true);
    m_streamingBody = nullptr;
    m_client->send(m_config, m_history, Ai::defaultTools());
}

void AgentPanel::processNextPendingTool()
{
    while (!m_pendingTools.isEmpty()) {
        const Ai::ToolCall call = m_pendingTools.takeFirst();
        if (Ai::toolRequiresApproval(call.name)) {
            m_awaitingApproval = true;
            setBusy(false);
            appendApprovalCard(call);
            return;
        }
        const Ai::ToolResult res = Ai::executeTool(call, m_host);
        appendToolPill(Ai::toolDisplayTitle(call.name), res.ok, res.output.left(180));
        m_history.append(Ai::Message{QStringLiteral("tool"), res.output, {}, call.id, call.name, {}});
    }
    startModelTurn();
}

void AgentPanel::finishPendingTool(const Ai::ToolCall &call, const QString &resultText)
{
    m_awaitingApproval = false;
    m_history.append(Ai::Message{QStringLiteral("tool"), resultText, {}, call.id, call.name, {}});
    processNextPendingTool();
}

void AgentPanel::clearConversation()
{
    m_client->abort();
    m_revealTimer->stop();
    m_revealPending.clear();
    m_revealBody = nullptr;
    m_activeLines.clear();
    m_pendingTools.clear();
    m_awaitingApproval = false;
    m_history.clear();
    m_streamingBody = nullptr;
    setBusy(false);

    // 删除除欢迎卡和末尾 stretch 外的所有消息卡片
    while (m_chatLayout->count() > 2) {
        QLayoutItem *item = m_chatLayout->takeAt(1);
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }
    m_welcome->show();
}

void AgentPanel::setBusy(bool busy)
{
    m_sendButton->setText(busy ? tr("停止") : tr("发送"));
    // 等待确认时不能发新消息：先在确认卡片上选择「执行」或「拒绝」
    m_sendButton->setEnabled(busy || !m_awaitingApproval);
    m_sendButton->setToolTip(!busy && m_awaitingApproval ? tr("请先处理上方的确认卡片") : QString());
    m_input->setReadOnly(busy || m_awaitingApproval);
}

void AgentPanel::scrollToBottom(bool force)
{
    if (force)
        m_stickToBottom = true;
    else if (!m_stickToBottom)
        return;  // 用户往上翻着看：不打扰
    QTimer::singleShot(0, this, [this] {  // 等新卡片排好版、滚动范围更新后再滑
        if (m_stickToBottom)
            smoothScrollToBottom();
    });
}

void AgentPanel::smoothScrollToBottom()
{
    QScrollBar *bar = m_scroll->verticalScrollBar();
    if (bar->value() == bar->maximum() && !m_followTimer->isActive())
        return;
    // 已经在跟随：目标(最底部)变了不用重来，followTick 每帧都朝最新的底部走，速度连续
    if (!m_followTimer->isActive()) {
        m_followPos = bar->value();
        m_followVelocity = 0;
        m_followClock.start();
        m_followTimer->start();
    }
}

void AgentPanel::followTick()
{
    QScrollBar *bar = m_scroll->verticalScrollBar();
    if (!m_stickToBottom) {
        stopFollowing();
        return;
    }
    // 临界阻尼弹簧：加速度 = ω²(目标 − 位置) − 2ω·速度。没有回弹、速度连续：
    // 每出一行只是目标往下挪一点，运动接着走，不会像每行重放一次缓动动画那样一顿一顿。
    // ω 取 8 / kScrollAnimMs：差距大约在 kScrollAnimMs 内走完
    const double dt = qMin(0.05, m_followClock.restart() / 1000.0);
    const double omega = 8.0 * 1000.0 / kScrollAnimMs;
    const double target = bar->maximum();
    const double accel = omega * omega * (target - m_followPos) - 2.0 * omega * m_followVelocity;
    m_followVelocity += accel * dt;
    m_followPos += m_followVelocity * dt;
    if (m_followPos > target)  // 不超过底部
        m_followPos = target, m_followVelocity = 0;
    m_scrollingByAnimation = true;
    bar->setValue(qRound(m_followPos));
    m_scrollingByAnimation = false;
    if (qAbs(target - m_followPos) < 0.5 && qAbs(m_followVelocity) < 5) {
        m_scrollingByAnimation = true;
        bar->setValue(bar->maximum());
        m_scrollingByAnimation = false;
        m_followTimer->stop();
    }
}

void AgentPanel::stopFollowing()
{
    m_followTimer->stop();
    m_followVelocity = 0;
    m_stickToBottom = false;
}

QWidget *AgentPanel::appendReplyCard()
{
    auto *card = new QFrame(m_chatBody);
    card->setProperty("role", "staticCard");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);

    auto *tag = new QLabel(tr("AI"), card);
    tag->setProperty("role", "commandTag");
    tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *body = new QWidget(card);
    body->setObjectName(QStringLiteral("aiReplyBody"));
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    // 按行拆成多个标签后不能跨行拖选：一键复制整段回答
    auto *copy = new QPushButton(tr("复制"), card);
    copy->setObjectName(QStringLiteral("aiCopyButton"));
    copy->setProperty("size", "small");
    copy->setToolTip(tr("复制这段回答"));
    connect(copy, &QPushButton::clicked, body, [body, copy] {
        QGuiApplication::clipboard()->setText(body->property("fullText").toString());
        copy->setText(tr("已复制"));
        QTimer::singleShot(1500, copy, [copy] { copy->setText(tr("复制")); });
    });

    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->addWidget(tag);
    header->addStretch();
    header->addWidget(copy);
    layout->addLayout(header);
    layout->addWidget(body);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, card);
    fadeIn(card);
    scrollToBottom(false);  // AI 的回复只在原本停在底部时跟随
    return body;
}

QLabel *AgentPanel::appendMessageCard(const QString &senderTag, const QString &text, bool isUser)
{
    auto *card = new QFrame(m_chatBody);
    card->setProperty("role", "staticCard");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);

    auto *tag = new QLabel(senderTag, card);
    tag->setProperty("role", isUser ? "sectionTitle" : "commandTag");
    tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto *body = new WrapLabel(text, card);
    body->setTextFormat(Qt::PlainText);
    body->setWordWrap(true);
    body->setTextInteractionFlags(Qt::TextSelectableByMouse);
    body->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    layout->addWidget(tag);
    layout->addWidget(body);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, card);
    fadeIn(card);
    scrollToBottom(isUser);  // 自己发的消息一定滚到底；AI 的回复只在原本停在底部时跟随
    return body;
}

void AgentPanel::appendToolPill(const QString &title, bool ok, const QString &detail)
{
    auto *label = new WrapLabel(ok ? tr("✓ %1").arg(title) : tr("✕ %1").arg(title), m_chatBody);
    label->setProperty("role", "commandContent");
    label->setToolTip(detail);
    label->setWordWrap(true);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, label);
    fadeIn(label);
    scrollToBottom(false);
}

void AgentPanel::appendApprovalCard(const Ai::ToolCall &call)
{
    auto *card = new QFrame(m_chatBody);
    card->setProperty("role", "staticCard");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    auto *title = new QLabel(tr("待确认操作：%1").arg(Ai::toolDisplayTitle(call.name)), card);
    title->setProperty("role", "sectionTitle");

    auto *preview = new WrapLabel(Ai::describeApproval(call, m_host), card);
    preview->setTextFormat(Qt::PlainText);
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setWordWrap(true);
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    preview->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *status = new WrapLabel(card);
    status->setProperty("role", "commandContent");
    status->hide();

    auto *approveBtn = new QPushButton(tr("批准执行"), card);
    approveBtn->setObjectName(QStringLiteral("aiApproveButton"));
    approveBtn->setProperty("role", "primary");
    approveBtn->setProperty("size", "small");
    auto *rejectBtn = new QPushButton(tr("拒绝"), card);
    rejectBtn->setObjectName(QStringLiteral("aiRejectButton"));
    rejectBtn->setProperty("size", "small");

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(rejectBtn);
    btnRow->addWidget(approveBtn);

    layout->addWidget(title);
    layout->addWidget(preview);
    layout->addWidget(status);
    layout->addLayout(btnRow);

    connect(approveBtn, &QPushButton::clicked, this, [this, call, approveBtn, rejectBtn, status] {
        approveBtn->setEnabled(false);
        rejectBtn->setEnabled(false);
        approveBtn->hide();
        rejectBtn->hide();
        const Ai::ToolResult res = Ai::executeTool(call, m_host);
        status->setText(res.ok ? tr("✓ 已执行：%1").arg(res.output) : tr("✕ 执行失败：%1").arg(res.output));
        status->show();
        finishPendingTool(call, res.output);
    });
    connect(rejectBtn, &QPushButton::clicked, this, [this, call, approveBtn, rejectBtn, status] {
        approveBtn->setEnabled(false);
        rejectBtn->setEnabled(false);
        approveBtn->hide();
        rejectBtn->hide();
        status->setText(tr("已拒绝执行"));
        status->show();
        finishPendingTool(call, QStringLiteral("User declined to execute this action."));
    });

    m_chatLayout->insertWidget(m_chatLayout->count() - 1, card);
    fadeIn(card);
    scrollToBottom(true);  // 要用户处理的确认卡片：滚到能看见
}

void AgentPanel::appendErrorCard(const QString &error)
{
    auto *label = new WrapLabel(error, m_chatBody);
    label->setProperty("role", "hint");
    label->setProperty("error", true);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, label);
    scrollToBottom(false);
}

void AgentPanel::queueReveal(const QString &chunk)
{
    m_revealPending += chunk;
    if (m_revealBody)
        m_revealBody->setProperty("fullText", m_revealBody->property("fullText").toString() + chunk);
    if (!m_revealTimer->isActive()) {
        m_revealCarry = 0;
        m_revealClock.start();
        m_revealTimer->start();
    }
}

void AgentPanel::startRevealLine()
{
    auto *label = new WrapLabel(m_revealBody);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_revealBody->layout()->addWidget(label);
    m_activeLines.append(RevealLine{label, {}, {}, {}});
}

void AgentPanel::revealTick()
{
    if (!m_revealBody) {
        m_revealTimer->stop();
        return;
    }
    if (!m_revealPending.isEmpty()) {
        // 按真实经过的时间算这一帧显示几个字：帧率掉了也不会变慢。
        // 速度 = 基础速度和"积压量在 kRevealCatchUpMs 内追上"两者取大，所以积压多时自然加快
        const double elapsedMs = double(m_revealClock.restart());
        const double perSecond = qMax(double(kRevealMinCharsPerSecond),
                                      m_revealPending.size() * 1000.0 / kRevealCatchUpMs);
        m_revealCarry += perSecond * elapsedMs / 1000.0;
        int count = qMin(int(m_revealCarry), int(m_revealPending.size()));
        if (count > 0) {
            m_revealCarry -= count;
            const qint64 now = m_animClock.elapsed();
            if (m_activeLines.isEmpty())
                startRevealLine();
            int i = 0;
            while (i < count) {
                const QChar c = m_revealPending.at(i);
                if (c == QLatin1Char('\n')) {  // 换行：这一行不再加字，新起一行
                    startRevealLine();
                    ++i;
                    continue;
                }
                // 一个字一项；表情等四字节字符的两个 QChar 放在一起，不拆开
                const int width = (c.isHighSurrogate() && i + 1 < m_revealPending.size()) ? 2 : 1;
                RevealLine &line = m_activeLines.last();
                line.fading.append({m_revealPending.mid(i, width), now});
                line.plain += m_revealPending.mid(i, width);
                i += width;
            }
            m_revealPlain += m_revealPending.left(i);
            m_revealPending.remove(0, i);
        }
    } else {
        m_revealClock.restart();
    }
    renderReveal();
    if (m_revealPending.isEmpty() && m_activeLines.size() <= 1
        && (m_activeLines.isEmpty() || m_activeLines.first().fading.isEmpty()))
        finishReveal();
}

void AgentPanel::renderReveal()
{
    if (!m_revealBody)
        return;
    m_revealBody->setProperty("revealedText", m_revealPlain);
    const qint64 now = m_animClock.elapsed();
    const QColor base = m_revealBody->palette().color(QPalette::WindowText);
    for (int i = 0; i < m_activeLines.size();) {
        RevealLine &line = m_activeLines[i];
        // 淡入完的字并进不透明的部分，后面不用再算
        while (!line.fading.isEmpty() && now - line.fading.first().shownAt >= kCharFadeMs)
            line.solidHtml += line.fading.takeFirst().text.toHtmlEscaped();
        const bool current = i == m_activeLines.size() - 1;
        if (line.fading.isEmpty()) {
            // 这一行淡入完了：固定成普通文字。空行放一个空格，保留一行的高度
            const QString text = line.plain.isEmpty() && !current ? QStringLiteral(" ") : line.plain;
            if (line.label->textFormat() != Qt::PlainText || line.label->text() != text) {
                line.label->setTextFormat(Qt::PlainText);
                line.label->setText(text);
            }
            if (!current) {
                m_activeLines.removeAt(i);
                continue;
            }
            ++i;
            continue;
        }
        // 正在淡入的字：透明度分 8 档，相邻同一档的字合成一段
        QString html = QStringLiteral("<div style=\"white-space:pre-wrap\">") + line.solidHtml;
        int bucket = -1;
        QString run;
        auto flushRun = [&] {
            if (run.isEmpty())
                return;
            const int alpha = qBound(0, (bucket + 1) * 255 / 8, 255);
            html += QStringLiteral("<span style=\"color:rgba(%1,%2,%3,%4)\">%5</span>")
                        .arg(base.red()).arg(base.green()).arg(base.blue()).arg(alpha).arg(run.toHtmlEscaped());
            run.clear();
        };
        for (const FadingChar &c : std::as_const(line.fading)) {
            const double progress = qBound(0.0, double(now - c.shownAt) / kCharFadeMs, 1.0);
            const int b = qMin(7, int(progress * 8));
            if (b != bucket) {
                flushRun();
                bucket = b;
            }
            run += c.text;
        }
        flushRun();
        html += QStringLiteral("</div>");
        line.label->setTextFormat(Qt::RichText);
        line.label->setText(html);
        ++i;
    }
}

void AgentPanel::finishReveal()
{
    m_revealTimer->stop();
    for (RevealLine &line : m_activeLines) {
        line.label->setTextFormat(Qt::PlainText);
        line.label->setText(line.plain);
    }
    m_activeLines.clear();
    if (m_revealBody)
        m_revealBody->setProperty("revealedText", m_revealPlain);
}

void AgentPanel::flushReveal()
{
    // 剩下的一次性显示出来：按行放进标签(不淡入)
    if (m_revealBody && !m_revealPending.isEmpty()) {
        if (m_activeLines.isEmpty())
            startRevealLine();
        const QStringList parts = m_revealPending.split(QLatin1Char('\n'));
        for (int i = 0; i < parts.size(); ++i) {
            if (i > 0)
                startRevealLine();
            m_activeLines.last().plain += parts.at(i);
        }
        for (int i = 0; i + 1 < m_activeLines.size(); ++i)
            if (m_activeLines[i].plain.isEmpty())
                m_activeLines[i].plain = QStringLiteral(" ");
    }
    m_revealPlain += m_revealPending;
    m_revealPending.clear();
    finishReveal();
}

void AgentPanel::fadeIn(QWidget *widget)
{
    // 新卡片 180 ms 淡入，结束后去掉透明度效果(留着会让卡片里的文字渲染变慢)
    auto *effect = new QGraphicsOpacityEffect(widget);
    effect->setOpacity(0.0);
    widget->setGraphicsEffect(effect);
    auto *animation = new QPropertyAnimation(effect, "opacity", widget);
    animation->setDuration(180);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(animation, &QPropertyAnimation::finished, widget, [widget] { widget->setGraphicsEffect(nullptr); });
    animation->start(QAbstractAnimation::DeleteWhenStopped);
}
