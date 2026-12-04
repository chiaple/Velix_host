#include "ai/conversationstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace Ai {

namespace {
constexpr int kFormatVersion = 1;
constexpr int kTitleChars = 24;
constexpr int kKeepRecentTurns = 2;  // 最近几轮的工具结果不压缩

bool isValidId(const QString &id)
{
    if (id.isEmpty() || id.size() > 64)
        return false;
    for (const QChar c : id) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != QLatin1Char('-'))
            return false;
    }
    return true;
}

// 附带的终端日志不算进标题
QString visibleUserText(const QString &content)
{
    const int cut = content.indexOf(QStringLiteral("\n\n[Recent terminal output]\n"));
    return (cut >= 0 ? content.left(cut) : content).trimmed();
}
} // namespace

ConversationStore::ConversationStore(const QString &dir)
    : m_dir(dir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                + QStringLiteral("/ai/conversations")
                          : dir)
{
}

QString ConversationStore::pathFor(const QString &id) const
{
    return QDir(m_dir).filePath(id + QStringLiteral(".json"));
}

QJsonObject ConversationStore::messageToJson(const Message &message)
{
    QJsonObject json{{QStringLiteral("role"), message.role}, {QStringLiteral("content"), message.content}};
    if (!message.toolCalls.isEmpty()) {
        QJsonArray calls;
        for (const ToolCall &call : message.toolCalls)
            calls.append(QJsonObject{{QStringLiteral("id"), call.id},
                                     {QStringLiteral("name"), call.name},
                                     {QStringLiteral("arguments"), call.arguments}});
        json.insert(QStringLiteral("toolCalls"), calls);
    }
    if (!message.toolCallId.isEmpty())
        json.insert(QStringLiteral("toolCallId"), message.toolCallId);
    if (!message.toolName.isEmpty())
        json.insert(QStringLiteral("toolName"), message.toolName);
    if (!message.anthropicContent.isEmpty())
        json.insert(QStringLiteral("anthropicContent"), message.anthropicContent);
    if (!message.toolOk)
        json.insert(QStringLiteral("toolOk"), false);
    return json;
}

Message ConversationStore::messageFromJson(const QJsonObject &json)
{
    Message message;
    message.role = json.value(QStringLiteral("role")).toString();
    message.content = json.value(QStringLiteral("content")).toString();
    for (const QJsonValue &v : json.value(QStringLiteral("toolCalls")).toArray()) {
        const QJsonObject call = v.toObject();
        message.toolCalls.append(ToolCall{call.value(QStringLiteral("id")).toString(),
                                          call.value(QStringLiteral("name")).toString(),
                                          call.value(QStringLiteral("arguments")).toObject()});
    }
    message.toolCallId = json.value(QStringLiteral("toolCallId")).toString();
    message.toolName = json.value(QStringLiteral("toolName")).toString();
    message.anthropicContent = json.value(QStringLiteral("anthropicContent")).toArray();
    message.toolOk = json.value(QStringLiteral("toolOk")).toBool(true);
    return message;
}

QList<ConversationInfo> ConversationStore::list() const
{
    QList<ConversationInfo> out;
    const QFileInfoList files = QDir(m_dir).entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &info : files) {
        QFile f(info.filePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject json = QJsonDocument::fromJson(f.readAll()).object();
        const QString id = json.value(QStringLiteral("id")).toString();
        if (id != info.completeBaseName())
            continue;
        out.append({id, json.value(QStringLiteral("title")).toString(),
                    QDateTime::fromString(json.value(QStringLiteral("updated")).toString(), Qt::ISODateWithMs)});
    }
    std::sort(out.begin(), out.end(), [](const ConversationInfo &a, const ConversationInfo &b) {
        return a.updated > b.updated;
    });
    return out;
}

bool ConversationStore::load(const QString &id, Conversation *out) const
{
    if (!out || !isValidId(id))
        return false;
    QFile f(pathFor(id));
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject json = QJsonDocument::fromJson(f.readAll()).object();
    if (json.value(QStringLiteral("id")).toString() != id)
        return false;
    out->id = id;
    out->title = json.value(QStringLiteral("title")).toString();
    out->created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
    out->updated = QDateTime::fromString(json.value(QStringLiteral("updated")).toString(), Qt::ISODateWithMs);
    out->messages.clear();
    for (const QJsonValue &v : json.value(QStringLiteral("messages")).toArray())
        out->messages.append(messageFromJson(v.toObject()));
    return true;
}

bool ConversationStore::save(Conversation &conversation)
{
    if (conversation.id.isEmpty())
        conversation.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!isValidId(conversation.id))
        return false;
    const QDateTime now = QDateTime::currentDateTime();
    if (!conversation.created.isValid())
        conversation.created = now;
    conversation.updated = now;
    if (conversation.title.trimmed().isEmpty())
        conversation.title = titleFor(conversation.messages);

    QJsonArray messages;
    for (const Message &m : conversation.messages)
        messages.append(messageToJson(m));
    const QJsonObject json{
        {QStringLiteral("version"), kFormatVersion},
        {QStringLiteral("id"), conversation.id},
        {QStringLiteral("title"), conversation.title},
        {QStringLiteral("created"), conversation.created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("updated"), conversation.updated.toString(Qt::ISODateWithMs)},
        {QStringLiteral("messages"), messages},
    };
    QDir().mkpath(m_dir);
    QSaveFile f(pathFor(conversation.id));
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(json).toJson(QJsonDocument::Compact));
    return f.commit();
}

bool ConversationStore::remove(const QString &id)
{
    return isValidId(id) && QFile::remove(pathFor(id));
}

bool ConversationStore::rename(const QString &id, const QString &title)
{
    Conversation c;
    if (title.trimmed().isEmpty() || !load(id, &c))
        return false;
    c.title = title.trimmed();
    return save(c);
}

QString ConversationStore::titleFor(const QList<Message> &messages)
{
    for (const Message &m : messages) {
        if (m.role != QLatin1String("user"))
            continue;
        QString text = visibleUserText(m.content).simplified();
        if (text.isEmpty())
            continue;
        if (text.size() > kTitleChars)
            text = text.left(kTitleChars) + QStringLiteral("…");
        return text;
    }
    return QObject::tr("新对话");
}

int estimateChars(const Message &message)
{
    int n = int(message.content.size()) + 16;
    for (const ToolCall &call : message.toolCalls)
        n += int(call.name.size() + QJsonDocument(call.arguments).toJson(QJsonDocument::Compact).size()) + 16;
    if (!message.anthropicContent.isEmpty())
        n += int(QJsonDocument(message.anthropicContent).toJson(QJsonDocument::Compact).size());
    return n;
}

QList<Message> compactHistory(const QList<Message> &messages, int budgetChars, bool *compacted)
{
    if (compacted)
        *compacted = false;
    QList<Message> out = messages;
    auto total = [&out] {
        qint64 n = 0;
        for (const Message &m : out)
            n += estimateChars(m);
        return n;
    };
    if (budgetChars <= 0 || total() <= budgetChars)
        return out;
    if (compacted)
        *compacted = true;

    // 各轮的起点：每条用户消息
    QList<int> turnStarts;
    for (int i = 0; i < out.size(); ++i)
        if (out[i].role == QLatin1String("user"))
            turnStarts.append(i);
    const int protectFrom = turnStarts.size() > kKeepRecentTurns ? turnStarts[turnStarts.size() - kKeepRecentTurns]
                                                                 : (turnStarts.isEmpty() ? out.size() : turnStarts.first());

    // 1. 较早的工具结果换成一行说明(从最早的开始，够了就停)
    for (int i = 0; i < protectFrom && total() > budgetChars; ++i) {
        Message &m = out[i];
        if (m.role == QLatin1String("tool") && m.content.size() > 200) {
            m.content = QStringLiteral("[Earlier tool output omitted to save context (%1 chars). Call the tool again if needed.]")
                            .arg(m.content.size());
        }
    }
    // 2. 整轮删除(system 留着，至少留最后一轮)
    int removedTurns = 0;
    while (total() > budgetChars) {
        int first = -1;
        int next = -1;
        for (int i = 0; i < out.size(); ++i) {
            if (out[i].role != QLatin1String("user"))
                continue;
            if (first < 0) {
                first = i;
            } else {
                next = i;
                break;
            }
        }
        if (first < 0 || next < 0)
            break;
        out.erase(out.begin() + first, out.begin() + next);
        ++removedTurns;
    }
    if (removedTurns > 0) {
        int at = 0;
        while (at < out.size() && out[at].role == QLatin1String("system"))
            ++at;
        // 用 user 消息不行(会被当成新提问)；放进 system 末尾说明
        if (at > 0)
            out[at - 1].content += QStringLiteral("\n\n(Note: the %1 earliest turn(s) of this conversation were removed to fit the context window.)")
                                       .arg(removedTurns);
    }
    return out;
}

void repairToolResults(QList<Message> &messages)
{
    for (int i = 0; i < messages.size(); ++i) {
        if (messages[i].role != QLatin1String("assistant") || messages[i].toolCalls.isEmpty())
            continue;
        const QList<ToolCall> calls = messages[i].toolCalls;
        int end = i + 1;
        QSet<QString> answered;
        while (end < messages.size() && messages[end].role == QLatin1String("tool")) {
            answered.insert(messages[end].toolCallId);
            ++end;
        }
        for (const ToolCall &call : calls) {
            if (answered.contains(call.id))
                continue;
            Message result{QStringLiteral("tool"),
                           QStringLiteral("Not executed: the conversation was closed before this action was approved."),
                           {}, call.id, call.name, {}};
            result.toolOk = false;
            messages.insert(end++, result);
        }
        i = end - 1;
    }
}

} // namespace Ai
