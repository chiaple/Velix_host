#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QWidget>

#include "ai/agenttools.h"
#include "ai/aiclient.h"
#include "ai/aiconfig.h"
#include "ai/conversationstore.h"

class QAction;
class QFrame;
class QMenu;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QToolButton;
class QVBoxLayout;
class QTimer;

// 侧边栏「AI」标签页：用户接入自有 API（OpenAI 兼容 / Anthropic）后的硬件调试与自动化 Agent 面板。
// 支持「全权自动执行」模式（默认开启，免确认直接执行软件内操作并展示结果）与确认卡片模式。
class AgentPanel : public QWidget
{
    Q_OBJECT

public:
    explicit AgentPanel(const Ai::ToolHost &host, QWidget *parent = nullptr);

    // 平滑推出的速度：至少每秒这么多字；积压越多越快，积压的部分大约在 kRevealCatchUpMs 内追上
    static constexpr int kRevealMinCharsPerSecond = 42;
    static constexpr int kRevealCatchUpMs = 1300;
    static constexpr int kCharFadeMs = 340;     // 每个字完成像素马赛克解码的时长
    static constexpr int kScrollAnimMs = 250;   // 自动跟随：新出现的距离大约多久走完

    QWidget *conversationBar() const { return m_conversationBar; }
    void refreshConfig();
    bool autoApprove() const;
    void setAutoApprove(bool enabled);
    // 根据本地小时（0-23）返回欢迎页问候语
    static QString greetingForHour(int hour);

signals:
    void configureRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    void sendUserInput(const QString &overridePrompt = QString());
    void startModelTurn();
    void processNextPendingTool();
    void executePendingTool(const Ai::ToolCall &call, Ai::ToolDone done);
    void finishPendingTool(const Ai::ToolCall &call, const QString &resultText, bool ok);
    void clearConversation();       // 清掉界面上的卡片和进行中的状态(不删除记录)
    void updateWelcomeGreeting();
    void newConversation();
    void openConversation(const QString &id);
    void renameConversation();
    void deleteConversation();
    void saveConversation();
    void renderHistory();           // 读回对话后按记录重建卡片
    void updateConversationTitle();
    void rebuildConversationMenu();
    bool retryWithSmallerContext(const QString &error);
    void setBusy(bool busy);
    void updateAutoApproveUi();
    void updateInputHeight();
    void updateAnimInterval();
    void ensureAnimRunning();
    // 滚到底(平滑)。force：用户自己发的消息、要处理的确认卡片；否则只在原本停在底部时跟随
    void scrollToBottom(bool force);
    // 文字平滑推出：流式收到的文字先进缓冲，定时器每帧显示一小段(积压多时加快)，不会一下子跳出一大段
    void queueReveal(const QString &chunk);
    void animTick();
    bool revealStep();
    bool followStep();
    void flushReveal();  // 剩下的立即显示(停止、出错、开始新一段回复时)
    void fadeIn(QWidget *widget);
    bool renderReveal();             // 按每个字出现了多久更新像素马赛克解码状态并用 QTextLayout 绘制
    void finishReveal();             // 渐显结束后显示可选中的正文和独立代码块
    void smoothScrollToBottom();     // 平滑跟到底，代替瞬间跳到底
    void stopFollowing();            // 用户往上翻、拖滚动条：停止自动跟随
    void finalizeInterruptedReply(bool aborted);

    void appendUserMessage(const QString &text);
    // AI 回复卡片：底部「复制」，正文先逐字渐显，结束后按 Markdown 排版。返回正文容器
    QWidget *appendReplyCard();
    void appendToolPill(const QString &title, bool ok, const QString &detail);
    void appendApprovalCard(const Ai::ToolCall &call);
    void appendErrorCard(const QString &error);

    static constexpr int kMaxAgentSteps = 20;
    static constexpr int kDefaultContextChars = 80000;  // 发给模型的对话长度上限(字符)，超出时自动压缩
    static constexpr int kMinContextChars = 12000;

    Ai::ToolHost m_host;
    Ai::Config m_config;
    Ai::Client *m_client = nullptr;
    QList<Ai::Message> m_history;
    Ai::ConversationStore m_store;
    Ai::Conversation m_conversation;  // 当前对话(messages 存盘时取自 m_history)
    int m_contextChars = kDefaultContextChars;
    bool m_contextRetried = false;    // 这一步已经因为上下文过长缩小重试过
    QList<Ai::ToolCall> m_pendingTools;
    int m_stepCount = 0;
    bool m_awaitingApproval = false;  // 有确认卡片还没处理：不能发新消息(对话记录里还缺这次操作的结果)
    bool m_executingTool = false;     // 同步/事件循环工具执行期间防止重入

    QScrollArea *m_scroll = nullptr;
    QWidget *m_chatBody = nullptr;
    QVBoxLayout *m_chatLayout = nullptr;
    QWidget *m_welcome = nullptr;
    QLabel *m_welcomeTitle = nullptr;
    QWidget *m_streamingBody = nullptr;  // 这一轮回复正在写入的正文容器(回复结束后置空)
    // 正在逐字显示的正文容器(回复结束后可能还没显示完)
    QWidget *m_revealBody = nullptr;
    QLabel *m_revealLabel = nullptr;
    QString m_revealPending;          // 还没显示出来的文字
    QString m_revealPlain;            // 这张卡片已经显示出来的全部文字(含正在淡入的)
    int m_solidLen = 0;               // m_revealPlain 中已经完全不透明的 UTF-16 字符长度
    struct FadingChar { QString text; qint64 shownAt; };
    QList<FadingChar> m_fadingChars;  // 正在淡入的字符队列(一个表情可能占两个 QChar)
    QElapsedTimer m_animClock;        // 淡入用的时钟(从面板创建开始走)
    QTimer *m_animTimer = nullptr;    // 统一驱动逐字淡入与平滑滚动，和屏幕刷新率匹配
    QElapsedTimer m_followClock;
    bool m_followActive = false;
    double m_followPos = 0;               // 跟随的位置(小数，滚动条只接受整数)
    double m_followVelocity = 0;          // 像素 / 秒
    double m_followTargetLast = 0;        // 上一帧的滚动条上限，用于估算持续输出速度
    double m_followTargetVel = 0;         // 平滑后的内容增长速度(像素/秒)
    bool m_scrollingByAnimation = false;  // 自动跟随在改滚动条：这时的位置变化不算用户翻看
    QElapsedTimer m_revealClock;
    double m_revealCarry = 0;         // 上一帧没凑够一个字的零头
    bool m_stickToBottom = true;      // 用户没往上翻时，新文字出现自动滚到底
    QFrame *m_composer = nullptr;
    QPlainTextEdit *m_input = nullptr;
    QPushButton *m_configButton = nullptr;
    QToolButton *m_menuButton = nullptr;
    QWidget *m_conversationBar = nullptr;
    QPushButton *m_conversationButton = nullptr;
    QMenu *m_conversationMenu = nullptr;
    QToolButton *m_newConversationButton = nullptr;
    QAction *m_autoApproveAction = nullptr;
    QAction *m_attachTerminalAction = nullptr;
    QPushButton *m_sendButton = nullptr;
};
