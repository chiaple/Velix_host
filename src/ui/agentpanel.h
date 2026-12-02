#pragma once

#include <QList>
#include <QWidget>

#include "ai/agenttools.h"
#include "ai/aiclient.h"
#include "ai/aiconfig.h"

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

// 侧边栏「AI」标签页：用户接入自有 API（OpenAI 兼容 / Anthropic）后的硬件调试与自动化 Agent 面板。
// 只读工具自动执行，涉及修改流程/变量、发串口指令、启动流程的写操作一律弹出确认卡片由用户批准后执行。
class AgentPanel : public QWidget
{
    Q_OBJECT

public:
    explicit AgentPanel(const Ai::ToolHost &host, QWidget *parent = nullptr);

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
    void scrollToBottom();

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
    QPlainTextEdit *m_input = nullptr;
    QCheckBox *m_attachTerminal = nullptr;
    QPushButton *m_sendButton = nullptr;
};
