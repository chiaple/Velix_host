#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QWidget>

#include "ai/agenttools.h"
#include "ai/aiclient.h"
#include "ai/aiconfig.h"

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPropertyAnimation;
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class QTimer;

// 侧边栏「AI」标签页：用户接入自有 API（OpenAI 兼容 / Anthropic）后的硬件调试与自动化 Agent 面板。
// 只读工具自动执行，涉及修改流程/变量、发串口指令、启动流程的写操作一律弹出确认卡片由用户批准后执行。
class AgentPanel : public QWidget
{
    Q_OBJECT

public:
    explicit AgentPanel(const Ai::ToolHost &host, QWidget *parent = nullptr);

    // 平滑推出的速度：至少每秒这么多字；积压越多越快，积压的部分大约在 kRevealCatchUpMs 内追上
    static constexpr int kRevealMinCharsPerSecond = 90;
    static constexpr int kRevealCatchUpMs = 600;
    static constexpr int kCharFadeMs = 220;     // 每个字从透明到不透明用多久
    static constexpr int kScrollAnimMs = 220;   // 新行出现时滑到底用多久

    void refreshConfig();

signals:
    void configureRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void sendUserInput(const QString &overridePrompt = QString());
    void startModelTurn();
    void processNextPendingTool();
    void finishPendingTool(const Ai::ToolCall &call, const QString &resultText);
    void clearConversation();
    void setBusy(bool busy);
    // 滚到底(平滑)。force：用户自己发的消息、要处理的确认卡片；否则只在原本停在底部时跟随
    void scrollToBottom(bool force);
    // 文字平滑推出：流式收到的文字先进缓冲，定时器每帧显示一小段(积压多时加快)，不会一下子跳出一大段
    void queueReveal(const QString &chunk);
    void revealTick();
    void flushReveal();  // 剩下的立即显示(停止、出错、开始新一段回复时)
    void fadeIn(QWidget *widget);
    void renderReveal();             // 按每个字出现了多久设透明度，重新排出正在推出的那段文字
    void finishRevealLabel();        // 这张卡片的文字全部显示完：切回普通文字(选中、复制跟平常一样)
    void smoothScrollToBottom();     // 滑动到底(动画)，代替瞬间跳到底

    QLabel *appendMessageCard(const QString &senderTag, const QString &text, bool isUser);
    void appendToolPill(const QString &title, bool ok, const QString &detail);
    void appendApprovalCard(const Ai::ToolCall &call);
    void appendErrorCard(const QString &error);

    static constexpr int kMaxAgentSteps = 8;

    Ai::ToolHost m_host;
    Ai::Config m_config;
    Ai::Client *m_client = nullptr;
    QList<Ai::Message> m_history;
    QList<Ai::ToolCall> m_pendingTools;
    int m_stepCount = 0;
    bool m_awaitingApproval = false;  // 有确认卡片还没处理：不能发新消息(对话记录里还缺这次操作的结果)

    QLabel *m_modelLabel = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_chatBody = nullptr;
    QVBoxLayout *m_chatLayout = nullptr;
    QWidget *m_welcome = nullptr;
    QLabel *m_streamingLabel = nullptr;
    QLabel *m_revealLabel = nullptr;  // 正在逐字显示的那张卡片(回复结束后可能还没显示完)
    QString m_revealPending;          // 还没显示出来的文字
    QString m_revealPlain;            // 这张卡片已经显示出来的全部文字(含正在淡入的)
    QString m_revealSolidHtml;        // 已经完全不透明的部分(转义好的 HTML)
    struct FadingChar { QString text; qint64 shownAt; };
    QList<FadingChar> m_fading;       // 正在淡入的字(一个表情可能占两个 QChar，所以存 QString)
    QElapsedTimer m_animClock;        // 淡入用的时钟(从面板创建开始走)
    QPropertyAnimation *m_scrollAnim = nullptr;
    bool m_scrollingByAnimation = false;  // 动画在改滚动条：这时的位置变化不算用户翻看
    QTimer *m_revealTimer = nullptr;
    QElapsedTimer m_revealClock;
    double m_revealCarry = 0;         // 上一帧没凑够一个字的零头
    bool m_stickToBottom = true;      // 用户没往上翻时，新文字出现自动滚到底
    QPlainTextEdit *m_input = nullptr;
    QCheckBox *m_attachTerminal = nullptr;
    QPushButton *m_sendButton = nullptr;
};
