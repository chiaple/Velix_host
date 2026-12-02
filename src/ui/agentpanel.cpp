#include "ui/agentpanel.h"

#include <QCheckBox>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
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
            m_streamingLabel = nullptr;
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
    // 新内容出现时平滑地滑到底；用户往上翻看时不自动跟随，滚回底部后恢复
    m_scrollAnim = new QPropertyAnimation(m_scroll->verticalScrollBar(), "value", this);
    m_scrollAnim->setDuration(kScrollAnimMs);
    m_scrollAnim->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_scrollAnim, &QPropertyAnimation::finished, this, [this] { m_scrollingByAnimation = false; });
    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_scrollingByAnimation)
            return;  // 动画在滑：不是用户翻看
        m_stickToBottom = value >= m_scroll->verticalScrollBar()->maximum() - 24;
    });
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
        if (m_stickToBottom)
            smoothScrollToBottom();
    });
    // 用户动了滚轮或拖了滚动条：停下自动滑动，交给用户
    m_scroll->viewport()->installEventFilter(this);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::sliderPressed, this, [this] {
        m_scrollAnim->stop();
        m_scrollingByAnimation = false;
    });

    connect(m_client, &Ai::Client::deltaText, this, [this](const QString &chunk) {
        if (!m_streamingLabel) {
            flushReveal();  // 上一段回复还没显示完：先显示完再开新卡片
            m_streamingLabel = appendMessageCard(tr("AI"), QString(), false);
            m_revealLabel = m_streamingLabel;
            m_revealPlain.clear();
            m_revealSolidHtml.clear();
            m_fading.clear();
        }
        queueReveal(chunk);
    });
    connect(m_client, &Ai::Client::responseFinished, this, [this](const Ai::Message &assistantMsg) {
        m_streamingLabel = nullptr;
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
        m_streamingLabel = nullptr;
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
        m_scrollAnim->stop();
        m_scrollingByAnimation = false;
        return QWidget::eventFilter(watched, event);  // 滚轮照常滚，valueChanged 里判断还要不要跟随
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
    m_streamingLabel = nullptr;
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
    m_revealLabel = nullptr;
    m_fading.clear();
    m_pendingTools.clear();
    m_awaitingApproval = false;
    m_history.clear();
    m_streamingLabel = nullptr;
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
    const int target = bar->maximum();
    if (bar->value() == target)
        return;
    // 正在滑的时候又来了新行：从当前位置接着滑向新的底部，不重头开始，也不跳
    m_scrollAnim->stop();
    m_scrollAnim->setStartValue(bar->value());
    m_scrollAnim->setEndValue(target);
    m_scrollingByAnimation = true;
    m_scrollAnim->start();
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

    auto *body = new QLabel(text, card);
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
    auto *label = new QLabel(ok ? tr("✓ %1").arg(title) : tr("✕ %1").arg(title), m_chatBody);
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

    auto *preview = new QLabel(Ai::describeApproval(call, m_host), card);
    preview->setTextFormat(Qt::PlainText);
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setWordWrap(true);
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    preview->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *status = new QLabel(card);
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
    auto *label = new QLabel(error, m_chatBody);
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
    if (!m_revealTimer->isActive()) {
        m_revealCarry = 0;
        m_revealClock.start();
        m_revealTimer->start();
    }
}

void AgentPanel::revealTick()
{
    if (!m_revealLabel) {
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
            int i = 0;
            while (i < count) {
                // 一个字一项；表情等四字节字符的两个 QChar 放在一起，不拆开
                const int width = (m_revealPending.at(i).isHighSurrogate() && i + 1 < m_revealPending.size()) ? 2 : 1;
                m_fading.append({m_revealPending.mid(i, width), now});
                i += width;
            }
            m_revealPlain += m_revealPending.left(i);
            m_revealPending.remove(0, i);
        }
    } else {
        m_revealClock.restart();
    }
    renderReveal();
    if (m_revealPending.isEmpty() && m_fading.isEmpty())
        finishRevealLabel();
}

void AgentPanel::renderReveal()
{
    // 淡入完的字并进不透明的部分，后面不用再算
    const qint64 now = m_animClock.elapsed();
    while (!m_fading.isEmpty() && now - m_fading.first().shownAt >= kCharFadeMs)
        m_revealSolidHtml += m_fading.takeFirst().text.toHtmlEscaped();
    if (!m_revealLabel)
        return;
    if (m_fading.isEmpty() && m_revealPending.isEmpty())
        return;  // 交给 finishRevealLabel
    // 正在淡入的字：透明度分 8 档，相邻同一档的字合成一段，减少要排版的标签数量
    const QColor base = m_revealLabel->palette().color(QPalette::WindowText);
    QString html = QStringLiteral("<div style=\"white-space:pre-wrap\">") + m_revealSolidHtml;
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
    for (const FadingChar &c : std::as_const(m_fading)) {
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
    m_revealLabel->setTextFormat(Qt::RichText);
    m_revealLabel->setText(html);
    m_revealLabel->setProperty("revealedText", m_revealPlain);
}

void AgentPanel::finishRevealLabel()
{
    m_revealTimer->stop();
    m_fading.clear();
    if (!m_revealLabel)
        return;
    m_revealLabel->setTextFormat(Qt::PlainText);
    m_revealLabel->setText(m_revealPlain);
    m_revealLabel->setProperty("revealedText", m_revealPlain);
}

void AgentPanel::flushReveal()
{
    m_revealPlain += m_revealPending;
    m_revealPending.clear();
    finishRevealLabel();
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
