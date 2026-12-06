#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>

#include "ai/aiconfig.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace Ai {

struct ToolCall
{
    QString id;
    QString name;
    QJsonObject arguments;
};

struct Message
{
    QString role;  // "system" | "user" | "assistant" | "tool"
    QString content;
    QList<ToolCall> toolCalls;  // assistant 发出的工具调用
    QString toolCallId;         // tool 返回对应的调用 ID
    QString toolName;           // tool 返回对应的工具名
    // Anthropic：assistant 回复的全部内容块(文字、思考、工具调用……)，按收到的顺序原样保存。
    // 下一轮请求原样传回：思考块带签名，删改会让接口报错或丢掉模型的推理
    QJsonArray anthropicContent;
    bool toolOk = true;  // tool：执行成功(只给界面显示用，不发给模型)
};

struct ToolSpec
{
    QString name;
    QString description;
    QJsonObject parameters;       // JSON Schema object
    bool requiresApproval = false;
};

// 解析 OpenAI / Anthropic 的 SSE 流式数据块，拼出增量文本与完整工具调用列表（无网络依赖，可直接单测）
class SseParser
{
public:
    explicit SseParser(ApiFormat format);

    // 喂入新到达的原始字节，返回本次解析出的增量文本片段
    QString feed(const QByteArray &chunk);
    // 流结束后调用：补处理末尾无换行的残留缓冲与非流式 JSON 响应
    QString finish();

    QString fullText() const { return m_fullText; }
    QList<ToolCall> toolCalls() const;
    QString errorText() const { return m_error; }
    // Anthropic：这次回复的全部内容块(见 Message::anthropicContent)
    QJsonArray anthropicContent() const;
    QByteArray rawData() const { return m_rawAll; }  // 收到的全部原始字节(出错时取服务商返回的说明)

private:
    struct PendingTool
    {
        QString id;
        QString name;
        QString argsJson;
    };

    void processLine(const QByteArray &rawLine, QString *deltaOut);
    void processOpenAiJson(const QJsonObject &obj, QString *deltaOut);
    void processAnthropicJson(const QJsonObject &obj, QString *deltaOut);

    ApiFormat m_format;
    QByteArray m_buffer;
    QByteArray m_rawAll;
    bool m_sawSse = false;
    QString m_fullText;
    QString m_error;
    QHash<int, PendingTool> m_pendingTools;
    QMap<int, QJsonObject> m_anthropicBlocks;  // 内容块序号 → 块开头收到的样子
    // 内容块序号 → 字段(text / thinking / signature) → 增量拼起来的文字。
    // 不直接拼进 QJsonObject：改写 JSON 里的长字符串每次都要整段复制，回复越长越慢(实测卡到 500 ms 以上)，
    // 先拼成普通字符串，要用时(anthropicContent)再放回块里
    QMap<int, QHash<QString, QString>> m_anthropicText;
    QList<int> m_toolOrder;
};

// 通用 AI 客户端：支持 OpenAI 兼容与 Anthropic 流式对话及工具调用
class Client : public QObject
{
    Q_OBJECT

public:
    explicit Client(QObject *parent = nullptr);
    ~Client() override;

    bool isBusy() const { return m_reply != nullptr; }
    void send(const Config &config, const QList<Message> &messages, const QList<ToolSpec> &tools = {});
    void testConnection(const Config &config);
    void abort();

    static constexpr int kAnthropicMinMaxTokens = 16000;
    static QJsonObject buildOpenAiPayload(const Config &config, const QList<Message> &messages,
                                          const QList<ToolSpec> &tools, bool stream = true);
    // HTTP 出错时给用户看的说明：按状态码说明可能的原因，再附上服务商返回的原文(网页不贴源码)
    static QString describeHttpError(int status, const QByteArray &body, const QString &networkError = QString());
    static QJsonObject buildAnthropicPayload(const Config &config, const QList<Message> &messages,
                                             const QList<ToolSpec> &tools, bool stream = true);

signals:
    void deltaText(const QString &chunk);
    void responseFinished(const Ai::Message &assistantMessage);
    void errorOccurred(const QString &error);

private:
    void cleanupReply();

    QNetworkAccessManager *m_network = nullptr;
    QNetworkReply *m_reply = nullptr;
    QTimer *m_timeout = nullptr;
    SseParser *m_parser = nullptr;
    bool m_aborted = false;
};

} // namespace Ai
