#include "ai/aiclient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace Ai {

namespace {

constexpr int kRequestTimeoutMs = 120000;

QString extractApiError(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
        return QString::fromUtf8(body).trimmed().left(300);
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("error")).isObject()) {
        const QJsonObject err = root.value(QStringLiteral("error")).toObject();
        const QString msg = err.value(QStringLiteral("message")).toString();
        if (!msg.isEmpty())
            return msg;
    }
    if (root.value(QStringLiteral("message")).isString())
        return root.value(QStringLiteral("message")).toString();
    return QString::fromUtf8(body).trimmed().left(300);
}

} // namespace

// ==================== SseParser ====================

SseParser::SseParser(ApiFormat format)
    : m_format(format)
{}

QString SseParser::feed(const QByteArray &chunk)
{
    m_rawAll.append(chunk);
    m_buffer.append(chunk);
    QString delta;
    // 一批里可能有几百行：按位置往后找，最后一次性去掉处理过的部分(每行都 remove 开头是平方级的)
    qsizetype start = 0;
    for (;;) {
        const qsizetype nl = m_buffer.indexOf('\n', start);
        if (nl < 0)
            break;
        QByteArray line = m_buffer.mid(start, nl - start);
        start = nl + 1;
        if (line.endsWith('\r'))
            line.chop(1);
        processLine(line, &delta);
    }
    if (start > 0)
        m_buffer.remove(0, start);
    return delta;
}

QString SseParser::finish()
{
    QString delta;
    if (!m_buffer.trimmed().isEmpty()) {
        QByteArray line = m_buffer;
        m_buffer.clear();
        if (line.endsWith('\r'))
            line.chop(1);
        processLine(line, &delta);
    }
    // 某些兼容接口忽略 stream:true 直接返回一整段 JSON
    if (!m_sawSse && m_fullText.isEmpty() && m_toolOrder.isEmpty() && !m_rawAll.trimmed().isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(m_rawAll);
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("error"))) {
                m_error = extractApiError(m_rawAll);
            } else if (m_format == ApiFormat::OpenAi) {
                const QJsonArray choices = obj.value(QStringLiteral("choices")).toArray();
                if (!choices.isEmpty()) {
                    const QJsonObject msg = choices.at(0).toObject().value(QStringLiteral("message")).toObject();
                    const QString text = msg.value(QStringLiteral("content")).toString();
                    if (!text.isEmpty()) {
                        m_fullText += text;
                        delta += text;
                    }
                    const QJsonArray tcs = msg.value(QStringLiteral("tool_calls")).toArray();
                    for (int i = 0; i < tcs.size(); ++i) {
                        const QJsonObject tc = tcs.at(i).toObject();
                        const QJsonObject fn = tc.value(QStringLiteral("function")).toObject();
                        m_toolOrder.append(i);
                        m_pendingTools.insert(i, {tc.value(QStringLiteral("id")).toString(),
                                                  fn.value(QStringLiteral("name")).toString(),
                                                  fn.value(QStringLiteral("arguments")).toString()});
                    }
                }
            } else {
                const QJsonArray blocks = obj.value(QStringLiteral("content")).toArray();
                for (int i = 0; i < blocks.size(); ++i)
                    m_anthropicBlocks.insert(i, blocks.at(i).toObject());
                if (obj.value(QStringLiteral("stop_reason")).toString() == QLatin1String("refusal"))
                    m_error = QObject::tr("模型拒绝回答该请求，请换一种说法或改用其他模型");
                for (int i = 0; i < blocks.size(); ++i) {
                    const QJsonObject blk = blocks.at(i).toObject();
                    const QString type = blk.value(QStringLiteral("type")).toString();
                    if (type == QLatin1String("text")) {
                        const QString text = blk.value(QStringLiteral("text")).toString();
                        m_fullText += text;
                        delta += text;
                    } else if (type == QLatin1String("tool_use")) {
                        m_toolOrder.append(i);
                        const QString args = QString::fromUtf8(
                            QJsonDocument(blk.value(QStringLiteral("input")).toObject()).toJson(QJsonDocument::Compact));
                        m_pendingTools.insert(i, {blk.value(QStringLiteral("id")).toString(),
                                                  blk.value(QStringLiteral("name")).toString(), args});
                    }
                }
            }
        }
    }
    return delta;
}

void SseParser::processLine(const QByteArray &rawLine, QString *deltaOut)
{
    const QByteArray trimmed = rawLine.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(':') || trimmed.startsWith("event:"))
        return;
    if (!trimmed.startsWith("data:"))
        return;
    m_sawSse = true;
    const QByteArray payload = trimmed.mid(5).trimmed();
    if (payload.isEmpty() || payload == "[DONE]")
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (!doc.isObject())
        return;
    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("error"))) {
        m_error = extractApiError(payload);
        return;
    }
    if (m_format == ApiFormat::OpenAi)
        processOpenAiJson(obj, deltaOut);
    else
        processAnthropicJson(obj, deltaOut);
}

void SseParser::processOpenAiJson(const QJsonObject &obj, QString *deltaOut)
{
    const QJsonArray choices = obj.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty())
        return;
    const QJsonObject delta = choices.at(0).toObject().value(QStringLiteral("delta")).toObject();
    const QString text = delta.value(QStringLiteral("content")).toString();
    if (!text.isEmpty()) {
        m_fullText += text;
        if (deltaOut)
            *deltaOut += text;
    }
    const QJsonArray tcs = delta.value(QStringLiteral("tool_calls")).toArray();
    for (const QJsonValue &val : tcs) {
        const QJsonObject tc = val.toObject();
        const int idx = tc.value(QStringLiteral("index")).toInt(0);
        if (!m_pendingTools.contains(idx)) {
            m_toolOrder.append(idx);
            m_pendingTools.insert(idx, {});
        }
        PendingTool &pending = m_pendingTools[idx];
        const QString id = tc.value(QStringLiteral("id")).toString();
        if (!id.isEmpty())
            pending.id = id;
        const QJsonObject fn = tc.value(QStringLiteral("function")).toObject();
        const QString name = fn.value(QStringLiteral("name")).toString();
        if (!name.isEmpty())
            pending.name += name;
        const QString argChunk = fn.value(QStringLiteral("arguments")).toString();
        if (!argChunk.isEmpty())
            pending.argsJson += argChunk;
    }
}

void SseParser::processAnthropicJson(const QJsonObject &obj, QString *deltaOut)
{
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QLatin1String("content_block_start")) {
        const int idx = obj.value(QStringLiteral("index")).toInt(0);
        QJsonObject blk = obj.value(QStringLiteral("content_block")).toObject();
        if (blk.value(QStringLiteral("type")).toString() == QLatin1String("tool_use")) {
            if (!m_pendingTools.contains(idx)) {
                m_toolOrder.append(idx);
                m_pendingTools.insert(idx, {});
            }
            m_pendingTools[idx].id = blk.value(QStringLiteral("id")).toString();
            m_pendingTools[idx].name = blk.value(QStringLiteral("name")).toString();
        }
        m_anthropicBlocks.insert(idx, blk);
    } else if (type == QLatin1String("content_block_delta")) {
        const int idx = obj.value(QStringLiteral("index")).toInt(0);
        const QJsonObject delta = obj.value(QStringLiteral("delta")).toObject();
        const QString deltaType = delta.value(QStringLiteral("type")).toString();
        // 把增量拼回内容块(传回接口时要跟收到的完全一样)：先攒成字符串，见 m_anthropicText
        if (!m_anthropicBlocks.contains(idx))
            m_anthropicBlocks.insert(idx, QJsonObject());  // 没收到块开头也照样留下这一块
        QHash<QString, QString> &fields = m_anthropicText[idx];
        auto appendField = [&fields](const QString &field, const QString &piece) { fields[field] += piece; };
        if (deltaType == QLatin1String("text_delta")) {
            const QString text = delta.value(QStringLiteral("text")).toString();
            appendField(QStringLiteral("text"), text);
            if (!text.isEmpty()) {
                m_fullText += text;
                if (deltaOut)
                    *deltaOut += text;
            }
        } else if (deltaType == QLatin1String("thinking_delta")) {
            appendField(QStringLiteral("thinking"), delta.value(QStringLiteral("thinking")).toString());
        } else if (deltaType == QLatin1String("signature_delta")) {
            appendField(QStringLiteral("signature"), delta.value(QStringLiteral("signature")).toString());
        } else if (deltaType == QLatin1String("input_json_delta") && m_pendingTools.contains(idx)) {
            m_pendingTools[idx].argsJson += delta.value(QStringLiteral("partial_json")).toString();
        }
    } else if (type == QLatin1String("message_delta")) {
        // 模型拒绝回答(安全策略)：HTTP 200，stop_reason 是 refusal，内容可能是空的
        if (obj.value(QStringLiteral("delta")).toObject().value(QStringLiteral("stop_reason")).toString()
            == QLatin1String("refusal"))
            m_error = QObject::tr("模型拒绝回答该请求，请换一种说法或改用其他模型");
    }
}

QJsonArray SseParser::anthropicContent() const
{
    QJsonArray content;
    for (auto it = m_anthropicBlocks.cbegin(); it != m_anthropicBlocks.cend(); ++it) {
        QJsonObject blk = it.value();
        const QHash<QString, QString> fields = m_anthropicText.value(it.key());
        for (auto field = fields.cbegin(); field != fields.cend(); ++field)
            blk.insert(field.key(), blk.value(field.key()).toString() + field.value());
        if (blk.value(QStringLiteral("type")).toString() == QLatin1String("tool_use")) {
            // 工具参数是一段段 JSON 文本拼起来的：解析成对象放回 input
            const QJsonDocument doc = QJsonDocument::fromJson(m_pendingTools.value(it.key()).argsJson.toUtf8());
            blk.insert(QStringLiteral("input"), doc.isObject() ? doc.object() : blk.value(QStringLiteral("input")).toObject());
        }
        content.append(blk);
    }
    return content;
}

QList<ToolCall> SseParser::toolCalls() const
{
    QList<ToolCall> out;
    for (int idx : m_toolOrder) {
        const PendingTool &p = m_pendingTools.value(idx);
        if (p.name.isEmpty())
            continue;
        ToolCall call;
        call.id = p.id.isEmpty() ? QStringLiteral("call_%1").arg(idx) : p.id;
        call.name = p.name;
        const QJsonDocument doc = QJsonDocument::fromJson(p.argsJson.toUtf8());
        if (doc.isObject())
            call.arguments = doc.object();
        out.append(call);
    }
    return out;
}

// ==================== Client ====================

Client::Client(QObject *parent)
    : QObject(parent)
    , m_network(new QNetworkAccessManager(this))
    , m_timeout(new QTimer(this))
{
    m_timeout->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this, [this] {
        if (!m_reply)
            return;
        m_aborted = true;
        cleanupReply();
        emit errorOccurred(tr("AI 接口请求超时，请检查网络或接口地址"));
    });
}

Client::~Client()
{
    abort();
}

QJsonObject Client::buildOpenAiPayload(const Config &config, const QList<Message> &messages,
                                       const QList<ToolSpec> &tools, bool stream)
{
    QJsonArray msgArr;
    for (const Message &m : messages) {
        QJsonObject obj;
        obj.insert(QStringLiteral("role"), m.role);
        if (m.role == QLatin1String("assistant") && !m.toolCalls.isEmpty()) {
            obj.insert(QStringLiteral("content"), m.content.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(m.content));
            QJsonArray tcs;
            for (const ToolCall &tc : m.toolCalls) {
                tcs.append(QJsonObject{
                    {QStringLiteral("id"), tc.id},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{
                        {QStringLiteral("name"), tc.name},
                        {QStringLiteral("arguments"),
                         QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))},
                    }},
                });
            }
            obj.insert(QStringLiteral("tool_calls"), tcs);
        } else if (m.role == QLatin1String("tool")) {
            obj.insert(QStringLiteral("tool_call_id"), m.toolCallId);
            obj.insert(QStringLiteral("content"), m.content);
        } else {
            obj.insert(QStringLiteral("content"), m.content);
        }
        msgArr.append(obj);
    }

    QJsonObject payload{
        {QStringLiteral("model"), config.model},
        {QStringLiteral("messages"), msgArr},
        {QStringLiteral("stream"), stream},
        {QStringLiteral("max_tokens"), config.maxTokens},
        {QStringLiteral("temperature"), config.temperature},
    };
    if (!tools.isEmpty()) {
        QJsonArray toolArr;
        for (const ToolSpec &t : tools) {
            toolArr.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), t.name},
                    {QStringLiteral("description"), t.description},
                    {QStringLiteral("parameters"), t.parameters},
                }},
            });
        }
        payload.insert(QStringLiteral("tools"), toolArr);
    }
    return payload;
}

QJsonObject Client::buildAnthropicPayload(const Config &config, const QList<Message> &messages,
                                          const QList<ToolSpec> &tools, bool stream)
{
    QString systemText;
    QJsonArray msgArr;
    auto appendUserBlocks = [&msgArr](const QJsonArray &blocks) {
        if (blocks.isEmpty())
            return;
        if (!msgArr.isEmpty() && msgArr.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("user")) {
            QJsonObject prev = msgArr.last().toObject();
            const QJsonValue prevContent = prev.value(QStringLiteral("content"));
            QJsonArray merged;
            if (prevContent.isArray()) {
                merged = prevContent.toArray();
            } else {
                const QString text = prevContent.toString();
                if (!text.isEmpty())
                    merged.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                              {QStringLiteral("text"), text}});
            }
            for (const QJsonValue &b : blocks)
                merged.append(b);
            prev.insert(QStringLiteral("content"), merged);
            msgArr.replace(msgArr.size() - 1, prev);
            return;
        }
        msgArr.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                  {QStringLiteral("content"), blocks}});
    };

    for (int i = 0; i < messages.size(); ++i) {
        const Message &m = messages.at(i);
        if (m.role == QLatin1String("system")) {
            if (!systemText.isEmpty())
                systemText += QLatin1Char('\n');
            systemText += m.content;
            continue;
        }
        if (m.role == QLatin1String("tool")) {
            // Anthropic 要求连续的 tool_result 合并在同一个 user 消息的 content 数组里
            QJsonArray results;
            int j = i;
            while (j < messages.size() && messages.at(j).role == QLatin1String("tool")) {
                const Message &tm = messages.at(j);
                results.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("tool_result")},
                    {QStringLiteral("tool_use_id"), tm.toolCallId},
                    {QStringLiteral("content"), tm.content},
                });
                ++j;
            }
            i = j - 1;
            appendUserBlocks(results);
            continue;
        }
        if (m.role == QLatin1String("assistant")) {
            if (!m.anthropicContent.isEmpty()) {
                // 接口返回的内容块原样传回(思考块的签名绑定了对话内容，不能删改)
                msgArr.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                          {QStringLiteral("content"), m.anthropicContent}});
                continue;
            }
            if (!m.toolCalls.isEmpty()) {
                QJsonArray content;
                if (!m.content.isEmpty())
                    content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                               {QStringLiteral("text"), m.content}});
                for (const ToolCall &tc : m.toolCalls) {
                    content.append(QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("tool_use")},
                        {QStringLiteral("id"), tc.id},
                        {QStringLiteral("name"), tc.name},
                        {QStringLiteral("input"), tc.arguments},
                    });
                }
                msgArr.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                          {QStringLiteral("content"), content}});
                continue;
            }
            if (m.content.isEmpty())
                continue;
            msgArr.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                      {QStringLiteral("content"), m.content}});
            continue;
        }
        if (m.role == QLatin1String("user")) {
            if (!msgArr.isEmpty() && msgArr.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("user")) {
                QJsonArray textBlock;
                if (!m.content.isEmpty())
                    textBlock.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                 {QStringLiteral("text"), m.content}});
                appendUserBlocks(textBlock);
            } else {
                msgArr.append(QJsonObject{{QStringLiteral("role"), m.role}, {QStringLiteral("content"), m.content}});
            }
            continue;
        }
        msgArr.append(QJsonObject{{QStringLiteral("role"), m.role}, {QStringLiteral("content"), m.content}});
    }

    QJsonObject payload{
        {QStringLiteral("model"), config.model},
        {QStringLiteral("messages"), msgArr},
        {QStringLiteral("stream"), stream},
        // 新模型的思考也占 max_tokens：给足余量，太小会在思考中途被截断
        {QStringLiteral("max_tokens"), qMax(config.maxTokens, kAnthropicMinMaxTokens)},
        // 不发 temperature：接口版本 2026-10-21 起 Messages 请求带它一律报错，新模型也只接受默认值
    };
    if (!systemText.isEmpty())
        payload.insert(QStringLiteral("system"), systemText);
    if (!tools.isEmpty()) {
        QJsonArray toolArr;
        for (const ToolSpec &t : tools) {
            toolArr.append(QJsonObject{
                {QStringLiteral("name"), t.name},
                {QStringLiteral("description"), t.description},
                {QStringLiteral("input_schema"), t.parameters},
            });
        }
        payload.insert(QStringLiteral("tools"), toolArr);
    }
    return payload;
}

void Client::send(const Config &config, const QList<Message> &messages, const QList<ToolSpec> &tools)
{
    abort();
    QString reason;
    if (!config.isReady(&reason)) {
        emit errorOccurred(reason);
        return;
    }

    QNetworkRequest req(config.endpointUrl());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Accept", "text/event-stream");
    if (config.format == ApiFormat::Anthropic) {
        if (!config.apiKey.isEmpty())
            req.setRawHeader("x-api-key", config.apiKey.toUtf8());
        req.setRawHeader("anthropic-version", "2026-10-21");
    } else if (!config.apiKey.isEmpty()) {
        req.setRawHeader("Authorization", "Bearer " + config.apiKey.toUtf8());
    }

    const QJsonObject payload = config.format == ApiFormat::Anthropic
                                    ? buildAnthropicPayload(config, messages, tools, true)
                                    : buildOpenAiPayload(config, messages, tools, true);
    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    m_aborted = false;
    m_parser = new SseParser(config.format);
    m_reply = m_network->post(req, body);
    m_timeout->start(kRequestTimeoutMs);

    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (!m_reply || !m_parser)
            return;
        m_timeout->start(kRequestTimeoutMs);
        const QString delta = m_parser->feed(m_reply->readAll());
        if (!delta.isEmpty())
            emit deltaText(delta);
    });
    connect(m_reply, &QNetworkReply::finished, this, [this] {
        if (!m_reply || !m_parser)
            return;
        m_timeout->stop();
        const QByteArray tail = m_reply->readAll();
        if (!tail.isEmpty()) {
            const QString delta = m_parser->feed(tail);
            if (!delta.isEmpty())
                emit deltaText(delta);
        }
        const QString extra = m_parser->finish();
        if (!extra.isEmpty())
            emit deltaText(extra);

        const auto netErr = m_reply->error();
        const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString netErrStr = m_reply->errorString();
        const bool aborted = m_aborted;
        const QString parserErr = m_parser->errorText();
        const QByteArray rawBody = m_parser->rawData();
        Message msg;
        msg.role = QStringLiteral("assistant");
        msg.content = m_parser->fullText();
        msg.toolCalls = m_parser->toolCalls();
        msg.anthropicContent = m_parser->anthropicContent();
        cleanupReply();

        if (aborted)
            return;
        if (status >= 400 || (netErr != QNetworkReply::NoError && status == 0)) {
            emit errorOccurred(describeHttpError(status, rawBody, netErrStr));
            return;
        }
        if (!parserErr.isEmpty()) {  // 状态正常但流里带了错误事件
            emit errorOccurred(parserErr);
            return;
        }
        if (netErr != QNetworkReply::NoError) {
            emit errorOccurred(netErrStr);
            return;
        }
        emit responseFinished(msg);
    });
}

QString Client::describeHttpError(int status, const QByteArray &body, const QString &networkError)
{
    QString reason;
    if (status == 0)
        reason = tr("无法连接 AI 接口，请检查网络和接口地址");
    else if (status == 400)
        reason = tr("请求被拒绝，请检查模型名称和参数");
    else if (status == 401 || status == 403)
        reason = tr("API Key 无效或没有权限");
    else if (status == 402)
        reason = tr("账户余额不足");
    else if (status == 404)
        reason = tr("接口地址或模型不存在");
    else if (status == 408 || status == 504)
        reason = tr("AI 接口响应超时");
    else if (status == 429)
        reason = tr("请求过于频繁或额度已用完，请稍后再试");
    else if (status >= 500)
        reason = tr("AI 服务暂时不可用，请稍后再试");
    else
        reason = tr("请求失败");
    if (status > 0)
        reason += QStringLiteral(" (HTTP %1)").arg(status);

    // 服务商的原文：JSON 取其中的 message；网页(网关、代理返回的错误页)不贴源码
    QString detail;
    const QByteArray trimmed = body.trimmed();
    if (!trimmed.isEmpty() && !trimmed.startsWith('<'))
        detail = extractApiError(trimmed).simplified().left(300);
    if (detail.isEmpty() && status == 0)
        detail = networkError;
    return detail.isEmpty() ? reason : tr("%1：%2").arg(reason, detail);
}

void Client::testConnection(const Config &config)
{
    Config pingCfg = config;
    pingCfg.maxTokens = 32;
    send(pingCfg, {Message{QStringLiteral("user"), QStringLiteral("Reply with OK."), {}, {}, {}, {}}}, {});
}

void Client::abort()
{
    if (!m_reply)
        return;
    m_aborted = true;
    cleanupReply();
}

void Client::cleanupReply()
{
    m_timeout->stop();
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    delete m_parser;
    m_parser = nullptr;
}

} // namespace Ai
