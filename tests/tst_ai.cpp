#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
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

#include "ai/agenttools.h"
#include "ai/aiclient.h"
#include "ai/aiconfig.h"
#include "ai/secretstore.h"
#include "automation/automationstore.h"
#include "automation/flowvalidator.h"
#include "automation/flowcode.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "ui/agentpanel.h"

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

private:
    QTcpServer m_server;
    QStringList m_replies;
};

} // namespace

class TestAi : public QObject
{
    Q_OBJECT

private slots:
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
        QTRY_VERIFY(send->isEnabled() && send->text() == QStringLiteral("发送"));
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
        // 推出过程中出现过半透明的字(淡入)
        bool sawFading = false;
        auto sampleFading = [&] {
            if (!body)
                return;
            for (QLabel *label : body->findChildren<QLabel *>())
                if (label->textFormat() == Qt::RichText && label->text().contains(QStringLiteral("rgba(")))
                    sawFading = true;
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
        // 淡入结束后每行都是普通文字，内容完整
        QTRY_VERIFY([&] {
            for (QLabel *label : body->findChildren<QLabel *>())
                if (label->textFormat() != Qt::PlainText)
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

        // Qt 的富文本认 rgba() 颜色(淡入靠它)
        QTextDocument doc;
        doc.setHtml(QStringLiteral("<span style=\"color:rgba(10,20,30,64)\">x</span>"));
        QTextCursor cursor(&doc);
        cursor.movePosition(QTextCursor::Right);
        QCOMPARE(cursor.charFormat().foreground().color().alpha(), 64);
        QSettings().clear();
        Ai::SecretStore::remove(Ai::Config::apiKeySecretName());  // Windows / macOS 上存进了系统凭据库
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
        QTRY_COMPARE(send->text(), QStringLiteral("发送"));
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
            for (QLabel *label : body->findChildren<QLabel *>())
                if (label->textFormat() != Qt::PlainText)
                    return false;
            return true;
        }());
        const auto labels = body->findChildren<QLabel *>();
        QCOMPARE(labels.size(), 3);
        QCOMPARE(labels.at(0)->text(), QStringLiteral("第一行"));
        QCOMPARE(labels.at(1)->text(), QStringLiteral(" "));       // 空行：一个空格，保留一行高度
        QCOMPARE(labels.at(2)->text(), QStringLiteral("第三行 😀"));  // 四字节的表情没有被拆开
        QVERIFY(labels.at(1)->heightForWidth(200) > 0);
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

        const auto ch = Ai::executeTool({QStringLiteral("c7"), QStringLiteral("get_channels"), {}}, host);
        QVERIFY(ch.ok);
        QVERIFY(ch.output.contains(QStringLiteral("VBUS")));

        const auto term = Ai::executeTool({QStringLiteral("c8"), QStringLiteral("get_recent_terminal"),
                                           QJsonObject{{QStringLiteral("max_lines"), 10}}},
                                          host);
        QVERIFY(term.ok);
        QVERIFY(term.output.contains(QStringLiteral("AT")));
    }
};

QTEST_MAIN(TestAi)
#include "tst_ai.moc"
