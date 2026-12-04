#pragma once

#include <QDateTime>
#include <QList>
#include <QString>

#include "ai/aiclient.h"

namespace Ai {

// AI 助手的对话记录：每个对话一个 JSON 文件，放在本机数据目录(不随方案、配置导出)
struct Conversation
{
    QString id;
    QString title;
    QDateTime created;
    QDateTime updated;
    QList<Message> messages;  // 含 system 消息
};

struct ConversationInfo
{
    QString id;
    QString title;
    QDateTime updated;
};

class ConversationStore
{
public:
    // dir 为空：默认目录(本机数据目录下的 ai/conversations)
    explicit ConversationStore(const QString &dir = QString());

    QString directory() const { return m_dir; }
    QList<ConversationInfo> list() const;  // 最近更新的在前
    bool load(const QString &id, Conversation *out) const;
    bool save(Conversation &conversation);  // 没有 id 时新建；updated 记为现在
    bool remove(const QString &id);
    bool rename(const QString &id, const QString &title);

    // 由第一条用户消息生成标题
    static QString titleFor(const QList<Message> &messages);

    static QJsonObject messageToJson(const Message &message);
    static Message messageFromJson(const QJsonObject &json);

private:
    QString pathFor(const QString &id) const;
    QString m_dir;
};

// 上下文压缩：估算对话长度(字符)，超过 budget 时依次
// 1. 把较早的工具结果换成一行说明(最近两轮的保留)；
// 2. 仍超出则从最早的一轮开始整轮删除(至少保留最后一轮)。
// 返回压缩后的副本，原记录不变(界面和保存的文件里还是完整的)
QList<Message> compactHistory(const QList<Message> &messages, int budgetChars, bool *compacted = nullptr);
int estimateChars(const Message &message);

// 读回的对话末尾可能有还没执行的工具调用(关闭时正等着确认)：补上「未执行」结果，
// 否则接口会因为工具调用缺少结果而报错
void repairToolResults(QList<Message> &messages);

} // namespace Ai
