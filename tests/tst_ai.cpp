#include <QDir>
#include <QFile>
#include <QFrame>
#include <QToolButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QScrollArea>
#include <QScrollBar>
#include <QApplication>
#include <QElapsedTimer>
#include <QClipboard>
#include <QGuiApplication>
#include <QTest>

#include <functional>
#include <memory>
#include <QTimer>
#include <QWheelEvent>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextEdit>

#include "ai/agenttools.h"
#include "ai/aiclient.h"
#include "ai/aiconfig.h"
#include "ai/conversationstore.h"
#include "ai/secretstore.h"
#include "automation/automationstore.h"
#include "automation/flowvalidator.h"
#include "automation/flowcode.h"
#include "automation/profilestore.h"
#include "comm/customprotocolstore.h"
#include "data/commandstore.h"
#include "data/channelprofiles.h"
#include "data/channelstore.h"
#include "data/commandloop.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/framelog.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/timewindow.h"
#include "ui/agentpanel.h"
#include "ui/agentcodeblock.h"
#include <QCheckBox>

namespace {

// 本地假 AI 接口：按顺序给每个请求回一段预先写好的 SSE 流(OpenAI 兼容格式)
class FakeApi : public QObject
{
public:
    explicit FakeApi(QStringList replies) : m_replies(std::move(replies))
    {
        m_server.listen(QHostAddress::LocalHost);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = m_server.nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                buffer->append(socket->readAll());
                const qsizetype headerEnd = buffer->indexOf("\r\n\r\n");
                if (headerEnd < 0) return;
                const QByteArray headers = buffer->left(headerEnd).toLower();
                const qsizetype at = headers.indexOf("content-length:");
                const int length = at < 0 ? 0 : headers.mid(at + 15, headers.indexOf("\r\n", at) - at - 15).trimmed().toInt();
                if (buffer->size() < headerEnd + 4 + length) return;
                ++requests;
                const qsizetype authAt = headers.indexOf("authorization:");
                if (authAt >= 0) {
                    const qsizetype lineEnd = headers.indexOf("\r\n", authAt);
                    const QByteArray rawHdr = buffer->left(headerEnd).mid(authAt + 14, lineEnd < 0 ? -1 : lineEnd - authAt - 14).trimmed();
                    authHeaders.append(QString::fromLatin1(rawHdr));
                } else {
                    authHeaders.append(QString());
                }
                const QByteArray body = m_replies.isEmpty() ? QByteArray("data: [DONE]\n\n") : m_replies.takeFirst().toUtf8();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
                // 回复里的 \x01 表示停 80 ms 再接着发：模拟真实接口一小段一小段地到
                auto parts = std::make_shared<QList<QByteArray>>(body.split('\x01'));
                auto sendNext = std::make_shared<std::function<void()>>();
                *sendNext = [socket, parts, sendNext] {
                    socket->write(parts->takeFirst());
                    if (parts->isEmpty())
                        socket->disconnectFromHost();
                    else
                        QTimer::singleShot(80, socket, *sendNext);
                };
                (*sendNext)();
            });
        });
    }
    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1/v1").arg(m_server.serverPort()); }
    int requests = 0;
    QStringList authHeaders;

private:
    QTcpServer m_server;
    QStringList m_replies;
};

} // namespace

class TestAi : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // 面板会把对话存进本机数据目录：测试用单独的目录，不碰真实记录
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai"));
        QDir(Ai::ConversationStore().directory()).removeRecursively();
    }

    void cleanupTestCase()
    {
        QDir(Ai::ConversationStore().directory()).removeRecursively();
    }

    void fileToolWaitsForCompletion()
    {
        Ai::ToolHost host;
        Ai::ToolDone completeDownload;
        host.startFileAction = [&completeDownload](const QString &action, const QJsonObject &, Ai::ToolDone done) {
            if (action != QLatin1String("send_file"))
                return false;
            completeDownload = std::move(done);
            return true;
        };
        QList<Ai::ToolResult> results;
        const auto record = [&results](Ai::ToolResult result) { results.append(result); };
        const QString tool = QStringLiteral("manage_files_and_recording");
        Ai::executeTool({QStringLiteral("send"), tool, {{QStringLiteral("action"), QStringLiteral("send_file")}}},
                        host, record);
        QVERIFY(completeDownload);
        QVERIFY(results.isEmpty());
        completeDownload({false, QStringLiteral("Download failed")});
        QCOMPARE(results.size(), 1);
        QVERIFY(!results.first().ok);
        QCOMPARE(results.first().output, QStringLiteral("Download failed"));

        host.controlTransferAndRecording = [](const QString &action, const QJsonObject &, QJsonObject *, QString *) {
            return action == QLatin1String("export_mdf");
        };
        Ai::executeTool({QStringLiteral("export"), tool, {{QStringLiteral("action"), QStringLiteral("export_mdf")}}},
                        host, record);
        QCOMPARE(results.size(), 2);
        QVERIFY(results.last().ok);
    }

    // 对话记录：存盘、读回、列表、重命名、删除
    void conversationStoreRoundTrip()
    {
        QTemporaryDir dir;
        Ai::ConversationStore store(dir.path());
        Ai::Conversation c;
        Ai::Message assistant{QStringLiteral("assistant"), QStringLiteral("好的"), {}, {}, {}, {}};
        assistant.toolCalls.append(Ai::ToolCall{QStringLiteral("call_1"), QStringLiteral("get_channels"),
                                                QJsonObject{{QStringLiteral("limit"), 3}}});
        assistant.anthropicContent = QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}}};
        Ai::Message tool{QStringLiteral("tool"), QStringLiteral("失败"), {}, QStringLiteral("call_1"),
                         QStringLiteral("get_channels"), {}};
        tool.toolOk = false;
        c.messages = {
            {QStringLiteral("system"), QStringLiteral("sys"), {}, {}, {}, {}},
            {QStringLiteral("user"),
             QStringLiteral("帮我看看温度通道为什么一直是零，顺便检查一下串口设置\n\n[Recent terminal output]\nabc"),
             {}, {}, {}, {}},
            assistant,
            tool,
        };
        QVERIFY(store.save(c));
        QVERIFY(!c.id.isEmpty());
        QVERIFY(c.title.startsWith(QStringLiteral("帮我看看温度通道")));
        QVERIFY(!c.title.contains(QStringLiteral("Recent")));

        Ai::Conversation loaded;
        QVERIFY(store.load(c.id, &loaded));
        QCOMPARE(loaded.messages.size(), 4);
        QCOMPARE(loaded.messages[2].toolCalls.size(), 1);
        QCOMPARE(loaded.messages[2].toolCalls[0].arguments.value(QStringLiteral("limit")).toInt(), 3);
        QCOMPARE(loaded.messages[2].anthropicContent.size(), 1);
        QCOMPARE(loaded.messages[3].toolCallId, QStringLiteral("call_1"));
        QVERIFY(!loaded.messages[3].toolOk);
        QVERIFY(loaded.messages[1].toolOk);

        Ai::Conversation second;
        second.messages = {{QStringLiteral("user"), QStringLiteral("第二个"), {}, {}, {}, {}}};
        QTest::qWait(5);
        QVERIFY(store.save(second));
        const auto list = store.list();
        QCOMPARE(list.size(), 2);
        QCOMPARE(list.first().id, second.id);  // 最近更新的在前

        QVERIFY(store.rename(c.id, QStringLiteral("温度排查")));
        QVERIFY(store.load(c.id, &loaded));
        QCOMPARE(loaded.title, QStringLiteral("温度排查"));
        QVERIFY(store.remove(second.id));
        QCOMPARE(store.list().size(), 1);
        QVERIFY(!store.load(QStringLiteral("../evil"), &loaded));  // id 不能带路径
    }

    // 上下文压缩：先省略较早的工具结果，再整轮删除；最近的一轮和工具调用配对保持完整
    void compactHistoryKeepsRecentTurns()
    {
        QList<Ai::Message> history{{QStringLiteral("system"), QStringLiteral("sys"), {}, {}, {}, {}}};
        for (int turn = 0; turn < 6; ++turn) {
            history.append({QStringLiteral("user"), QStringLiteral("问题 %1").arg(turn), {}, {}, {}, {}});
            Ai::Message call{QStringLiteral("assistant"), QString(), {}, {}, {}, {}};
            const QString id = QStringLiteral("c%1").arg(turn);
            call.toolCalls.append(Ai::ToolCall{id, QStringLiteral("read_terminal"), {}});
            history.append(call);
            history.append({QStringLiteral("tool"), QString(5000, QLatin1Char('x')), {}, id,
                            QStringLiteral("read_terminal"), {}});
            history.append({QStringLiteral("assistant"), QStringLiteral("回答 %1").arg(turn), {}, {}, {}, {}});
        }
        bool compacted = true;
        QCOMPARE(Ai::compactHistory(history, 1000000, &compacted).size(), history.size());
        QVERIFY(!compacted);

        // 只省略工具结果就够了
        auto out = Ai::compactHistory(history, 12000, &compacted);
        QVERIFY(compacted);
        QCOMPARE(out.size(), history.size());
        QVERIFY(out[3].content.startsWith(QStringLiteral("[Earlier tool output omitted")));
        QCOMPARE(out.last().content, QStringLiteral("回答 5"));
        QCOMPARE(out[out.size() - 2].content.size(), 5000);  // 最近一轮的工具结果保留

        // 还要整轮删除
        out = Ai::compactHistory(history, 6000, &compacted);
        QCOMPARE(out.first().role, QStringLiteral("system"));
        QVERIFY(out.first().content.contains(QStringLiteral("removed")));
        QCOMPARE(out[1].role, QStringLiteral("user"));  // 删的都是整轮
        QCOMPARE(out.last().content, QStringLiteral("回答 5"));
        QVERIFY(out.size() < history.size());
        for (int i = 0; i < out.size(); ++i) {
            if (out[i].role == QLatin1String("tool")) {
                QVERIFY(i > 0);
                QCOMPARE(out[i - 1].toolCalls.value(0).id, out[i].toolCallId);
            }
        }
        // 原记录不变
        QCOMPARE(history[3].content.size(), 5000);
    }

    // 读回的对话末尾有没执行的工具调用：补上结果
    void repairToolResultsFillsMissing()
    {
        Ai::Message call{QStringLiteral("assistant"), QString(), {}, {}, {}, {}};
        call.toolCalls = {Ai::ToolCall{QStringLiteral("a"), QStringLiteral("x"), {}},
                          Ai::ToolCall{QStringLiteral("b"), QStringLiteral("y"), {}}};
        QList<Ai::Message> history{{QStringLiteral("user"), QStringLiteral("u"), {}, {}, {}, {}}, call,
                                   {QStringLiteral("tool"), QStringLiteral("ok"), {}, QStringLiteral("a"),
                                    QStringLiteral("x"), {}}};
        Ai::repairToolResults(history);
        QCOMPARE(history.size(), 4);
        QCOMPARE(history[3].toolCallId, QStringLiteral("b"));
        QVERIFY(!history[3].toolOk);
        Ai::repairToolResults(history);
        QCOMPARE(history.size(), 4);
    }

    // 面板：对话自动存盘，重新打开面板时恢复上次的对话；新建对话清空界面
    void panelRestoresLastConversation()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_conversations"));
        QSettings().clear();
        QDir(Ai::ConversationStore().directory()).removeRecursively();
        FakeApi api({QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"收到\"}}]}\n\ndata: [DONE]\n\n")});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        {
            AgentPanel panel(host);
            auto *input = panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"));
            auto *send = panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"));
            input->setPlainText(QStringLiteral("第一句话"));
            send->click();
            QTRY_COMPARE(api.requests, 1);
            QTRY_VERIFY(send->text() == QStringLiteral("↑"));
        }
        const auto list = Ai::ConversationStore().list();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().title, QStringLiteral("第一句话"));

        AgentPanel panel(host);
        auto labelTexts = [&panel] {
            QStringList texts;
            for (auto *label : panel.findChildren<QLabel *>())
                texts << label->text();
            return texts;
        };
        QVERIFY(labelTexts().contains(QStringLiteral("第一句话")));
        QVERIFY(labelTexts().contains(QStringLiteral("收到")));
        panel.resize(280, 420);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto *chat = panel.findChild<QScrollArea *>()->widget();
        auto *userMessage = chat->findChild<QFrame *>(QStringLiteral("aiUserMessage"));
        auto *reply = chat->findChild<QFrame *>(QStringLiteral("aiReplyCard"));
        QVERIFY(userMessage && reply);
        QTRY_VERIFY(userMessage->width() < reply->width());
        const QPoint userLeft = userMessage->mapTo(chat, QPoint());
        QCOMPARE(reply->x(), 0);
        QVERIFY(userLeft.x() > reply->x());
        QCOMPARE(userLeft.x() + userMessage->width(), reply->x() + reply->width());
        auto *title = panel.findChild<QPushButton *>(QStringLiteral("aiConversationButton"));
        QVERIFY(title && title->text().contains(QStringLiteral("第一句话")));

        auto *newButton = panel.findChild<QToolButton *>(QStringLiteral("aiNewConversationButton"));
        QVERIFY(newButton);
        newButton->click();
        QTRY_VERIFY(!labelTexts().contains(QStringLiteral("第一句话")));
        QCOMPARE(Ai::ConversationStore().list().size(), 1);  // 空的新对话不存

        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
        QDir(Ai::ConversationStore().directory()).removeRecursively();
    }

    void configPresetsAndEndpoints()
    {
        const auto presets = Ai::Config::presets();
        QVERIFY(presets.size() >= 6);

        const auto deepseek = Ai::Config::presetById(QStringLiteral("deepseek"));
        QCOMPARE(deepseek.id, QStringLiteral("deepseek"));
        QCOMPARE(deepseek.format, Ai::ApiFormat::OpenAi);
        QVERIFY(!deepseek.keyOptional);

        const auto ollama = Ai::Config::presetById(QStringLiteral("ollama"));
        QCOMPARE(ollama.id, QStringLiteral("ollama"));
        QVERIFY(ollama.keyOptional);

        Ai::Config cfg;
        cfg.providerId = QStringLiteral("deepseek");
        cfg.format = Ai::ApiFormat::OpenAi;
        cfg.baseUrl = QStringLiteral("https://api.deepseek.com/v1/");
        cfg.model = QStringLiteral("deepseek-chat");
        cfg.apiKey.clear();
        QString reason;
        QVERIFY(!cfg.isReady(&reason));
        QVERIFY(!reason.isEmpty());

        cfg.apiKey = QStringLiteral("sk-test");
        QVERIFY(cfg.isReady(&reason));
        QCOMPARE(cfg.endpointUrl().toString(), QStringLiteral("https://api.deepseek.com/v1/chat/completions"));

        cfg.baseUrl = QStringLiteral("https://example.com/v1/chat/completions");
        QCOMPARE(cfg.endpointUrl().toString(), QStringLiteral("https://example.com/v1/chat/completions"));

        cfg.providerId = QStringLiteral("ollama");
        cfg.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
        cfg.apiKey.clear();
        cfg.model = QStringLiteral("qwen2.5:14b");
        QVERIFY(cfg.isReady(&reason));

        cfg.providerId = QStringLiteral("anthropic");
        cfg.format = Ai::ApiFormat::Anthropic;
        cfg.baseUrl = QStringLiteral("https://api.anthropic.com");
        cfg.apiKey = QStringLiteral("sk-ant-test");
        cfg.model = QStringLiteral("claude-opus-5-5");
        QVERIFY(cfg.isReady(&reason));
        QCOMPARE(cfg.endpointUrl().toString(), QStringLiteral("https://api.anthropic.com/v1/messages"));

        cfg.baseUrl = QStringLiteral("https://api.anthropic.com/v1");
        QCOMPARE(cfg.endpointUrl().toString(), QStringLiteral("https://api.anthropic.com/v1/messages"));
    }

    void openAiSseStreamingAndTools()
    {
        Ai::SseParser parser(Ai::ApiFormat::OpenAi);

        const QByteArray chunk1 =
            "data: {\"choices\":[{\"delta\":{\"content\":\"你好\"}}]}\n\n"
            "data: {\"choices\":[{\"delta\":{\"content\":\"，世界\"}}]}\n\n"
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\","
            "\"function\":{\"name\":\"validate_flow_code\",\"arguments\":\"{\\\"co\"}}]}}]}\n\n";
        const QByteArray chunk2 =
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
            "\"function\":{\"arguments\":\"de\\\":\\\"flow \\\\\\\"T\\\\\\\" {\\\\n}\\\"}\"}}]}}]}\n\n"
            "data: [DONE]\n\n";

        QCOMPARE(parser.feed(chunk1), QStringLiteral("你好，世界"));
        QCOMPARE(parser.feed(chunk2), QString());
        QCOMPARE(parser.finish(), QString());
        QVERIFY(parser.errorText().isEmpty());
        QCOMPARE(parser.fullText(), QStringLiteral("你好，世界"));

        const auto calls = parser.toolCalls();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls[0].id, QStringLiteral("call_1"));
        QCOMPARE(calls[0].name, QStringLiteral("validate_flow_code"));
        QCOMPARE(calls[0].arguments.value(QStringLiteral("code")).toString(),
                 QStringLiteral("flow \"T\" {\n}"));

        Ai::Config cfg;
        cfg.model = QStringLiteral("gpt-4o");
        const QList<Ai::Message> msgs = {
            {QStringLiteral("system"), QStringLiteral("sys"), {}, {}, {}, {}},
            {QStringLiteral("user"), QStringLiteral("hi"), {}, {}, {}, {}},
        };
        const QJsonObject payload = Ai::Client::buildOpenAiPayload(cfg, msgs, Ai::defaultTools(), true);
        QCOMPARE(payload.value(QStringLiteral("model")).toString(), QStringLiteral("gpt-4o"));
        QCOMPARE(payload.value(QStringLiteral("stream")).toBool(), true);
        QCOMPARE(payload.value(QStringLiteral("messages")).toArray().size(), 2);
        QVERIFY(payload.value(QStringLiteral("tools")).toArray().size() >= 6);
    }

    void anthropicSseStreamingAndTools()
    {
        Ai::SseParser parser(Ai::ApiFormat::Anthropic);

        const QByteArray sse =
            "event: content_block_start\n"
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "event: content_block_delta\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"正在检查\"}}\n\n"
            "event: content_block_start\n"
            "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"get_channels\"}}\n\n"
            "event: content_block_delta\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{}\"}}\n\n"
            "event: message_stop\n"
            "data: {\"type\":\"message_stop\"}\n\n";

        QCOMPARE(parser.feed(sse), QStringLiteral("正在检查"));
        QCOMPARE(parser.finish(), QString());
        QVERIFY(parser.errorText().isEmpty());
        QCOMPARE(parser.fullText(), QStringLiteral("正在检查"));

        const auto calls = parser.toolCalls();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls[0].id, QStringLiteral("toolu_1"));
        QCOMPARE(calls[0].name, QStringLiteral("get_channels"));

        Ai::Config cfg;
        cfg.format = Ai::ApiFormat::Anthropic;
        cfg.model = QStringLiteral("claude-opus-5-5");
        const QList<Ai::Message> msgs = {
            {QStringLiteral("system"), QStringLiteral("sys"), {}, {}, {}, {}},
            {QStringLiteral("user"), QStringLiteral("hi"), {}, {}, {}, {}},
        };
        const QJsonObject payload = Ai::Client::buildAnthropicPayload(cfg, msgs, Ai::defaultTools(), true);
        QCOMPARE(payload.value(QStringLiteral("system")).toString(), QStringLiteral("sys"));
        QCOMPARE(payload.value(QStringLiteral("messages")).toArray().size(), 1);
        QVERIFY(payload.value(QStringLiteral("tools")).toArray().size() >= 6);
    }

    // 长回复的流式解析不能越来越慢：以前每个增量都改写 JSON 里的长字符串，回复越长每批越慢，
    // 用户那边一批卡到 500 ms 以上。这里喂 2 万个增量(思考 + 文字，分 40 批)，总共要在 1 秒内解析完，内容一字不差
    void longAnthropicStreamParsesInLinearTime()
    {
        Ai::SseParser parser(Ai::ApiFormat::Anthropic);
        parser.feed("data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}\n\n"
                    "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n");
        QElapsedTimer timer;
        timer.start();
        QString shown;
        double firstBatchMs = 0, lastBatchMs = 0;
        constexpr int kBatches = 40, kPerBatch = 500;
        for (int b = 0; b < kBatches; ++b) {
            QByteArray batch;
            for (int i = 0; i < kPerBatch; ++i) {
                batch += "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"想想看看\"}}\n\n";
                batch += "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"电机转速\"}}\n\n";
            }
            QElapsedTimer one;
            one.start();
            shown += parser.feed(batch);
            if (b == 0) firstBatchMs = one.nsecsElapsed() / 1e6;
            if (b == kBatches - 1) lastBatchMs = one.nsecsElapsed() / 1e6;
        }
        parser.finish();
        const QJsonArray content = parser.anthropicContent();
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QStringLiteral("解析用了 %1 ms").arg(timer.elapsed())));
        // 最后一批跟第一批一样多：耗时不能随已收到的内容变长(给 3 倍余量，外加 5 ms 防计时抖动)
        QVERIFY2(lastBatchMs < firstBatchMs * 3 + 5,
                 qPrintable(QStringLiteral("第一批 %1 ms，最后一批 %2 ms").arg(firstBatchMs).arg(lastBatchMs)));
        QCOMPARE(shown.size(), qsizetype(4 * kBatches * kPerBatch));
        QCOMPARE(parser.fullText(), shown);
        QCOMPARE(content.at(0).toObject().value("thinking").toString().size(), qsizetype(4 * kBatches * kPerBatch));
        QCOMPARE(content.at(1).toObject().value("text").toString(), shown);
    }

    // Anthropic：思考块(带签名)、文字、工具调用按收到的顺序完整保存，下一轮原样传回；
    // 请求里不带 temperature(新接口版本和新模型都不接受)，max_tokens 给足思考的余量；拒绝回答时给出提示
    void anthropicThinkingBlocksEchoedVerbatim()
    {
        Ai::SseParser parser(Ai::ApiFormat::Anthropic);
        const QByteArray sse =
            "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"sig-\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"abc\"}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"查看日志\"}}\n\n"
            "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_9\",\"name\":\"get_recent_terminal\",\"input\":{}}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"lin\"}}\n\n"
            "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"es\\\":5}\"}}\n\n"
            "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"}}\n\n"
            "data: {\"type\":\"message_stop\"}\n\n";
        QCOMPARE(parser.feed(sse), QStringLiteral("查看日志"));
        parser.finish();
        QVERIFY(parser.errorText().isEmpty());
        const QJsonArray content = parser.anthropicContent();
        QCOMPARE(content.size(), 3);
        QCOMPARE(content.at(0).toObject().value("type").toString(), QStringLiteral("thinking"));
        QCOMPARE(content.at(0).toObject().value("signature").toString(), QStringLiteral("sig-abc"));
        QCOMPARE(content.at(1).toObject().value("text").toString(), QStringLiteral("查看日志"));
        QCOMPARE(content.at(2).toObject().value("input").toObject().value("lines").toInt(), 5);

        Ai::Message assistant{QStringLiteral("assistant"), parser.fullText(), parser.toolCalls(), {}, {}, content};
        const QList<Ai::Message> history = {
            {QStringLiteral("system"), QStringLiteral("sys"), {}, {}, {}, {}},
            {QStringLiteral("user"), QStringLiteral("看看日志"), {}, {}, {}, {}},
            assistant,
            {QStringLiteral("tool"), QStringLiteral("(empty)"), {}, QStringLiteral("toolu_9"), QStringLiteral("get_recent_terminal"), {}},
        };
        Ai::Config cfg;
        cfg.format = Ai::ApiFormat::Anthropic;
        cfg.model = QStringLiteral("claude-opus-5-5");
        cfg.maxTokens = 4096;
        const QJsonObject payload = Ai::Client::buildAnthropicPayload(cfg, history, Ai::defaultTools(), true);
        const QJsonArray messages = payload.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages.at(1).toObject().value("content").toArray(), content);  // 原样传回
        QCOMPARE(messages.at(2).toObject().value("content").toArray().at(0).toObject().value("tool_use_id").toString(),
                 QStringLiteral("toolu_9"));
        QVERIFY(!payload.contains(QStringLiteral("temperature")));
        QVERIFY(payload.value("max_tokens").toInt() >= Ai::Client::kAnthropicMinMaxTokens);

        Ai::SseParser refused(Ai::ApiFormat::Anthropic);
        refused.feed("data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"refusal\"}}\n\n");
        refused.finish();
        QVERIFY(!refused.errorText().isEmpty());
    }

    // 写入流程 / 变量会重新加载配置、停止正在运行的流程：确认卡片上要写明；没在运行、或者只读的操作不提
    void approvalWarnsWhenFlowRunning()
    {
        bool running = false;
        Ai::ToolHost host;
        host.isFlowRunning = [&running] { return running; };
        const Ai::ToolCall upsert{QStringLiteral("c1"), QStringLiteral("upsert_flow"),
                                  QJsonObject{{QStringLiteral("code"), QStringLiteral("flow A {\n    log \"x\"\n}\n")}}};
        const Ai::ToolCall variable{QStringLiteral("c2"), QStringLiteral("set_global_variable"),
                                    QJsonObject{{QStringLiteral("name"), QStringLiteral("N")}, {QStringLiteral("value"), QStringLiteral("1")}}};
        const Ai::ToolCall send{QStringLiteral("c3"), QStringLiteral("send_command"),
                                QJsonObject{{QStringLiteral("data"), QStringLiteral("AT")}}};
        QVERIFY(!Ai::describeApproval(upsert, host).contains(QStringLiteral("停止")));
        running = true;
        QVERIFY(Ai::describeApproval(upsert, host).contains(QStringLiteral("停止")));
        QVERIFY(Ai::describeApproval(variable, host).contains(QStringLiteral("停止")));
        QVERIFY(!Ai::describeApproval(send, host).contains(QStringLiteral("停止")));  // 发指令另有手动发送确认
        QVERIFY(!Ai::describeApproval(upsert).contains(QStringLiteral("停止")));       // 不知道运行状态时不提醒
    }

    // send_command：已保存的指令整条照用(校验、${value} 填值)；行尾写成字面的 "\\r\\n" 或 CRLF 也认得
    void sendCommandUsesSavedCommandFully()
    {
        CommandStore commands;
        Command speed;
        speed.name = QStringLiteral("转速");
        speed.format = Command::Format::Hex;
        speed.content = QStringLiteral("AA 55 ${value:i16le}");
        speed.checksum = Checksum::Type::Xor8;
        const QString id = commands.add(speed);
        QList<QByteArray> sent;
        Ai::ToolHost host;
        host.commands = &commands;
        host.sendToDevice = [&sent](const Command &cmd, QString *) {
            sent.append(cmd.payload());
            return true;
        };
        auto run = [&host](const QJsonObject &args) {
            return Ai::executeTool({QStringLiteral("c"), QStringLiteral("send_command"), args}, host);
        };
        QVERIFY(run({{QStringLiteral("command_id"), id}, {QStringLiteral("value"), QStringLiteral("900")}}).ok);
        QCOMPARE(sent.last().toHex(' '), QByteArray("aa 55 84 03 78"));
        QVERIFY(!run({{QStringLiteral("command_id"), id}}).ok);  // 缺值：不发半截
        QCOMPARE(sent.size(), 1);
        QVERIFY(run({{QStringLiteral("data"), QStringLiteral("SET_SPEED 900")}, {QStringLiteral("line_ending"), QStringLiteral("\\r\\n")}}).ok);
        QCOMPARE(sent.last(), QByteArray("SET_SPEED 900\r\n"));
        QVERIFY(run({{QStringLiteral("data"), QStringLiteral("A")}, {QStringLiteral("line_ending"), QStringLiteral("LF")}}).ok);
        QCOMPARE(sent.last(), QByteArray("A\n"));
        QVERIFY(run({{QStringLiteral("data"), QStringLiteral("B")}}).ok);
        QCOMPARE(sent.last(), QByteArray("B\r\n"));
        const QString preview = Ai::describeApproval({QStringLiteral("c"), QStringLiteral("manage_workspace_tile"),
                                                      QJsonObject{{QStringLiteral("action"), QStringLiteral("operate")},
                                                                  {QStringLiteral("tile"), QStringLiteral("SET_SPEED")},
                                                                  {QStringLiteral("value"), 900}}});
        QVERIFY2(preview.contains(QStringLiteral("SET_SPEED")) && preview.contains(QStringLiteral("900")), qPrintable(preview));
    }

    // AI 请求一个需要确认的操作时，在确认卡片上做出选择之前不能发新消息(对话记录里还缺这次操作的结果)
    void panelLocksInputWhileAwaitingApproval()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        FakeApi api({
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"t1\",\"type\":\"function\","
                           "\"function\":{\"name\":\"set_global_variable\",\"arguments\":\"{\\\"name\\\":\\\"N\\\",\\\"value\\\":\\\"1\\\"}\"}}]}}]}\n\n"
                           "data: [DONE]\n\n"),
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"已设置\"}}]}\n\ndata: [DONE]\n\n"),
        });
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        QVERIFY(panel.autoApprove());
        panel.setAutoApprove(false);  // 关闭全权模式：写操作必须弹出确认卡片并锁定输入
        auto *input = panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"));
        auto *send = panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"));
        QVERIFY(input && send);

        input->setPlainText(QStringLiteral("把 N 设成 1"));
        send->click();
        QPushButton *approve = nullptr;
        QTRY_VERIFY((approve = panel.findChild<QPushButton *>(QStringLiteral("aiApproveButton"))) != nullptr);
        QTRY_VERIFY(!send->isEnabled());
        QVERIFY(input->isReadOnly());
        input->setPlainText(QStringLiteral("再问一句"));
        QTest::keyClick(input, Qt::Key_Return);  // 按 Enter 也发不出去
        QCOMPARE(api.requests, 1);

        approve->click();
        QCOMPARE(store.variables().value(QStringLiteral("N")), QStringLiteral("1"));
        QTRY_COMPARE(api.requests, 2);           // 操作结果交回给 AI，继续这一轮
        QTRY_VERIFY(send->isEnabled() && send->text() == QStringLiteral("↑"));
        QVERIFY(!input->isReadOnly());
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());  // Windows / macOS 上存进了系统凭据库
    }

    // 回复文字平滑推出：一次收到一大段时不是一下子全部出现，而是逐步显示，最后完整显示
    void panelRevealsTextGradually()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        const QString full = QString(300, QChar(0x7532));  // 300 个「甲」
        FakeApi api({QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"%1\"}}]}\n\ndata: [DONE]\n\n").arg(full)});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("你好"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();

        // 回答的正文容器把已显示的文字记在 revealedText 属性里；正文按行拆成多个标签
        QWidget *body = nullptr;
        auto shownLength = [&panel, &body]() -> int {
            const auto bodies = panel.findChildren<QWidget *>(QStringLiteral("aiReplyBody"));
            if (bodies.isEmpty())
                return 0;
            body = bodies.last();
            return int(body->property("revealedText").toString().size());
        };
        // 推出过程中出现过半透明的字 / 像素马赛克解码态(FadeBlockLabel 的 fading 动态属性)
        bool sawFading = false;
        bool grabbedMosaic = false;
        auto sampleFading = [&] {
            if (!body)
                return;
            for (QLabel *label : body->findChildren<QLabel *>()) {
                if (label->property("fading").toBool()) {
                    sawFading = true;
                    if (!grabbedMosaic) {
                        const QPixmap pix = body->grab();
                        QVERIFY(!pix.isNull());
                        grabbedMosaic = true;
                    }
                }
            }
        };
        // 回复已经全部收到，但文字还在逐步显示：出现过「显示了一部分」的状态
        QTRY_VERIFY(shownLength() > 0);
        QVERIFY2(shownLength() < full.size(), qPrintable(QString::number(shownLength())));
        const int partial = shownLength();
        sampleFading();
        QTRY_VERIFY(shownLength() > partial);
        sampleFading();
        // 积压时加速：300 字最多约 kRevealCatchUpMs 多一点就显示完
        QTRY_COMPARE_WITH_TIMEOUT(shownLength(), int(full.size()), AgentPanel::kRevealCatchUpMs * 4);
        sampleFading();
        QVERIFY(sawFading);
        QVERIFY(grabbedMosaic);
        // 淡入结束后合并为单个纯文本标签，内容完整
        QTRY_VERIFY([&] {
            const auto labels = body->findChildren<QLabel *>();
            if (labels.isEmpty())
                return false;
            for (QLabel *label : labels)
                if (label->textFormat() != Qt::PlainText || label->property("fading").toBool())
                    return false;
            return true;
        }());
        QString shown;
        for (QLabel *label : body->findChildren<QLabel *>())
            shown += label->text();
        QCOMPARE(shown, full);
        // 「复制」：整段回答进剪贴板
        auto *copy = body->parentWidget()->findChild<QPushButton *>(QStringLiteral("aiCopyButton"));
        QVERIFY(copy);
        copy->click();
        QCOMPARE(QGuiApplication::clipboard()->text(), full);

        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());  // Windows / macOS 上存进了系统凭据库
    }

    // 多段回复逐字显示：正文高度只增不减(不回弹)，显示完换成普通标签时高度不跳
    void panelRevealKeepsHeightStable()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        QString full;
        for (int i = 0; i < 12; ++i)
            full += QString(37 + i * 5, QChar(0x7532)) + QStringLiteral(" word wrap %1\n").arg(i) + (i % 3 == 0 ? QStringLiteral("\n") : QString());
        full += QStringLiteral("end");
        QString escaped = full;
        escaped.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
        FakeApi api({QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"%1\"}}]}\n\ndata: [DONE]\n\n").arg(escaped)});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.resize(300, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("你好"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();

        QWidget *body = nullptr;
        QTRY_VERIFY((body = [&]() -> QWidget * {
            const auto bodies = panel.findChildren<QWidget *>(QStringLiteral("aiReplyBody"));
            return bodies.isEmpty() ? nullptr : bodies.last();
        }()));
        int lastHeight = 0;
        bool shrank = false;
        QElapsedTimer timeout;
        timeout.start();
        bool checkedInk = false;
        while (body->property("revealedText").toString() != full && timeout.elapsed() < 10000) {
            QTest::qWait(5);
            const int h = body->height();
            shrank = shrank || h < lastHeight;
            lastHeight = qMax(lastHeight, h);
            // 显示到后面几段时整块截图：中下部已经显示出来的段落要真的画出文字(曾经后面的段落被当成看不见跳过)
            if (!checkedInk && body->property("revealedText").toString().size() > full.size() * 4 / 5) {
                for (QLabel *label : body->findChildren<QLabel *>()) {
                    if (!label->property("fading").toBool() || label->height() < 200)
                        continue;
                    const QImage image = label->grab().toImage();
                    const QRgb background = image.pixel(image.width() - 1, 0);
                    int inkRows = 0;
                    for (int y = image.height() / 2; y < image.height() * 3 / 4; ++y) {
                        for (int x = 0; x < image.width(); ++x) {
                            if (image.pixel(x, y) != background) {
                                ++inkRows;
                                break;
                            }
                        }
                    }
                    QVERIFY2(inkRows > image.height() / 16, qPrintable(QString::number(inkRows)));
                    checkedInk = true;
                }
            }
        }
        QVERIFY(checkedInk);
        QCOMPARE(body->property("revealedText").toString(), full);
        QVERIFY(!shrank);
        QTRY_VERIFY([&] {
            for (QLabel *label : body->findChildren<QLabel *>())
                if (label->property("fading").toBool())
                    return false;
            return true;
        }());
        QTest::qWait(50);
        QCOMPARE(body->height(), lastHeight);
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
    }

    // HTTP 出错：中文说明可能的原因，附上服务商的原文；网页不贴源码；连不上时说明网络问题
    void httpErrorDescriptions()
    {
        const QString key = Ai::Client::describeHttpError(
            401, R"({"error":{"message":"Incorrect API key provided","type":"invalid_request_error"}})");
        QVERIFY2(key.contains(QStringLiteral("API Key")) && key.contains(QStringLiteral("401"))
                     && key.contains(QStringLiteral("Incorrect API key provided")),
                 qPrintable(key));
        const QString balance = Ai::Client::describeHttpError(402, R"({"message":"Insufficient Balance"})");
        QVERIFY2(balance.contains(QStringLiteral("余额")) && balance.contains(QStringLiteral("Insufficient Balance")), qPrintable(balance));
        const QString html = Ai::Client::describeHttpError(502, "<html><body><h1>502 Bad Gateway</h1></body></html>");
        QVERIFY2(html.contains(QStringLiteral("502")) && !html.contains(QStringLiteral("<html>")), qPrintable(html));
        QVERIFY(Ai::Client::describeHttpError(404, "model not found").contains(QStringLiteral("model not found")));
        const QString offline = Ai::Client::describeHttpError(0, QByteArray(), QStringLiteral("Connection refused"));
        QVERIFY2(offline.contains(QStringLiteral("网络")) && offline.contains(QStringLiteral("Connection refused")), qPrintable(offline));
    }

    // 系统提示词里的示例流程必须能被解析器接受(语法改了提示词跟着改)；概览里列出触发规则
    void promptExampleParsesAndOverviewListsRules()
    {
        Automation::Flow flow;
        QString error;
        int line = 0;
        QVERIFY2(Automation::FlowCode::parse(Ai::exampleFlowCode(), &flow, &error, &line),
                 qPrintable(QStringLiteral("%1 @%2").arg(error).arg(line)));
        QVERIFY(Ai::defaultSystemPrompt().contains(Ai::exampleFlowCode()));
        QVERIFY(Automation::validateFlows({flow}, nullptr).isEmpty());

        const QJsonObject config = QJsonDocument::fromJson(R"json({
            "flows": [{"id": "Upgrade", "steps": [{"type": "log", "message": "x"}]}],
            "rules": [{"id": "boot", "name": "开机升级", "condition": {"op": "contains", "expected": "BOOT"},
                       "startFlow": "Upgrade"}]})json").object();
        Automation::AutomationStore store;
        QStringList errors;
        QVERIFY2(store.load(config, nullptr, &errors), qPrintable(errors.join('\n')));
        Ai::ToolHost host;
        host.automation = &store;
        const auto overview = Ai::executeTool({QStringLiteral("c1"), QStringLiteral("get_automation_overview"), {}}, host);
        QVERIFY(overview.ok);
        QVERIFY2(overview.output.contains(QStringLiteral("## Rules")) && overview.output.contains(QStringLiteral("开机升级"))
                     && overview.output.contains(QStringLiteral("Upgrade")),
                 qPrintable(overview.output));
    }

    // API Key 保存后能读回来；有系统凭据库时不在本机设置里留明文。旧版本明文存在设置里的 Key 读的时候照样能用
    void apiKeyStorage()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_key"));
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());

        Ai::Config config;
        config.apiKey = QStringLiteral("sk-roundtrip");
        config.save();
        QCOMPARE(Ai::Config::load().apiKey, QStringLiteral("sk-roundtrip"));
        QString stored;
        if (Ai::SecretStore::preferred() && Ai::SecretStore::read(Ai::Config::apiKeySecretName(), &stored))
            QVERIFY(!QSettings().contains(QStringLiteral("ai/apiKey")));  // Windows：进了凭据管理器就不留明文
        if (!Ai::SecretStore::preferred())
            QVERIFY(!Ai::SecretStore::exists(Ai::Config::apiKeySecretName()));  // macOS / Linux：不存进凭据库

        // 旧版本：Key 明文在设置里
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
        QSettings().setValue(QStringLiteral("ai/apiKey"), QStringLiteral("sk-legacy"));
        QCOMPARE(Ai::Config::load().apiKey, QStringLiteral("sk-legacy"));
        QCOMPARE(Ai::Config::load().apiKey, QStringLiteral("sk-legacy"));  // 搬进凭据库后再读还是它

        // 只查有没有、不读 Key(启动和刷新状态时用)：知道有 Key，可以用；拿它保存其他设置时 Key 原样保留
        Ai::Config light = Ai::Config::load(false);
        QVERIFY(light.hasKey);
        QVERIFY(light.apiKey.isEmpty());
        QVERIFY(light.isReady() || light.baseUrl.isEmpty() || light.model.isEmpty());
        light.model = QStringLiteral("other-model");
        light.save();
        QCOMPARE(Ai::Config::load().apiKey, QStringLiteral("sk-legacy"));
        QCOMPARE(Ai::Config::load().model, QStringLiteral("other-model"));

        // 在设置页清空 Key(读出来的配置里有 Key)：真的删掉，两处都没有
        Ai::Config full = Ai::Config::load();
        QVERIFY(full.hasKey);
        full.apiKey.clear();
        full.save();
        QVERIFY(Ai::Config::load().apiKey.isEmpty());
        QVERIFY(!Ai::Config::load(false).hasKey);
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
    }

    // 新内容出现时滚动条平滑滑到底(经过中间位置)，不是一下子跳到底；用户滚了滚轮就不再自动跟随
    void panelScrollsSmoothly()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        QString lines;
        for (int i = 0; i < 60; ++i)
            lines += QStringLiteral("第 %1 行\\n").arg(i);
        const QString reply = QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"%1\"}}]}\n\ndata: [DONE]\n\n").arg(lines);
        FakeApi api({reply, reply});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.resize(320, 360);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QScrollBar *bar = panel.findChild<QScrollArea *>()->verticalScrollBar();
        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("你好"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();

        // 采样：内容在变长的过程中，出现过「已经离开原位、但还没到底」的中间位置
        bool sawMiddle = false;
        QElapsedTimer clock;
        clock.start();
        int previous = bar->value();
        bool movedBack = false;  // 自动跟随时位置往回跳(上下抽动)
        while (clock.elapsed() < 4000 && !(bar->maximum() > 0 && bar->value() == bar->maximum()
                                            && panel.findChildren<QLabel *>().size() > 0 && sawMiddle)) {
            QTest::qWait(4);
            if (bar->value() > 0 && bar->value() < bar->maximum())
                sawMiddle = true;
            if (bar->value() < previous)
                movedBack = true;
            previous = bar->value();
        }
        QVERIFY(!movedBack);
        QVERIFY(bar->maximum() > 0);
        QVERIFY(sawMiddle);
        QTRY_COMPARE(bar->value(), bar->maximum());  // 最后停在底部

        // AI 正在输出时用户往上滚：之后新出现的内容不再把视图拉回底部
        auto *input = panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"));
        auto *send = panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"));
        QTRY_COMPARE(send->text(), QStringLiteral("↑"));
        const int firstMax = bar->maximum();
        input->setPlainText(QStringLiteral("再来"));
        send->click();
        QTRY_VERIFY(bar->maximum() > firstMax + 40);  // 第二段回复开始出现
        QWheelEvent wheel(QPointF(10, 10), panel.mapToGlobal(QPointF(10, 10)), QPoint(), QPoint(0, 480),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(panel.findChild<QScrollArea *>()->viewport(), &wheel);
        QTRY_VERIFY(bar->value() < bar->maximum() - 24);
        const int userValue = bar->value();
        const int maxAtWheel = bar->maximum();
        QTRY_VERIFY(bar->maximum() > maxAtWheel + 40);  // 后面还在出新内容
        QTest::qWait(AgentPanel::kScrollAnimMs * 2);
        QCOMPARE(bar->value(), userValue);              // 视图停在用户翻到的位置
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
    }


    void codeCardFoldsWithoutTruncatingClipboard()
    {
        QWidget parent;
        const QString source = QStringLiteral("    /* test */\n").repeated(35) + "    return 0;";
        auto *card = agentCodeBlock("cpp", source, &parent);
        auto *view = card->findChild<QTextEdit *>("aiCodeView");
        auto *toggle = card->findChild<QPushButton *>("aiExpandCode");
        auto *copy = card->findChild<QPushButton *>("aiCopyCode");
        QVERIFY(view && toggle && copy);
        QCOMPARE(card->findChild<QLabel *>("aiCodeLanguage")->text(), "C++");
        QCOMPARE(view->document()->blockCount(), 18);
        copy->click();
        QCOMPARE(QGuiApplication::clipboard()->text(), source);
        toggle->click();
        QCOMPARE(view->toPlainText(), source);
        toggle->click();
        QCOMPARE(view->document()->blockCount(), 18);
        auto *diagram = agentCodeBlock("text", "  [ ch0 ]  [ ch1 ]", &parent);
        QCOMPARE(diagram->findChild<QTextEdit *>("aiCodeView")->toPlainText(), "  [ ch0 ]  [ ch1 ]");
        QVERIFY(!diagram->findChild<QPushButton *>("aiExpandCode"));
    }

    void panelRendersMarkdownAndCopiesSource()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_markdown"));
        QSettings().clear();
        QDir(Ai::ConversationStore().directory()).removeRecursively();
        const QString source = QStringLiteral("## 已连接\n\n- **测试数据**\n- 协议 `Modbus`\n\n"
                                              "|参数|数值|\n|---|---|\n|通道|46|\n\n"
                                              "```js\nreturn **literal**; // 0123456789abcdefghijklmnopqrstuvwxyz0123456789\n```\n\n"
                                              "![示意图](file:///missing.png) <b>原文</b>\n\n~~~~text\n  ch0   ch1\n~~~\n~~~~");
        const auto delta = QJsonDocument(QJsonObject{{"content", source}}).toJson(QJsonDocument::Compact);
        FakeApi api({QStringLiteral("data: {\"choices\":[{\"delta\":%1}]}\n\ndata: [DONE]\n\n")
                         .arg(QString::fromUtf8(delta))});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();
        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        for (bool restored : {false, true}) {
            AgentPanel panel(host);
            panel.resize(310, 520);
            panel.show();
            if (!restored) {
                panel.findChild<QPlainTextEdit *>("aiPromptInput")->setPlainText("**原样**");
                panel.findChild<QPushButton *>("aiSendButton")->click();
            }
            QTextEdit *reply = nullptr;
            QTRY_VERIFY((reply = panel.findChild<QTextEdit *>("aiMarkdownReply")));
            auto *doc = reply->document();
            QCOMPARE(doc->begin().blockFormat().headingLevel(), 2);
            auto bold = doc->find("测试数据");
            QVERIFY(bold.currentList());
            QVERIFY(bold.charFormat().fontWeight() >= QFont::Bold);
            QVERIFY(doc->find("46").currentTable());
            const auto parts = panel.findChildren<QTextEdit *>("aiMarkdownReply");
            QCOMPARE(parts.size(), 2);
            QVERIFY(parts.last()->toPlainText().contains("示意图"));
            QVERIFY(parts.last()->toPlainText().contains("<b>原文</b>"));
            const auto blocks = panel.findChildren<QTextEdit *>("aiCodeView");
            QCOMPARE(blocks.size(), 2);
            QCOMPARE(blocks.last()->toPlainText(), QStringLiteral("  ch0   ch1\n~~~"));
            const auto code = blocks.first();
            QCOMPARE(code->toPlainText(), QStringLiteral("return **literal**; // 0123456789abcdefghijklmnopqrstuvwxyz0123456789"));
            auto *copyCode = panel.findChild<QPushButton *>("aiCopyCode");
            QVERIFY(copyCode);
            QCOMPARE(copyCode->text(), QStringLiteral("复制代码"));
            copyCode->click();
            QCOMPARE(QGuiApplication::clipboard()->text(), code->toPlainText());
            QCOMPARE(copyCode->text(), QStringLiteral("已复制"));
            QTRY_VERIFY(!code->document()->begin().layout()->formats().isEmpty());
            QTRY_VERIFY(code->horizontalScrollBar()->maximum() > 0);
            QTRY_COMPARE(code->verticalScrollBar()->maximum(), 0);
            QTRY_COMPARE(reply->horizontalScrollBar()->maximum(), 0);
            QTRY_COMPARE(reply->verticalScrollBar()->maximum(), 0);
            panel.resize(900, 520);
            QTRY_COMPARE(code->horizontalScrollBar()->maximum(), 0);
            QTRY_COMPARE(code->verticalScrollBar()->maximum(), 0);
            panel.findChild<QPushButton *>("aiCopyButton")->click();
            QCOMPARE(QGuiApplication::clipboard()->text(), source);
        }
        QSettings().clear();
    }

    // 多行回答：每行一个标签(显示完的行不再重排，回答长了也不卡)；空行保留一行的高度；「复制」拿到原文
    void panelSplitsReplyIntoLines()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        FakeApi api({QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"第一行\\n\\n第三行 😀\"}}]}\n\ndata: [DONE]\n\n")});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("你好"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();
        const QString original = QStringLiteral("第一行\n\n第三行 😀");
        QWidget *body = nullptr;
        QTRY_VERIFY((body = panel.findChild<QWidget *>(QStringLiteral("aiReplyBody"))) != nullptr);
        QTRY_COMPARE(body->property("revealedText").toString(), original);
        QTRY_VERIFY([&] {
            const auto labels = body->findChildren<QLabel *>();
            return labels.size() == 1
                   && !labels.at(0)->property("fading").toBool()
                   && labels.at(0)->textFormat() == Qt::PlainText;
        }());
        const auto labels = body->findChildren<QLabel *>();
        QCOMPARE(labels.size(), 1);
        QCOMPARE(labels.at(0)->text(), original);
        QVERIFY(labels.at(0)->heightForWidth(200) >= labels.at(0)->fontMetrics().height() * 2);
        body->parentWidget()->findChild<QPushButton *>(QStringLiteral("aiCopyButton"))->click();
        QCOMPARE(QGuiApplication::clipboard()->text(), original);
        QSettings().clear();
    }

    // 往上只轻轻滚一点(离底部还很近)：后面新出的文字也不把视图拉回去，不会和自动跟随来回拉扯；
    // 自己滚回最底部后恢复跟随
    void panelSmallScrollUpStopsFollowing()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel"));
        QSettings().clear();
        QString reply;
        for (int i = 0; i < 80; ++i)
            reply += QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"第 %1 段第一行\\n第二行\\n第三行\\n\"}}]}\n\n\x01").arg(i);
        reply += QStringLiteral("data: [DONE]\n\n");
        FakeApi api({reply});
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-test");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.resize(320, 360);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto *area = panel.findChild<QScrollArea *>();
        QScrollBar *bar = area->verticalScrollBar();
        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("你好"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();
        // 已经在出字，而且自动跟随跟在底部附近
        QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() > 200 && bar->maximum() - bar->value() < 16, 8000);

        // 触控板往上轻轻一下：只有几个像素
        QWheelEvent wheel(QPointF(10, 10), panel.mapToGlobal(QPointF(10, 10)), QPoint(0, 6), QPoint(0, 15),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(area->viewport(), &wheel);
        const int userValue = bar->value();
        const int maxAtWheel = bar->maximum();
        QVERIFY(bar->maximum() - userValue < 24);         // 离底部还很近(旧版本仍会当成「停在底部」)
        QTRY_VERIFY(bar->maximum() > maxAtWheel + 60);  // 后面还在出字
        QTest::qWait(AgentPanel::kScrollAnimMs * 2);
        QCOMPARE(bar->value(), userValue);

        // 自己滚回最底部：恢复跟随
        bar->setValue(bar->maximum());
        const int maxAtResume = bar->maximum();
        // 还有新内容就应该跟上(内容还在长时会落后几个像素)；回复恰好已经发完就停在底部
        if (QTest::qWaitFor([&] { return bar->maximum() > maxAtResume + 40; }, 3000))
            QTRY_VERIFY(bar->maximum() - bar->value() < 24);
        else
            QCOMPARE(bar->value(), bar->maximum());
        QSettings().clear();
    }

    void agentToolsValidateAndUpsert()
    {
        // 只读工具免审批，写 / 硬件工具必须审批
        QVERIFY(!Ai::toolRequiresApproval(QStringLiteral("get_automation_overview")));
        QVERIFY(!Ai::toolRequiresApproval(QStringLiteral("validate_flow_code")));
        QVERIFY(!Ai::toolRequiresApproval(QStringLiteral("get_channels")));
        QVERIFY(!Ai::toolRequiresApproval(QStringLiteral("get_recent_terminal")));
        QVERIFY(Ai::toolRequiresApproval(QStringLiteral("upsert_flow")));
        QVERIFY(Ai::toolRequiresApproval(QStringLiteral("set_global_variable")));
        QVERIFY(Ai::toolRequiresApproval(QStringLiteral("send_command")));
        QVERIFY(Ai::toolRequiresApproval(QStringLiteral("run_flow")));

        Automation::AutomationStore store;
        CommandStore commands;
        FileStore files;

        Ai::ToolHost host;
        host.automation = &store;
        host.commands = &commands;
        host.files = &files;
        host.readChannels = []() -> QList<QPair<QString, double>> {
            return {{QStringLiteral("VBUS"), 12.34}, {QStringLiteral("TEMP"), 36.5}};
        };
        host.readRecentTerminal = [](int maxLines) -> QStringList {
            QStringList lines = {QStringLiteral("→ AT"), QStringLiteral("← OK")};
            return lines.mid(qMax(0, int(lines.size()) - maxLines));
        };

        // 1. validate_flow_code（有效）
        const QString validCode = QStringLiteral(
            "flow \"握手测试\" {\n"
            "    send \"AT\" line=\"\\r\\n\"\n"
            "    wait contains \"OK\" timeout 1s\n"
            "}\n");
        const auto valOk = Ai::executeTool(
            {QStringLiteral("c1"), QStringLiteral("validate_flow_code"),
             QJsonObject{{QStringLiteral("code"), validCode}}},
            host);
        QVERIFY2(valOk.ok, qPrintable(valOk.output));

        // 2. validate_flow_code（语法错误）
        const auto valBad = Ai::executeTool(
            {QStringLiteral("c2"), QStringLiteral("validate_flow_code"),
             QJsonObject{{QStringLiteral("code"), QStringLiteral("flow \"坏\" {\n  unknown_stmt\n}")}}},
            host);
        QVERIFY(!valBad.ok);

        // 3. upsert_flow 新建
        const auto up1 = Ai::executeTool(
            {QStringLiteral("c3"), QStringLiteral("upsert_flow"),
             QJsonObject{{QStringLiteral("code"), validCode}}},
            host);
        QVERIFY2(up1.ok, qPrintable(up1.output));
        QCOMPARE(store.flows().size(), 1);
        QCOMPARE(store.flows().at(0).name, QStringLiteral("握手测试"));

        // 4. upsert_flow 同名更新（不重复创建）
        const QString updatedCode = QStringLiteral(
            "flow \"握手测试\" {\n"
            "    send \"AT+VER\" line=\"\\r\\n\"\n"
            "    wait contains \"OK\" timeout 2s\n"
            "}\n");
        const auto up2 = Ai::executeTool(
            {QStringLiteral("c4"), QStringLiteral("upsert_flow"),
             QJsonObject{{QStringLiteral("code"), updatedCode}}},
            host);
        QVERIFY2(up2.ok, qPrintable(up2.output));
        QCOMPARE(store.flows().size(), 1);

        // 5. set_global_variable
        const auto varRes = Ai::executeTool(
            {QStringLiteral("c5"), QStringLiteral("set_global_variable"),
             QJsonObject{{QStringLiteral("name"), QStringLiteral("TARGET_V")},
                         {QStringLiteral("value"), QStringLiteral("12.0")}}},
            host);
        QVERIFY2(varRes.ok, qPrintable(varRes.output));
        QCOMPARE(store.variables().value(QStringLiteral("TARGET_V")), QStringLiteral("12.0"));

        // 6. get_automation_overview / get_channels / get_recent_terminal
        const auto overview = Ai::executeTool({QStringLiteral("c6"), QStringLiteral("get_automation_overview"), {}}, host);
        QVERIFY(overview.ok);
        QVERIFY(overview.output.contains(QStringLiteral("握手测试")));
        QVERIFY(overview.output.contains(QStringLiteral("TARGET_V")));
        // 收藏的文件 AI 看得到，也能用 update_file 收藏 / 取消
        {
            FileEntry clip;
            clip.id = QStringLiteral("clip1");
            clip.name = QStringLiteral("录像");
            clip.path = QStringLiteral("/tmp/clip.mp4");
            clip.favorite = true;
            files.add(clip);
            const auto listed = Ai::executeTool({QStringLiteral("c6b"), QStringLiteral("get_automation_overview"), {}}, host);
            QVERIFY2(listed.output.contains(QStringLiteral("[clip1] ★ 录像")), qPrintable(listed.output));
            QVERIFY(listed.output.contains(QStringLiteral(", favorite")));
            QVERIFY(Ai::executeTool({QStringLiteral("c6c"), QStringLiteral("manage_files_and_recording"),
                                     QJsonObject{{QStringLiteral("action"), QStringLiteral("update_file")},
                                                 {QStringLiteral("id"), QStringLiteral("clip1")},
                                                 {QStringLiteral("favorite"), false}}},
                                    host).ok);
            QVERIFY(!files.at(files.indexOf(QStringLiteral("clip1"))).favorite);
            files.remove(files.indexOf(QStringLiteral("clip1")));
        }

        const auto ch = Ai::executeTool({QStringLiteral("c7"), QStringLiteral("get_channels"), {}}, host);
        QVERIFY(ch.ok);
        QVERIFY(ch.output.contains(QStringLiteral("VBUS")));

        const auto term = Ai::executeTool({QStringLiteral("c8"), QStringLiteral("get_recent_terminal"),
                                           QJsonObject{{QStringLiteral("lines"), 1}}},
                                          host);
        QVERIFY(term.ok);
        QCOMPARE(term.output, QStringLiteral("← OK"));
    }

    // 默认开启「全权自动执行」：写操作免确认卡片直接执行并继续把结果交回模型
    void panelAutoApproveExecutesDirectly()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_panel_auto"));
        QSettings().clear();
        FakeApi api({
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"t1\",\"type\":\"function\","
                           "\"function\":{\"name\":\"set_global_variable\",\"arguments\":\"{\\\"name\\\":\\\"POWER\\\",\\\"value\\\":\\\"ON\\\"}\"}}]}}]}\n\n"
                           "data: [DONE]\n\n"),
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"已完成\"}}]}\n\ndata: [DONE]\n\n"),
        });
        Ai::Config config;
        config.providerId = QStringLiteral("custom");
        config.baseUrl = api.baseUrl();
        config.model = QStringLiteral("fake");
        config.apiKey = QStringLiteral("sk-auto");
        config.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        QVERIFY(panel.autoApprove());

        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("设置 POWER"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();

        QTRY_COMPARE(api.requests, 2);
        QCOMPARE(store.variables().value(QStringLiteral("POWER")), QStringLiteral("ON"));
        QVERIFY(panel.findChild<QPushButton *>(QStringLiteral("aiApproveButton")) == nullptr);
        QTRY_COMPARE(panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->text(), QStringLiteral("↑"));
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
    }

    // 清空 Key 时 isReady() 必须拦截；审批期间调用 refreshConfig() 后批准继续请求不能丢 Key
    void configIsReadyAndRefreshDuringApproval()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_ai_keycheck"));
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());

        Ai::Config cleared;
        cleared.providerId = QStringLiteral("deepseek");
        cleared.baseUrl = QStringLiteral("https://api.deepseek.com/v1");
        cleared.model = QStringLiteral("deepseek-chat");
        cleared.apiKey.clear();
        cleared.keyLoaded = true;
        cleared.hasKey = true;  // 即使残留旧 hasKey=true，keyLoaded=true 且 apiKey 为空也不应放行
        QString reason;
        QVERIFY(!cleared.isReady(&reason));

        FakeApi api({
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"t1\",\"type\":\"function\","
                           "\"function\":{\"name\":\"set_global_variable\",\"arguments\":\"{\\\"name\\\":\\\"V\\\",\\\"value\\\":\\\"42\\\"}\"}}]}}]}\n\n"
                           "data: [DONE]\n\n"),
            QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"OK\"}}]}\n\ndata: [DONE]\n\n"),
        });
        Ai::Config cfg;
        cfg.providerId = QStringLiteral("custom");
        cfg.baseUrl = api.baseUrl();
        cfg.model = QStringLiteral("fake");
        cfg.apiKey = QStringLiteral("sk-keep-me");
        cfg.save();

        Automation::AutomationStore store;
        Ai::ToolHost host;
        host.automation = &store;
        AgentPanel panel(host);
        panel.setAutoApprove(false);

        panel.findChild<QPlainTextEdit *>(QStringLiteral("aiPromptInput"))->setPlainText(QStringLiteral("设置 V"));
        panel.findChild<QPushButton *>(QStringLiteral("aiSendButton"))->click();
        QPushButton *approve = nullptr;
        QTRY_VERIFY((approve = panel.findChild<QPushButton *>(QStringLiteral("aiApproveButton"))) != nullptr);

        // 模拟审批期间打开设置并取消（会触发 refreshConfig -> load(false)）
        panel.refreshConfig();
        approve->click();
        QTRY_COMPARE(api.requests, 2);
        QCOMPARE(api.authHeaders.size(), 2);
        QCOMPARE(api.authHeaders.at(0), QStringLiteral("Bearer sk-keep-me"));
        QCOMPARE(api.authHeaders.at(1), QStringLiteral("Bearer sk-keep-me"));
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());
    }

    // Anthropic：连续 user / tool+user 自动合并、空 assistant 被跳过
    void anthropicConsecutiveUsersAndEmptyReply()
    {
        Ai::Config cfg;
        cfg.format = Ai::ApiFormat::Anthropic;
        cfg.model = QStringLiteral("claude-opus-5-5");
        const QList<Ai::Message> history = {
            {QStringLiteral("user"), QStringLiteral("第一问"), {}, {}, {}, {}},
            {QStringLiteral("assistant"), QString(), {}, {}, {}, {}},  // 空 assistant 应被跳过
            {QStringLiteral("tool"), QStringLiteral("tool-out"), {}, QStringLiteral("call_1"), QStringLiteral("get_channels"), {}},
            {QStringLiteral("user"), QStringLiteral("追问"), {}, {}, {}, {}},
        };
        const QJsonObject payload = Ai::Client::buildAnthropicPayload(cfg, history, {}, true);
        const QJsonArray msgs = payload.value(QStringLiteral("messages")).toArray();
        QCOMPARE(msgs.size(), 1);
        QCOMPARE(msgs.at(0).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("user"));
        const QJsonArray blocks = msgs.at(0).toObject().value(QStringLiteral("content")).toArray();
        QCOMPARE(blocks.size(), 3);
        QCOMPARE(blocks.at(0).toObject().value(QStringLiteral("text")).toString(), QStringLiteral("第一问"));
        QCOMPARE(blocks.at(1).toObject().value(QStringLiteral("type")).toString(), QStringLiteral("tool_result"));
        QCOMPARE(blocks.at(2).toObject().value(QStringLiteral("text")).toString(), QStringLiteral("追问"));
    }

    // 全权工具集覆盖验证：工作台、连接/协议、指令、通道/JS function、自定义协议、时间窗、规则/方案、文件/设置
    void fullControlToolsCoverage()
    {
        Automation::AutomationStore automation;
        CommandStore commands;
        FileStore files;
        Automation::ProfileStore profiles(&automation, &files, &commands);
        CommandLoop cmdLoop(&commands);
        ChannelStore channels;
        channels.ensureActualChannels(2);
        channels.appendFrames({{1.0f, 2.0f}, {3.0f, 4.0f}});
        FunctionManager functions(&channels);
        CustomProtocolStore protocols;
        ChannelProfiles channelProfiles;
        TimeWindow timeWindow(&channels);
        FrameLog frameLog;

        bool frameCapture = false;
        QString uiLog;
        QJsonObject fakeWorkspace{
            {QStringLiteral("currentPage"), 0},
            {QStringLiteral("pages"), QJsonArray{QJsonObject{{QStringLiteral("index"), 0}, {QStringLiteral("name"), QStringLiteral("P1")}}}}
        };

        Ai::ToolHost host;
        host.automation = &automation;
        host.profiles = &profiles;
        host.commands = &commands;
        host.commandLoop = &cmdLoop;
        host.files = &files;
        host.channels = &channels;
        host.functions = &functions;
        host.protocols = &protocols;
        host.channelProfiles = &channelProfiles;
        host.timeWindow = &timeWindow;
        host.frameLog = &frameLog;
        host.readAppState = [] { return QJsonObject{{QStringLiteral("ok"), true}}; };
        host.readWorkspaceLayout = [&fakeWorkspace] { return fakeWorkspace; };
        host.setFrameCapture = [&frameCapture, &frameLog](bool on) {
            if (on != frameCapture) {
                frameCapture = on;
                if (on) frameLog.acquire();
                else frameLog.release();
            }
            return true;
        };
        host.controlWorkspace = [&uiLog](const QString &action, const QJsonObject &args, QJsonObject *res, QString *) {
            uiLog = action + QStringLiteral(":") + args.value(QStringLiteral("preset")).toString();
            if (res) res->insert(QStringLiteral("action"), action);
            return true;
        };
        host.controlConnection = [&uiLog](const QString &action, const QString &kind, const QJsonObject &, const QString &proto, QString *) {
            uiLog = action + QStringLiteral("/") + kind + QStringLiteral("/") + proto;
            return true;
        };
        host.controlUiAndSettings = [&uiLog](const QString &action, const QJsonObject &, QJsonObject *, QString *) {
            uiLog = action;
            return true;
        };
        host.controlTransferAndRecording = [&uiLog](const QString &action, const QJsonObject &, QJsonObject *, QString *) {
            uiLog = action;
            return true;
        };
        host.manageChannelSend = [&uiLog](const QString &action, const QJsonObject &, QString *) {
            uiLog = action;
            return true;
        };

        QVERIFY(Ai::executeTool({QStringLiteral("1"), QStringLiteral("get_app_state"), {}}, host).ok);
        QVERIFY(Ai::executeTool({QStringLiteral("2"), QStringLiteral("get_workspace_layout"), {}}, host).ok);
        const auto chSamples = Ai::executeTool(
            {QStringLiteral("3"), QStringLiteral("get_channels"),
             QJsonObject{{QStringLiteral("channel"), QStringLiteral("0")}, {QStringLiteral("samples"), 2}}},
            host);
        QVERIFY2(chSamples.ok && chSamples.output.contains(QStringLiteral("avg")), qPrintable(chSamples.output));

        QVERIFY(Ai::executeTool({QStringLiteral("4"), QStringLiteral("get_recent_frames"),
                                 QJsonObject{{QStringLiteral("enable_capture"), true}, {QStringLiteral("count"), 5}}},
                                host).ok);
        QVERIFY(frameCapture);

        QVERIFY(Ai::executeTool({QStringLiteral("5"), QStringLiteral("manage_workspace_tile"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("arrange")},
                                             {QStringLiteral("preset"), QStringLiteral("left_right")}}},
                                host).ok);
        QCOMPARE(uiLog, QStringLiteral("tile.arrange:left_right"));

        QVERIFY(Ai::executeTool({QStringLiteral("6"), QStringLiteral("control_connection"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("set_protocol")},
                                             {QStringLiteral("protocol"), QStringLiteral("justfloat")}}},
                                host).ok);
        QCOMPARE(uiLog, QStringLiteral("set_protocol//justfloat"));

        QVERIFY2(Ai::executeTool({QStringLiteral("7"), QStringLiteral("manage_commands"),
                                  QJsonObject{{QStringLiteral("action"), QStringLiteral("upsert")},
                                              {QStringLiteral("id"), QStringLiteral("cmd1")},
                                              {QStringLiteral("name"), QStringLiteral("Reset")},
                                              {QStringLiteral("content"), QStringLiteral("RST")}}},
                                 host).ok,
                 "manage_commands upsert failed");
        QCOMPARE(commands.count(), 1);

        QVERIFY(Ai::executeTool({QStringLiteral("8"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("rename")},
                                             {QStringLiteral("channel"), QStringLiteral("0")},
                                             {QStringLiteral("name"), QStringLiteral("VBUS")}}},
                                host).ok);
        QCOMPARE(channels.channel(0).name, QStringLiteral("VBUS"));

        const auto fnRes = Ai::executeTool(
            {QStringLiteral("9"), QStringLiteral("manage_function"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("add")},
                         {QStringLiteral("definition"), QJsonObject{
                             {QStringLiteral("name"), QStringLiteral("Double")},
                             {QStringLiteral("code"), QStringLiteral("VBUS * 2")},
                             {QStringLiteral("outputs"), QJsonArray{QJsonObject{{QStringLiteral("key"), QStringLiteral("value")},
                                                                                {QStringLiteral("name"), QStringLiteral("VBUSx2")}}}}}}}},
            host);
        QVERIFY2(fnRes.ok, qPrintable(fnRes.output));
        QCOMPARE(functions.functionCount(), 1);

        const auto protoRes = Ai::executeTool(
            {QStringLiteral("10"), QStringLiteral("manage_custom_protocol"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("upsert")},
                         {QStringLiteral("definition"), QJsonObject{
                             {QStringLiteral("name"), QStringLiteral("MyText")},
                             {QStringLiteral("format"), QStringLiteral("text")},
                             {QStringLiteral("templates"), QJsonArray{QStringLiteral("v={V:V}")}}}}}},
            host);
        QVERIFY2(protoRes.ok, qPrintable(protoRes.output));
        QCOMPARE(protocols.count(), 1);

        QVERIFY(Ai::executeTool({QStringLiteral("11"), QStringLiteral("control_time_window"),
                                 QJsonObject{{QStringLiteral("paused"), true},
                                             {QStringLiteral("window_frames"), 2000},
                                             {QStringLiteral("cursors_shown"), true}}},
                                host).ok);
        QVERIFY(timeWindow.isPaused());
        QCOMPARE(timeWindow.size(), 2000);
        QVERIFY(timeWindow.cursorsShown());

        QVERIFY(Ai::executeTool({QStringLiteral("12"), QStringLiteral("get_functions_and_protocols"), {}}, host).ok);
        QVERIFY(Ai::executeTool({QStringLiteral("13"), QStringLiteral("manage_files_and_recording"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("start_recording")}}},
                                host).ok);
        QVERIFY(Ai::executeTool({QStringLiteral("14"), QStringLiteral("control_ui_and_settings"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("set_theme")},
                                             {QStringLiteral("mode"), QStringLiteral("light")}}},
                                host).ok);
        QCOMPARE(uiLog, QStringLiteral("set_theme"));

        // 按本地时间切换 AI 欢迎页问候语
        QCOMPARE(AgentPanel::greetingForHour(6), QStringLiteral("早上好，今天想做什么？"));
        QCOMPARE(AgentPanel::greetingForHour(10), QStringLiteral("上午好，今天想做什么？"));
        QCOMPARE(AgentPanel::greetingForHour(12), QStringLiteral("中午好，需要协助什么？"));
        QCOMPARE(AgentPanel::greetingForHour(15), QStringLiteral("下午好，现在想做什么？"));
        QCOMPARE(AgentPanel::greetingForHour(20), QStringLiteral("晚上好，今晚想做什么？"));
        QCOMPARE(AgentPanel::greetingForHour(1), QStringLiteral("夜深了，还在忙什么？"));

        // 只读工具 compute_checksum：CRC-32 校验与期望值比对
        QVERIFY(!Ai::toolRequiresApproval(QStringLiteral("compute_checksum")));
        const auto crcOk = Ai::executeTool(
            {QStringLiteral("15"), QStringLiteral("compute_checksum"),
             QJsonObject{{QStringLiteral("preset"), QStringLiteral("CRC-32")},
                         {QStringLiteral("text"), QStringLiteral("123456789")},
                         {QStringLiteral("expected"), QStringLiteral("CBF43926")}}},
            host);
        QVERIFY2(crcOk.ok, qPrintable(crcOk.output));
        QVERIFY(crcOk.output.contains(QStringLiteral("\"matched\": true")));
        const auto crcHexFail = Ai::executeTool(
            {QStringLiteral("16"), QStringLiteral("compute_checksum"),
             QJsonObject{{QStringLiteral("preset"), QStringLiteral("CRC-16/MODBUS")},
                         {QStringLiteral("hex"), QStringLiteral("31 32 33 34 35 36 37 38 39")},
                         {QStringLiteral("expected"), QStringLiteral("0000")}}},
            host);
        QVERIFY2(crcHexFail.ok, qPrintable(crcHexFail.output));
        QVERIFY(crcHexFail.output.contains(QStringLiteral("\"value\": \"4B37\"")));
        QVERIFY(crcHexFail.output.contains(QStringLiteral("\"matched\": false")));

        // manage_channels 通道模板扩展（保存、独立 #ID、复制、导出/导入、自动模式）
        QVERIFY(Ai::executeTool({QStringLiteral("17"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("save_channel_profile")},
                                             {QStringLiteral("profile_id"), QStringLiteral("模板A")},
                                             {QStringLiteral("device_id"), QStringLiteral("dev-a")}}},
                                host).ok);
        QCOMPARE(channelProfiles.current(), QStringLiteral("模板A"));
        QCOMPARE(channelProfiles.profile(QStringLiteral("模板A"))->deviceId, QStringLiteral("dev-a"));
        QVERIFY(Ai::executeTool({QStringLiteral("18"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("copy_channel_profile")},
                                             {QStringLiteral("profile_id"), QStringLiteral("模板A")},
                                             {QStringLiteral("new_name"), QStringLiteral("模板B")}}},
                                host).ok);
        QVERIFY(channelProfiles.profile(QStringLiteral("模板B")) != nullptr);
        QVERIFY(channelProfiles.profile(QStringLiteral("模板B"))->deviceId.isEmpty());
        QVERIFY(Ai::executeTool({QStringLiteral("19"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("set_channel_profile_device_id")},
                                             {QStringLiteral("profile_id"), QStringLiteral("模板B")},
                                             {QStringLiteral("device_id"), QStringLiteral("dev-b")}}},
                                host).ok);
        QCOMPARE(channelProfiles.profile(QStringLiteral("模板B"))->deviceId, QStringLiteral("dev-b"));
        const auto expRes = Ai::executeTool({QStringLiteral("20"), QStringLiteral("manage_channels"),
                                             QJsonObject{{QStringLiteral("action"), QStringLiteral("export_channel_profile")},
                                                         {QStringLiteral("profile_id"), QStringLiteral("模板B")}}},
                                            host);
        QVERIFY2(expRes.ok && expRes.output.contains(QStringLiteral("dev-b")), qPrintable(expRes.output));
        const QJsonObject importedJson = QJsonDocument::fromJson(expRes.output.toUtf8()).object();
        QVERIFY(Ai::executeTool({QStringLiteral("21"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("import_channel_profile")},
                                             {QStringLiteral("template_json"), importedJson},
                                             {QStringLiteral("new_name"), QStringLiteral("模板C")}}},
                                host).ok);
        QCOMPARE(channelProfiles.profile(QStringLiteral("模板C"))->deviceId, QStringLiteral("dev-b"));
        QVERIFY(Ai::executeTool({QStringLiteral("22"), QStringLiteral("manage_channels"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("select_channel_profile_auto")}}},
                                host).ok);
        QVERIFY(channelProfiles.autoFollow());

        // control_connection & control_ui_and_settings 新增动作转发
        QVERIFY(Ai::executeTool({QStringLiteral("23"), QStringLiteral("control_connection"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("reset_modbus_stats")}}},
                                host).ok);
        QCOMPARE(uiLog, QStringLiteral("reset_modbus_stats//"));
        QVERIFY(Ai::executeTool({QStringLiteral("24"), QStringLiteral("control_ui_and_settings"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("list_shortcuts")}}},
                                host).ok);
        QCOMPARE(uiLog, QStringLiteral("list_shortcuts"));

        // 文件区三种文件不混放：不能往在线文件夹里加导入的文件、建子文件夹
        files.addFolder(QStringLiteral("云"));
        files.setFolderRemote(QStringLiteral("云"), QStringLiteral("c1:/"));
        const auto addInto = Ai::executeTool(
            {QStringLiteral("g1"), QStringLiteral("manage_files_and_recording"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("add_file")},
                         {QStringLiteral("path"), QStringLiteral("/tmp/x.bin")},
                         {QStringLiteral("folder"), QStringLiteral("云")}}},
            host);
        QVERIFY(!addInto.ok);
        QVERIFY2(addInto.output.contains(QStringLiteral("online folders")), qPrintable(addInto.output));
        const auto folderInto = Ai::executeTool(
            {QStringLiteral("g2"), QStringLiteral("manage_files_and_recording"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("add_folder")},
                         {QStringLiteral("name"), QStringLiteral("子")},
                         {QStringLiteral("parent_folder"), QStringLiteral("云")}}},
            host);
        QVERIFY(!folderInto.ok);
        QVERIFY2(folderInto.output.contains(QStringLiteral("online folders")), qPrintable(folderInto.output));
        QVERIFY(!files.folders().contains(QStringLiteral("云/子")));
    }

    void httpRequestAndLocalFilesTools()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QByteArray fakeImage("\x89PNG\r\n\x1a\n\x00\x01\x02\x03", 12);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (QTcpSocket *sock = server.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, fakeImage] {
                    const QByteArray req = sock->readAll();
                    if (req.startsWith("GET /api ")) {
                        const QByteArray body = R"({"title":"Bing Daily","url":"/img.bin"})";
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                    + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    } else if (req.startsWith("GET /img.bin ")) {
                        sock->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: "
                                    + QByteArray::number(fakeImage.size()) + "\r\nConnection: close\r\n\r\n" + fakeImage);
                    } else {
                        sock->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    }
                    sock->disconnectFromHost();
                });
            }
        });

        const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
        Ai::ToolHost host;

        // 1. JSON API GET
        const auto apiRes = Ai::executeTool(
            {QStringLiteral("h1"), QStringLiteral("http_request"),
             QJsonObject{{QStringLiteral("url"), base + QStringLiteral("/api")}}},
            host);
        QVERIFY2(apiRes.ok, qPrintable(apiRes.output));
        QVERIFY(apiRes.output.contains(QStringLiteral("Bing Daily")));

        // 2. Binary download to disk
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString imgPath = dir.filePath(QStringLiteral("wallpaper.png"));
        const auto dlRes = Ai::executeTool(
            {QStringLiteral("h2"), QStringLiteral("http_request"),
             QJsonObject{{QStringLiteral("url"), base + QStringLiteral("/img.bin")},
                         {QStringLiteral("save_to"), imgPath}}},
            host);
        QVERIFY2(dlRes.ok, qPrintable(dlRes.output));
        QFile savedImg(imgPath);
        QVERIFY(savedImg.open(QIODevice::ReadOnly));
        QCOMPARE(savedImg.readAll(), fakeImage);

        // 3. Reject unsupported scheme
        const auto badUrl = Ai::executeTool(
            {QStringLiteral("h3"), QStringLiteral("http_request"),
             QJsonObject{{QStringLiteral("url"), QStringLiteral("file:///etc/passwd")}}},
            host);
        QVERIFY(!badUrl.ok);

        // 4. Local file write/read/list/delete
        const QString txtPath = dir.filePath(QStringLiteral("sub/note.txt"));
        QVERIFY(Ai::executeTool({QStringLiteral("f1"), QStringLiteral("manage_local_files"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("write")},
                                             {QStringLiteral("path"), txtPath},
                                             {QStringLiteral("content"), QStringLiteral("hello velix")}}},
                                host).ok);
        const auto readRes = Ai::executeTool(
            {QStringLiteral("f2"), QStringLiteral("manage_local_files"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("read")},
                         {QStringLiteral("path"), txtPath}}},
            host);
        QVERIFY(readRes.ok && readRes.output.contains(QStringLiteral("hello velix")));
        const auto listRes = Ai::executeTool(
            {QStringLiteral("f3"), QStringLiteral("manage_local_files"),
             QJsonObject{{QStringLiteral("action"), QStringLiteral("list")},
                         {QStringLiteral("path"), dir.filePath(QStringLiteral("sub"))}}},
            host);
        QVERIFY(listRes.ok && listRes.output.contains(QStringLiteral("note.txt")));
        QVERIFY(Ai::executeTool({QStringLiteral("f4"), QStringLiteral("manage_local_files"),
                                 QJsonObject{{QStringLiteral("action"), QStringLiteral("delete")},
                                             {QStringLiteral("path"), txtPath}}},
                                host).ok);
        QVERIFY(!QFile::exists(txtPath));
    }
};

QTEST_MAIN(TestAi)
#include "tst_ai.moc"
