#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include "comm/customprotocol.h"
#include "comm/protocolparser.h"
#include "comm/scriptprotocol.h"
#include "data/channelstore.h"
#include "data/commandregistry.h"
#include "data/extensionhost.h"
#include "data/functionscript.h"
#include "data/scriptwatchdog.h"

using Extension::Host;

// 扩展宿主(#9 第 3 阶段)：运行扩展的 JS、velix.* 接口、权限、按需启动、超时停用
class TestExtensionHost : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void commandActivatesOnDemand();
    void startupActivationAndTimers();
    void permissionsEnforced();
    void deviceSendNeedsApproval();
    void timeoutDisablesExtension();
    void exceptionKeepsExtensionAlive();
    void storageAndConfiguration();
    void deviceLinesAndChannelEvents();
    void deactivateDisposesSubscriptions();
    void crossExtensionCommandsAndBuiltIns();
    void viewMessaging();
    void flowSteps();
    void builtInManifests();  // assets/extensions 下每个内置扩展的清单都能通过检查
    void nmeaExample();  // 内置扩展 assets/extensions/nmea-gps：协议解析、「检查定位」步骤、「距起点距离」function
    void multiFileRequireAndSandbox();
    void asyncFetchWithLocalServer();
    void interactiveWindowAndClipboardAndStatusBar();
    void channelsRangeAutomationConfigAndConnectionEvents();
    void snapshotDiffExample();

private:
    // 在临时目录里建一个扩展(manifest.json + extension.js)，读回 Manifest
    Extension::Manifest make(const QString &name, const QString &script, const QJsonObject &extra = {});
    Host *newHost();
    QStringList errors() const;

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<CommandRegistry> m_registry;
    std::unique_ptr<ChannelStore> m_channels;
    std::unique_ptr<Host> m_host;
    QList<QPair<Host::Level, QString>> m_messages;  // showMessage
    QList<QPair<QString, QString>> m_logs;          // logMessage：(级别, 文字)
    QList<QByteArray> m_sent;
    bool m_connected = true;
    bool m_approve = true;
    int m_approvalAsked = 0;
};

void TestExtensionHost::init()
{
    QCoreApplication::setOrganizationName(QStringLiteral("VelixTest"));
    QCoreApplication::setApplicationName(QStringLiteral("extensionhost"));
    QSettings().clear();
    m_dir = std::make_unique<QTemporaryDir>();
    m_registry = std::make_unique<CommandRegistry>();
    m_channels = std::make_unique<ChannelStore>(1000);
    m_messages.clear();
    m_logs.clear();
    m_sent.clear();
    m_connected = true;
    m_approve = true;
    m_approvalAsked = 0;
}

void TestExtensionHost::cleanup()
{
    m_host.reset();
    QSettings().clear();
}

Host *TestExtensionHost::newHost()
{
    m_host = std::make_unique<Host>(m_registry.get(), m_channels.get());
    Host::Services services;
    services.send = [this](const QByteArray &data, QString *error) {
        if (!m_connected) {
            *error = QStringLiteral("未连接");
            return false;
        }
        m_sent.append(data);
        return true;
    };
    services.isConnected = [this] { return m_connected; };
    services.showMessage = [this](const Extension::Manifest &, Host::Level level, const QString &text) {
        m_messages.append({level, text});
    };
    services.approve = [this](const Extension::Manifest &) {
        ++m_approvalAsked;
        return m_approve;
    };
    m_host->setServices(services);
    m_host->setStorageDir(m_dir->filePath(QStringLiteral("storage")));
    connect(m_host.get(), &Host::logMessage, this, [this](const QString &, Host::Level level, const QString &text) {
        m_logs.append({level == Host::Level::Error ? QStringLiteral("error") : QStringLiteral("log"), text});
    });
    return m_host.get();
}

QStringList TestExtensionHost::errors() const
{
    QStringList result;
    for (const auto &entry : m_logs) {
        if (entry.first == QLatin1String("error"))
            result.append(entry.second);
    }
    return result;
}

Extension::Manifest TestExtensionHost::make(const QString &name, const QString &script, const QJsonObject &extra)
{
    const QString dir = m_dir->filePath(name);
    QDir().mkpath(dir);
    QJsonObject json{{"id", "acme." + name}, {"name", name}, {"version", "1.0.0"}, {"main", "extension.js"}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        json.insert(it.key(), it.value());
    QFile manifest(dir + "/manifest.json");
    if (!manifest.open(QIODevice::WriteOnly))
        qFatal("cannot write manifest");
    manifest.write(QJsonDocument(json).toJson());
    manifest.close();
    QFile code(dir + "/extension.js");
    if (!code.open(QIODevice::WriteOnly))
        qFatal("cannot write script");
    code.write(script.toUtf8());
    code.close();
    Extension::Manifest result;
    QStringList problems;
    if (!Extension::Manifest::load(dir, &result, &problems))
        qWarning() << problems;
    return result;
}

namespace {
QJsonObject commands(const QStringList &ids, const QJsonObject &more = {})
{
    QJsonArray list;
    for (const QString &id : ids)
        list.append(QJsonObject{{"command", id}, {"title", "命令 " + id}});
    QJsonObject contributes = more;
    contributes.insert("commands", list);
    return QJsonObject{{"contributes", contributes}};
}
} // namespace

void TestExtensionHost::commandActivatesOnDemand()
{
    const QString script = QStringLiteral(
        "var count = 0;\n"
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.hello', function (who) {\n"
        "        count += 1;\n"
        "        velix.window.showInformationMessage('你好 ' + (who || '世界') + ' ' + count);\n"
        "        return count;\n"
        "    }));\n"
        "};\n");
    Host *host = newHost();
    host->load({make("hello", script, commands({"acme.hello"}))});
    QVERIFY(!host->isActive("acme.hello"));
    // 声明的命令进命令面板：分类没写时用扩展名
    CommandRegistry::Command command;
    QVERIFY(m_registry->find("acme.hello", &command));
    QCOMPARE(command.label(), QStringLiteral("hello: 命令 acme.hello"));

    QVERIFY(m_registry->execute("acme.hello"));  // 按需启动
    QVERIFY(host->isActive("acme.hello"));
    QCOMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().second, QStringLiteral("你好 世界 1"));
    QVariant result;
    QVERIFY(host->executeCommand("acme.hello", {"Velix"}, &result));
    QCOMPARE(result.toInt(), 2);
    QCOMPARE(m_messages.last().second, QStringLiteral("你好 Velix 2"));
    QVERIFY(errors().isEmpty());

    // 重新加载：命令换成新的一批
    host->load({});
    QVERIFY(!m_registry->find("acme.hello", nullptr));
}

void TestExtensionHost::startupActivationAndTimers()
{
    const QString script = QStringLiteral(
        "exports.activate = function () {\n"
        "    var ticks = 0;\n"
        "    var id = setInterval(function () {\n"
        "        ticks += 1;\n"
        "        if (ticks === 3) { clearInterval(id); velix.window.showInformationMessage('ticks ' + ticks); }\n"
        "    }, 10);\n"
        "    var never = setTimeout(function () { velix.window.showErrorMessage('不应执行'); }, 20);\n"
        "    clearTimeout(never);\n"
        "    setTimeout(function () { console.log('一次', {a: 1}); }, 0);\n"
        "};\n");
    Host *host = newHost();
    host->load({make("timers", script, {{"activationEvents", QJsonArray{"onStartup"}}})});
    QVERIFY(!host->isActive("acme.timers"));  // 下一轮事件循环才启动
    QTRY_VERIFY(host->isActive("acme.timers"));
    QTRY_COMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().second, QStringLiteral("ticks 3"));
    QTRY_VERIFY(!m_logs.isEmpty());
    QCOMPARE(m_logs.first().second, QStringLiteral("一次 {\"a\":1}"));
    QTest::qWait(60);
    QCOMPARE(m_messages.size(), 1);  // 清掉的定时器没有执行
}

void TestExtensionHost::permissionsEnforced()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.read', function () {\n"
        "        return velix.channels.list().length;\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.store', function () {\n"
        "        velix.storage.set('x', 1);\n"
        "    }));\n"
        "};\n");
    Host *host = newHost();
    host->load({make("noperm", script, commands({"acme.read", "acme.store"}))});
    QString error;
    QVERIFY(!host->executeCommand("acme.read", {}, nullptr, &error));
    QVERIFY2(error.contains("channels:read"), qPrintable(error));
    QVERIFY(!host->executeCommand("acme.store", {}, nullptr, &error));
    QVERIFY2(error.contains("storage"), qPrintable(error));
    QVERIFY(host->isActive("acme.noperm"));  // 异常不停用扩展
    QCOMPARE(m_approvalAsked, 0);            // 没有危险权限不用问

    // 命令 ID 必须以发布者开头
    const QString bad = QStringLiteral(
        "exports.activate = function () { velix.commands.registerCommand('other.x', function () {}); };");
    host->load({make("badid", bad, {{"activationEvents", QJsonArray{"onStartup"}}})});
    QTRY_COMPARE(host->status("acme.badid").state, Host::State::Failed);
    QVERIFY2(host->status("acme.badid").lastError.contains("acme."), qPrintable(host->status("acme.badid").lastError));
}

void TestExtensionHost::deviceSendNeedsApproval()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.send', function () {\n"
        "        velix.device.send('AT\\r\\n');\n"
        "        velix.device.send([0xAA, 0x55, 0x101]);\n"
        "        velix.device.send(new Uint8Array([1, 2]).buffer);\n"
        "        return velix.device.isConnected();\n"
        "    }));\n"
        "};\n");
    Host *host = newHost();
    QJsonObject extra = commands({"acme.send"});
    extra.insert("permissions", QJsonArray{"device:send"});
    host->load({make("sender", script, extra)});

    m_approve = false;
    QString error;
    QVERIFY(!host->executeCommand("acme.send", {}, nullptr, &error));
    QVERIFY2(error.contains("授权"), qPrintable(error));
    QCOMPARE(m_approvalAsked, 1);
    QVERIFY(m_sent.isEmpty());
    QVERIFY(!host->executeCommand("acme.send", {}, nullptr, &error));
    QCOMPARE(m_approvalAsked, 1);  // 这次运行里不再问

    m_approve = true;
    host->load({make("sender", script, extra)});  // 重新加载：重新问
    QVariant connected;
    QVERIFY2(host->executeCommand("acme.send", {}, &connected, &error), qPrintable(error));
    QCOMPARE(m_approvalAsked, 2);
    QCOMPARE(m_sent, (QList<QByteArray>{"AT\r\n", QByteArray("\xAA\x55\x01"), QByteArray("\x01\x02")}));
    QCOMPARE(connected.toBool(), true);

    // 发送失败(没连接)：在扩展里是异常，原因原样带回
    m_connected = false;
    QVERIFY(!host->executeCommand("acme.send", {}, nullptr, &error));
    QVERIFY2(error.contains("未连接"), qPrintable(error));
}

void TestExtensionHost::timeoutDisablesExtension()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.spin', function () { while (true) {} }));\n"
        "};\n");
    Host *host = newHost();
    QSignalSpy changed(host, &Host::stateChanged);
    host->load({make("spin", script, commands({"acme.spin"}))});
    QElapsedTimer timer;
    timer.start();
    QString error;
    QVERIFY(!host->executeCommand("acme.spin", {}, nullptr, &error));
    QVERIFY(timer.elapsed() < Host::kCallTimeoutMs + 3000);
    QVERIFY2(error.contains("停用"), qPrintable(error));
    QCOMPARE(host->status("acme.spin").state, Host::State::Failed);
    QVERIFY(!errors().isEmpty());
    // 停用的扩展的命令在命令面板里不再列出
    QVERIFY(m_registry->search("acme.spin").isEmpty());
    QVERIFY(!host->executeCommand("acme.spin", {}, nullptr, &error));
}

void TestExtensionHost::exceptionKeepsExtensionAlive()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.boom', function () {\n"
        "        throw new Error('坏了');\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.later', function () {\n"
        "        return Promise.reject(new Error('异步坏了'));\n"
        "    }));\n"
        "};\n");
    Host *host = newHost();
    host->load({make("boom", script, commands({"acme.boom", "acme.later"}))});
    QString error;
    QVERIFY(!host->executeCommand("acme.boom", {}, nullptr, &error));
    QVERIFY2(error.contains("第 3 行") && error.contains("坏了"), qPrintable(error));  // 行号对得上文件
    QVERIFY(host->isActive("acme.boom"));
    QVERIFY(host->executeCommand("acme.later"));
    QTRY_VERIFY(errors().join('\n').contains("异步坏了"));

    // 启动时就出错：状态是失败，写明原因
    host->load({make("broken", "exports.activate = function () { nope(); };",
                     {{"activationEvents", QJsonArray{"onStartup"}}})});
    QTRY_COMPARE(host->status("acme.broken").state, Host::State::Failed);
    QVERIFY(host->status("acme.broken").lastError.contains("nope"));
}

void TestExtensionHost::storageAndConfiguration()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.bump', function () {\n"
        "        var n = velix.storage.get('n', 0) + 1;\n"
        "        velix.storage.set('n', n);\n"
        "        velix.storage.set('obj', {list: [1, 2], name: '温度'});\n"
        "        return n;\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.cfg', function (value) {\n"
        "        if (value !== undefined) velix.configuration.update('acme.slaveId', value);\n"
        "        return velix.configuration.get('acme.slaveId');\n"
        "    }));\n"
        "};\n");
    QJsonObject extra = commands({"acme.bump", "acme.cfg"},
                                 {{"configuration", QJsonArray{QJsonObject{{"key", "acme.slaveId"}, {"type", "number"},
                                                                           {"title", "从站地址"}, {"default", 1}}}}});
    extra.insert("permissions", QJsonArray{"storage"});
    Host *host = newHost();
    host->load({make("store", script, extra)});
    QVariant result;
    QVERIFY(host->executeCommand("acme.bump", {}, &result));
    QCOMPARE(result.toInt(), 1);
    host->load({make("store", script, extra)});  // 重新加载后还在
    QVERIFY(host->executeCommand("acme.bump", {}, &result));
    QCOMPARE(result.toInt(), 2);
    QFile saved(m_dir->filePath("storage/acme.store.json"));
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(QJsonDocument::fromJson(saved.readAll()).object().value("obj").toObject().value("name").toString(),
             QStringLiteral("温度"));

    QVERIFY(host->executeCommand("acme.cfg", {}, &result));
    QCOMPARE(result.toInt(), 1);  // 默认值
    QVERIFY(host->executeCommand("acme.cfg", {5}, &result));
    QCOMPARE(result.toInt(), 5);
    QCOMPARE(host->configuration("acme.store", "acme.slaveId").toInt(), 5);
    QString error;
    QVERIFY(!host->executeCommand("acme.cfg", {"abc"}, &result, &error));  // 类型不对
    QVERIFY2(error.contains("数字"), qPrintable(error));
    QVERIFY(!host->updateConfiguration("acme.store", "acme.unknown", 1, &error));
    QVERIFY(host->updateConfiguration("acme.store", "acme.slaveId", QJsonValue::Null));  // 恢复默认
    QCOMPARE(host->configuration("acme.store", "acme.slaveId").toInt(), 1);
}

void TestExtensionHost::deviceLinesAndChannelEvents()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.device.onDidReceiveLine(function (line) {\n"
        "        if (line.indexOf('OK') === 0) velix.window.showInformationMessage('收到 ' + line);\n"
        "    }));\n"
        "    context.subscriptions.push(velix.channels.onDidUpdate(function (e) {\n"
        "        var temp = velix.channels.latest('温度');\n"
        "        velix.window.showInformationMessage('温度 ' + temp + ' 共 ' + velix.channels.list().length + ' 路');\n"
        "    }));\n"
        "};\n");
    QJsonObject extra{{"activationEvents", QJsonArray{"onStartup"}},
                      {"permissions", QJsonArray{"terminal:read", "channels:read"}}};
    Host *host = newHost();
    host->load({make("watch", script, extra)});
    QTRY_VERIFY(host->isActive("acme.watch"));
    host->notifyLine("ERROR");
    host->notifyLine("OK 1");
    QCOMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().second, QStringLiteral("收到 OK 1"));

    m_channels->applyMeta({ChannelMeta{QStringLiteral("温度"), QStringLiteral("℃")}});
    m_channels->appendFrames({{20.5f}, {21.5f}});
    QTRY_COMPARE(m_messages.size(), 2);
    QCOMPARE(m_messages.last().second, QStringLiteral("温度 21.5 共 1 路"));
    QTest::qWait(Host::kChannelEventIntervalMs * 3);
    QCOMPARE(m_messages.size(), 2);  // 没有新数据不再通知
}

void TestExtensionHost::deactivateDisposesSubscriptions()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.a', function () { return 1; }));\n"
        "    context.subscriptions.push({ dispose: function () { velix.window.showInformationMessage('清理'); } });\n"
        "};\n"
        "exports.deactivate = function () { velix.window.showInformationMessage('停用'); };\n");
    Host *host = newHost();
    host->load({make("life", script, commands({"acme.a"}))});
    QVERIFY(host->executeCommand("acme.a"));
    host->deactivate("acme.life");
    QVERIFY(!host->isActive("acme.life"));
    QCOMPARE(m_messages.size(), 2);
    QCOMPARE(m_messages.at(0).second, QStringLiteral("停用"));
    QCOMPARE(m_messages.at(1).second, QStringLiteral("清理"));
    // 命令还声明着：再执行就重新启动
    QVERIFY(host->executeCommand("acme.a"));
    QVERIFY(host->isActive("acme.life"));
}

void TestExtensionHost::crossExtensionCommandsAndBuiltIns()
{
    const QString provider = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.sum', function (a, b) {\n"
        "        return {total: a + b};\n"
        "    }));\n"
        "};\n");
    const QString user = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.use', function () {\n"
        "        var r = velix.commands.executeCommand('acme.sum', 2, 3);\n"
        "        var queued = velix.commands.executeCommand('velix.builtin');\n"
        "        var ids = velix.commands.getCommands();\n"
        "        return r.total * 10 + (queued ? 1 : 0) + (ids.indexOf('acme.sum') >= 0 ? 100 : 0);\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.flow', function () {\n"
        "        velix.commands.executeCommand('velix.flow.run:x');\n"
        "    }));\n"
        "};\n");
    int builtinRuns = 0;
    CommandRegistry::Command builtin;
    builtin.id = "velix.builtin";
    builtin.title = "内置";
    builtin.run = [&builtinRuns] { ++builtinRuns; };
    m_registry->add(builtin);
    builtin.id = "velix.flow.run:x";
    m_registry->add(builtin);

    Host *host = newHost();
    host->load({make("provider", provider, commands({"acme.sum"})), make("user", user, commands({"acme.use", "acme.flow"}))});
    QVariant result;
    QString error;
    QVERIFY2(host->executeCommand("acme.use", {}, &result, &error), qPrintable(error));
    QCOMPARE(result.toInt(), 151);
    QVERIFY(host->isActive("acme.provider"));  // 被调用时按需启动
    QCOMPARE(builtinRuns, 0);                  // 内置命令排到扩展代码结束后
    QTRY_COMPARE(builtinRuns, 1);
    // 运行流程要 automation 权限
    QVERIFY(!host->executeCommand("acme.flow", {}, nullptr, &error));
    QVERIFY2(error.contains("automation"), qPrintable(error));
    QTest::qWait(20);
    QCOMPARE(builtinRuns, 1);
}

// 第 4 阶段：扩展跟自己的面板 / 控件页面互发消息；页面打开时启动扩展
void TestExtensionHost::viewMessaging()
{
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.views.onDidReceiveMessage('acme.panel', function (msg) {\n"
        "        velix.views.postMessage('acme.panel', {echo: msg.text, n: msg.n + 1});\n"
        "        if (msg.text === 'tile') velix.views.postMessage('acme.meter', 42);\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.steal', function () {\n"
        "        velix.views.postMessage('other.panel', 1);\n"
        "    }));\n"
        "};\n");
    QJsonObject extra = commands({"acme.steal"},
                                 {{"sidebarViews", QJsonArray{QJsonObject{{"id", "acme.panel"}, {"title", "面板"},
                                                                          {"entry", "extension.js"}}}},
                                  {"tiles", QJsonArray{QJsonObject{{"type", "acme.meter"}, {"title", "表"},
                                                                   {"entry", "extension.js"}}}}});
    Host *host = newHost();
    QSignalSpy toPage(host, &Host::viewMessage);
    host->load({make("views", script, extra)});
    QCOMPARE(host->ownerOfView("acme.panel"), QStringLiteral("acme.views"));
    QCOMPARE(host->ownerOfView("acme.meter"), QStringLiteral("acme.views"));
    QVERIFY(host->ownerOfView("velix-tool").isEmpty());

    // 页面打开：启动扩展
    host->viewOpened("acme.panel");
    QVERIFY(host->isActive("acme.views"));

    // 页面发消息 → 扩展收到 → 回给页面
    QVERIFY(host->deliverViewMessage("acme.panel", QJsonObject{{"text", "hi"}, {"n", 1}}));
    QCOMPARE(toPage.size(), 1);
    QCOMPARE(toPage.first().at(0).toString(), QStringLiteral("acme.panel"));
    const QJsonObject reply = toPage.first().at(1).value<QJsonValue>().toObject();
    QCOMPARE(reply.value("echo").toString(), QStringLiteral("hi"));
    QCOMPARE(reply.value("n").toInt(), 2);
    QVERIFY(host->deliverViewMessage("acme.panel", QJsonObject{{"text", "tile"}, {"n", 0}}));
    QCOMPARE(toPage.size(), 3);
    QCOMPARE(toPage.last().at(0).toString(), QStringLiteral("acme.meter"));
    QCOMPARE(toPage.last().at(1).value<QJsonValue>().toInt(), 42);

    // 不是扩展的页面(旧插件)发的：不管
    QVERIFY(!host->deliverViewMessage("velix-tool", QJsonObject{}));
    // 只能给自己声明的页面发
    QString error;
    QVERIFY(!host->executeCommand("acme.steal", {}, nullptr, &error));
    QVERIFY2(error.contains("other.panel"), qPrintable(error));
    QCOMPARE(toPage.size(), 3);

    // 停用后再收到页面消息：按需重新启动
    host->deactivate("acme.views");
    QVERIFY(host->deliverViewMessage("acme.panel", QJsonObject{{"text", "again"}, {"n", 5}}));
    QVERIFY(host->isActive("acme.views"));
    QCOMPARE(toPage.last().at(1).value<QJsonValue>().toObject().value("n").toInt(), 6);
}

QTEST_GUILESS_MAIN(TestExtensionHost)
#include "tst_extensionhost.moc"

// 流程步骤：handler 文件导出 run(args, ctx)，没有 main 的扩展也能用
void TestExtensionHost::flowSteps()
{
    const QString dir = m_dir->filePath("steps");
    QDir().mkpath(dir);
    QFile handler(dir + "/steps.js");
    if (!handler.open(QIODevice::WriteOnly))
        qFatal("cannot write handler");
    handler.write(
        "var calls = 0;\n"
        "exports.run = function (args, ctx) {\n"
        "    calls++;\n"
        "    if (args.mode === 'fail') return false;\n"
        "    if (args.mode === 'throw') throw new Error('寄存器超时');\n"
        "    if (args.mode === 'async') return Promise.resolve(1);\n"
        "    if (args.mode === 'send') { velix.device.send('READ ' + args.address + '\\n'); return; }\n"
        "    ctx.vars.COUNT = (ctx.vars.COUNT || 0) + 1;\n"
        "    ctx.log('地址', args.address, typeof args.address, args.verbose, ctx.line);\n"
        "    return {value: args.address + 1, calls: calls, sn: ctx.vars.SN};\n"
        "};\n");
    handler.close();
    QFile other(dir + "/other.js");
    if (!other.open(QIODevice::WriteOnly))
        qFatal("cannot write handler");
    other.write("exports.nothing = 1;\n");
    other.close();
    const QJsonArray params{QJsonObject{{"name", "address"}, {"type", "number"}},
                            QJsonObject{{"name", "verbose"}, {"type", "boolean"}},
                            QJsonObject{{"name", "mode"}, {"type", "string"}}};
    const QJsonObject extra{{"main", ""}, {"permissions", QJsonArray{"device:send"}},
                            {"contributes", QJsonObject{{"flowSteps", QJsonArray{
                                QJsonObject{{"type", "acme.readReg"}, {"title", "读寄存器"}, {"handler", "steps.js"}, {"params", params}},
                                QJsonObject{{"type", "acme.broken"}, {"title", "坏的"}, {"handler", "other.js"}}}}}}};
    Host *host = newHost();
    host->load({make("steps", QString(), extra)});
    QVERIFY(host->providesFlowStep("acme.readReg"));
    QVERIFY(!host->isActive("acme.steps"));

    auto run = [host](const QVariantMap &args, const QHash<QString, QString> &vars = {}) {
        Extension::StepCall call;
        call.step = QStringLiteral("acme.readReg");
        call.args = args;
        call.vars = vars;
        call.line = QStringLiteral("OK");
        host->runFlowStep(&call);
        return call;
    };
    Extension::StepCall call = run({{"address", "16"}, {"verbose", "true"}}, {{"SN", "007"}, {"COUNT", "2"}});
    QVERIFY(call.handled);
    QVERIFY2(call.ok, qPrintable(call.error));
    QVERIFY(host->isActive("acme.steps"));  // 用到时启动
    // 数字参数是数字(16 + 1)，对象返回值写成 JSON；SN 没动过不交回去，COUNT 改了
    QCOMPARE(QJsonDocument::fromJson(call.result.toUtf8()).object(),
             (QJsonObject{{"value", 17}, {"calls", 1}, {"sn", 7}}));
    QCOMPARE(call.changedVars, (QHash<QString, QString>{{"COUNT", "3"}}));
    QCOMPARE(call.logs, QStringList{"地址 16 number true OK"});
    // 同一个文件只执行一次：calls 累加
    call = run({{"address", "1"}});
    QVERIFY(call.result.contains("\"calls\":2"));

    call = run({{"mode", "fail"}});
    QVERIFY(call.handled && !call.ok && call.error.isEmpty());
    call = run({{"mode", "throw"}});
    QVERIFY(!call.ok);
    QVERIFY2(call.error.contains("寄存器超时"), qPrintable(call.error));
    QVERIFY(host->isActive("acme.steps"));  // 普通异常不停用
    call = run({{"mode", "async"}});
    QVERIFY(!call.ok);
    QVERIFY(call.error.contains("Promise"));
    call = run({{"mode", "send"}, {"address", "5"}});
    QVERIFY(call.ok);
    QCOMPARE(call.result, QString());
    QCOMPARE(m_sent, QList<QByteArray>{"READ 5\n"});

    Extension::StepCall broken;
    broken.step = QStringLiteral("acme.broken");
    host->runFlowStep(&broken);
    QVERIFY(broken.handled && !broken.ok);
    QVERIFY2(broken.error.contains("run"), qPrintable(broken.error));

    Extension::StepCall unknown;
    unknown.step = QStringLiteral("other.step");
    host->runFlowStep(&unknown);
    QVERIFY(!unknown.handled);
}

namespace {
// 补上 NMEA 校验和：$ 和 * 之间所有字符异或
QByteArray nmea(const QByteArray &body)
{
    quint8 sum = 0;
    for (const char c : body)
        sum ^= quint8(c);
    return '$' + body + '*' + QByteArray::number(sum, 16).toUpper().rightJustified(2, '0') + "\r\n";
}
}  // namespace

void TestExtensionHost::builtInManifests()
{
    const QDir root(QStringLiteral(VELIX_SOURCE_DIR "/assets/extensions"));
    const QStringList dirs = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QVERIFY(dirs.contains(QStringLiteral("video-player")));
    for (const QString &dir : dirs) {
        Extension::Manifest manifest;
        QStringList problems;
        QVERIFY2(Extension::Manifest::load(root.filePath(dir), &manifest, &problems),
                 qPrintable(dir + QStringLiteral(": ") + problems.join('\n')));
    }
}

void TestExtensionHost::nmeaExample()
{
    Extension::Manifest manifest;
    QStringList problems;
    QVERIFY2(Extension::Manifest::load(QStringLiteral(VELIX_SOURCE_DIR "/assets/extensions/nmea-gps"), &manifest, &problems),
             qPrintable(problems.join('\n')));

    // 协议：GGA / RMC 出一帧(各通道取最新值)，GSV / GSA 只更新状态，TXT 和普通行是文字，校验和不对丢弃
    CustomProtocolDefinition definition;
    QString error;
    QVERIFY2(Extension::toCustomProtocol(manifest, manifest.contributes.protocols.first(), &definition, &error), qPrintable(error));
    ScriptProtocolParser parser(definition);
    QVERIFY2(parser.isReady(), qPrintable(parser.lastError()));
    using R = ScriptProtocolParser::Result;
    const auto near = [](float a, double b) { return std::abs(double(a) - b) < 1e-4; };

    const QByteArray gsvGp = nmea("GPGSV,3,1,11,03,03,111,00,04,15,270,00,06,01,010,00,13,06,292,00");
    R r = parser.parse(gsvGp);
    QCOMPARE(r.kind, R::Consume);
    QCOMPARE(r.length, gsvGp.size());
    QCOMPARE(parser.parse(nmea("BDGSV,1,1,04,01,45,120,40")).kind, R::Consume);
    QCOMPARE(parser.parse(nmea("GNGSA,A,3,04,05,,09,12,,,24,,,,,2.5,1.3,2.1")).kind, R::Consume);

    const QByteArray gga = nmea("GPGGA,123519,4807.038,N,01131.000,E,4,08,0.9,545.4,M,46.9,M,,");
    QCOMPARE(parser.parse(gga.left(20)).kind, R::NeedMore);
    r = parser.parse(gga);
    QCOMPARE(r.kind, R::Frame);
    QCOMPARE(r.length, gga.size());
    QCOMPARE(r.values.size(), 9);  // 纬度 经度 海拔 速度 航向 定位质量 卫星数 可见卫星数 HDOP
    QVERIFY(near(r.values[0], 48 + 7.038 / 60));
    QVERIFY(near(r.values[1], 11 + 31.0 / 60));
    QVERIFY(near(r.values[2], 545.4));
    QVERIFY(std::isnan(r.values[3]));  // 还没收到 RMC
    QCOMPARE(r.values.mid(5), (QList<float>{4, 8, 15, 0.9f}));  // 可见卫星数 = GP 11 + BD 4

    r = parser.parse(nmea("GNRMC,123520,A,3413.087,S,11849.150,W,010.0,084.4,230394,003.1,W"));
    QCOMPARE(r.kind, R::Frame);
    QVERIFY(near(r.values[0], -(34 + 13.087 / 60)));  // 南纬、西经为负
    QVERIFY(near(r.values[1], -(118 + 49.150 / 60)));
    QVERIFY(near(r.values[3], 18.52));  // 10 节
    QVERIFY(near(r.values[4], 84.4));

    r = parser.parse(nmea("GPGGA,123521,,,,,0,00,99.99,,,,,,"));  // 失去定位：经纬度为空值
    QCOMPARE(r.kind, R::Frame);
    QVERIFY(std::isnan(r.values[0]) && std::isnan(r.values[1]));
    QCOMPARE(r.values[5], 0.0f);

    r = parser.parse(nmea("GPTXT,01,01,01,ANTENNA OPEN"));
    QCOMPARE(r.kind, R::Text);
    QCOMPARE(r.text, QStringLiteral("定位模块消息：ANTENNA OPEN"));
    r = parser.parse("OK\r\n" + gga);
    QCOMPARE(r.kind, R::Text);
    QCOMPARE(r.text, QStringLiteral("OK"));
    QCOMPARE(r.length, 4);
    QByteArray corrupted = gga;
    corrupted[10] = '9';
    r = parser.parse(corrupted);
    QCOMPARE(r.kind, R::Skip);
    QCOMPARE(r.length, gga.size());
    QCOMPARE(parser.parse("1.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n").kind, R::Skip);  // 截断的半条
    QCOMPARE(parser.parse(nmea("PMTK001,604,3")).kind, R::Consume);

    // 「检查定位」：按通道的最新值判断，失败时写明原因
    Host *host = newHost();
    host->load({manifest});
    QVERIFY(host->providesFlowStep("velix.nmea-gps.check-fix"));
    auto check = [host](const QVariantMap &args) {
        Extension::StepCall call;
        call.step = QStringLiteral("velix.nmea-gps.check-fix");
        call.args = args;
        host->runFlowStep(&call);
        return call;
    };
    const QVariantMap defaults{{"minSatellites", "4"}, {"maxHdop", "2.5"}, {"quality", "任意定位"}};
    Extension::StepCall call = check(defaults);
    QVERIFY(!call.ok);
    QVERIFY2(call.error.contains("尚未收到定位数据"), qPrintable(call.error));

    QList<ChannelMeta> metas;
    const QStringList names{"纬度", "经度", "海拔", "速度", "航向", "定位质量", "卫星数", "可见卫星数", "HDOP"};
    for (const QString &name : names)
        metas.append(ChannelMeta{name, QString()});
    m_channels->applyMeta(metas);
    m_channels->appendFrames({{31.2304f, 121.4737f, 10, 0, 0, 1, 6, 12, 1.2f}});
    call = check(defaults);
    QVERIFY2(call.ok, qPrintable(call.error));
    QCOMPARE(call.result, QStringLiteral("31.230400,121.473701"));
    QCOMPARE(call.logs, QStringList{"单点定位，卫星数 6，HDOP 1.2"});
    call = check({{"minSatellites", "8"}, {"maxHdop", "2.5"}, {"quality", "任意定位"}});
    QVERIFY(!call.ok);
    QVERIFY2(call.error.contains("卫星数 6 低于要求的 8"), qPrintable(call.error));
    call = check({{"minSatellites", "4"}, {"maxHdop", "1"}, {"quality", "任意定位"}});
    QVERIFY2(call.error.contains("HDOP"), qPrintable(call.error));
    call = check({{"minSatellites", "4"}, {"maxHdop", "2.5"}, {"quality", "RTK 固定解"}});
    QVERIFY2(call.error.contains("当前为单点定位"), qPrintable(call.error));

    // 「距起点距离」：起点是第一个有效点；纬度差 0.001° ≈ 111.2 m；速度低于 1 km/h 不累计里程
    FunctionDefinition function;
    QVERIFY2(Extension::toFunctionDefinition(manifest, manifest.contributes.functions.first(), &function, &error), qPrintable(error));
    QCOMPARE(function.outputs.size(), 2);
    ScriptWatchdog watchdog;
    FunctionScript script;
    QVERIFY2(script.compile(function, watchdog, &error), qPrintable(error));
    QList<double> out;
    QVERIFY2(script.tryOnce(watchdog, 0, {{"纬度", 31.0}, {"经度", 121.0}, {"速度", 5.0}}, &out, &error), qPrintable(error));
    QCOMPARE(out, (QList<double>{0, 0}));
    QVERIFY(script.tryOnce(watchdog, 1, {{"纬度", 31.001}, {"经度", 121.0}, {"速度", 5.0}}, &out, &error));
    QVERIFY2(std::abs(out[0] - 111.19) < 0.1 && std::abs(out[1] - 111.19) < 0.1, qPrintable(QString::number(out[0])));
    QVERIFY(script.tryOnce(watchdog, 2, {{"纬度", 31.002}, {"经度", 121.0}, {"速度", 0.2}}, &out, &error));
    QVERIFY(std::abs(out[0] - 222.39) < 0.1);
    QVERIFY(std::abs(out[1] - 111.19) < 0.1);  // 静止漂移不算里程
}

void TestExtensionHost::multiFileRequireAndSandbox()
{
    const QString extDir = m_dir->filePath(QStringLiteral("multifile"));
    QDir().mkpath(QDir(extDir).filePath(QStringLiteral("sub")));

    {
        QFile f(QDir(extDir).filePath(QStringLiteral("config.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"factor\": 7}");
    }
    {
        QFile f(QDir(extDir).filePath(QStringLiteral("sub/math.js")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(
            "var cfg = require('../config');\n"
            "var calls = 0;\n"
            "exports.calc = function (x) { ++calls; return x * cfg.factor + calls; };\n"
            "exports.calls = function () { return calls; };\n");
    }

    const QString script = QStringLiteral(
        "var m1 = require('./sub/math');\n"
        "var m2 = require('./sub/math.js');\n"
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.calc', function () {\n"
        "        return m1.calc(3) + (m1 === m2 ? 100 : 0) + m2.calls();\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.escape', function () {\n"
        "        return require('../../etc/passwd');\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.bare', function () {\n"
        "        return require('fs');\n"
        "    }));\n"
        "};\n");

    const Extension::Manifest m = make(QStringLiteral("multifile"), script,
                                       commands({"acme.calc", "acme.escape", "acme.bare"}));
    Host *host = newHost();
    host->load({m});

    QVariant result;
    QString error;
    QVERIFY2(host->executeCommand(QStringLiteral("acme.calc"), {}, &result, &error), qPrintable(error));
    // 3 * 7 + 1 (=22) + 100 (same cached object) + 1 (=123)
    QCOMPARE(result.toInt(), 123);

    QVERIFY(!host->executeCommand(QStringLiteral("acme.escape"), {}, nullptr, &error));
    QVERIFY(!host->executeCommand(QStringLiteral("acme.bare"), {}, nullptr, &error));
}

void TestExtensionHost::asyncFetchWithLocalServer()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    connect(&server, &QTcpServer::newConnection, this, [&server] {
        while (QTcpSocket *sock = server.nextPendingConnection()) {
            connect(sock, &QTcpSocket::readyRead, sock, [sock] {
                const QByteArray req = sock->readAll();
                if (!req.contains("\r\n\r\n"))
                    return;
                const QByteArray json = "{\"ok\":true,\"echo\":\"pong\",\"hasHdr\":"
                                        + QByteArray(req.toLower().contains("x-velix-test: 42") ? "true" : "false")
                                        + "}";
                const QByteArray resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Connection: close\r\n"
                    "Content-Length: " + QByteArray::number(json.size()) + "\r\n\r\n" + json;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
        }
    });

    const QString urlExpr = QStringLiteral("http:") + QStringLiteral("//127.0.0.1:%1/api").arg(server.serverPort());
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.fetch', function (u) {\n"
        "        velix.net.fetch(u, { method: 'POST', headers: { 'X-Velix-Test': '42' }, body: 'hi' })\n"
        "            .then(function (res) {\n"
        "                var data = res.json();\n"
        "                velix.window.showInformationMessage(res.status + ':' + data.echo + ':' + data.hasHdr);\n"
        "            })\n"
        "            .catch(function (err) {\n"
        "                velix.window.showErrorMessage(String(err));\n"
        "            });\n"
        "    }));\n"
        "};\n");

    // 1. 缺 network 权限：触发异步 reject
    Host *hostNoNet = newHost();
    hostNoNet->load({make(QStringLiteral("netdeny"), script, commands({"acme.fetch"}))});
    QVERIFY(hostNoNet->executeCommand(QStringLiteral("acme.fetch"), {urlExpr}));
    QTRY_COMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().first, Host::Level::Error);

    // 2. 授予 network 权限：真实请求本地服务并异步解析 JSON
    m_messages.clear();
    QJsonObject extra = commands({"acme.fetch"});
    extra.insert(QStringLiteral("permissions"), QJsonArray{QStringLiteral("network")});
    Host *hostNet = newHost();
    hostNet->load({make(QStringLiteral("netok"), script, extra)});
    QString err;
    QVERIFY2(hostNet->executeCommand(QStringLiteral("acme.fetch"), {urlExpr}, nullptr, &err), qPrintable(err));
    QTRY_COMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().first, Host::Level::Info);
    QCOMPARE(m_messages.first().second, QStringLiteral("200:pong:true"));
}

void TestExtensionHost::interactiveWindowAndClipboardAndStatusBar()
{
    QString clipText;
    QJsonObject savedMeta;
    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.ui', function () {\n"
        "        velix.clipboard.writeText('clip-from-ext');\n"
        "        var name = '', pickedVal = 0;\n"
        "        velix.window.showInputBox({ prompt: 'Name' }).then(function (n) {\n"
        "            name = n;\n"
        "            return velix.window.showQuickPick([{ label: 'A', v: 10 }, { label: 'B', v: 20 }]);\n"
        "        }).then(function (picked) {\n"
        "            pickedVal = picked.v;\n"
        "            return velix.window.showOpenDialog({ readAs: 'text' });\n"
        "        }).then(function (opened) {\n"
        "            return velix.window.showSaveDialog('out:' + name + ':' + pickedVal + ':' + opened.text, { defaultName: 'r.txt' });\n"
        "        }).then(function (saved) {\n"
        "            velix.window.setStatusBarItem('acme.stat', { text: 'OK ' + saved.bytesWritten, tooltip: 'done' });\n"
        "            velix.window.showInformationMessage(velix.clipboard.readText() + '|' + saved.path);\n"
        "        });\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.badstat', function () {\n"
        "        velix.window.setStatusBarItem('acme.missing', 'x');\n"
        "    }));\n"
        "};\n");

    QJsonObject extra = commands({"acme.ui", "acme.badstat"},
                                 {{"statusBar", QJsonArray{QJsonObject{{"id", "acme.stat"}, {"text", "Init"}, {"command", "acme.ui"}}}}});
    Host *host = newHost();
    Host::Services svc;
    svc.isConnected = [this] { return m_connected; };
    svc.showMessage = [this](const Extension::Manifest &, Host::Level level, const QString &text) {
        m_messages.append({level, text});
    };
    svc.showInputBox = [](const QJsonObject &) { return QStringLiteral("Alice"); };
    svc.showQuickPick = [](const QJsonArray &, const QJsonObject &) { return 1; };
    svc.showOpenDialog = [](const QJsonObject &) {
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("/tmp/in.txt")},
                           {QStringLiteral("name"), QStringLiteral("in.txt")},
                           {QStringLiteral("text"), QStringLiteral("DATA")},
                           {QStringLiteral("size"), 4}};
    };
    svc.showSaveDialog = [&savedMeta](const QByteArray &content, const QJsonObject &opts) {
        savedMeta.insert(QStringLiteral("content"), QString::fromUtf8(content));
        savedMeta.insert(QStringLiteral("defaultName"), opts.value(QStringLiteral("defaultName")).toString());
        return QJsonObject{{QStringLiteral("path"), QStringLiteral("/tmp/r.txt")},
                           {QStringLiteral("bytesWritten"), qint64(content.size())}};
    };
    svc.clipboardRead = [&clipText] { return clipText; };
    svc.clipboardWrite = [&clipText](const QString &t) { clipText = t; };
    host->setServices(svc);

    QSignalSpy statusSpy(host, &Host::statusBarItemUpdated);
    host->load({make(QStringLiteral("uikit"), script, extra)});

    QString err;
    QVERIFY2(host->executeCommand(QStringLiteral("acme.ui"), {}, nullptr, &err), qPrintable(err));
    QTRY_COMPARE(m_messages.size(), 1);
    QCOMPARE(m_messages.first().second, QStringLiteral("clip-from-ext|/tmp/r.txt"));
    QCOMPARE(savedMeta.value(QStringLiteral("content")).toString(), QStringLiteral("out:Alice:20:DATA"));
    QCOMPARE(statusSpy.count(), 1);
    QCOMPARE(statusSpy.first().at(1).toString(), QStringLiteral("acme.stat"));
    QCOMPARE(statusSpy.first().at(2).toString(), QStringLiteral("OK 17"));

    QVERIFY(!host->executeCommand(QStringLiteral("acme.badstat"), {}, nullptr, &err));
}

void TestExtensionHost::channelsRangeAutomationConfigAndConnectionEvents()
{
    m_channels->applyMeta({{QStringLiteral("ch0"), QStringLiteral("V")}});
    m_channels->appendFrames({{1.0f}, {9.5f}, {2.0f}, {-4.0f}});

    QHash<QString, QString> autoVars{{QStringLiteral("TARGET"), QStringLiteral("50")}};
    QStringList ranFlows;

    const QString script = QStringLiteral(
        "exports.activate = function (context) {\n"
        "    context.subscriptions.push(velix.device.onDidChangeConnection(function (ev) {\n"
        "        velix.window.showInformationMessage('conn:' + ev.connected + ':' + ev.description);\n"
        "    }));\n"
        "    context.subscriptions.push(velix.configuration.onDidChange(function (ev) {\n"
        "        velix.window.showInformationMessage('cfg:' + ev.key + '=' + ev.value);\n"
        "    }));\n"
        "    context.subscriptions.push(velix.commands.registerCommand('acme.ops', function () {\n"
        "        var r = velix.channels.range(0, { fromFrame: 0, count: 4, targetPoints: 16 });\n"
        "        var st = velix.channels.stats();\n"
        "        var oldV = velix.automation.getVar('TARGET');\n"
        "        velix.automation.setVar('TARGET', '88');\n"
        "        velix.automation.runFlow('BootFlow');\n"
        "        return r.values.length + ':' + st.totalFrames + ':' + oldV;\n"
        "    }));\n"
        "};\n");

    QJsonObject extra = commands({"acme.ops"},
                                 {{"configuration", QJsonArray{QJsonObject{{"key", "acme.rate"}, {"type", "number"}, {"title", "Rate"}, {"default", 10}}}}});
    extra.insert(QStringLiteral("activationEvents"), QJsonArray{QStringLiteral("onStartup")});
    extra.insert(QStringLiteral("permissions"), QJsonArray{QStringLiteral("channels:read"), QStringLiteral("automation")});

    Host *host = newHost();
    Host::Services svc;
    svc.isConnected = [this] { return m_connected; };
    svc.showMessage = [this](const Extension::Manifest &, Host::Level level, const QString &text) {
        m_messages.append({level, text});
    };
    svc.approve = [this](const Extension::Manifest &) { return m_approve; };
    svc.getAutomationVar = [&autoVars](const QString &k) { return autoVars.value(k); };
    svc.setAutomationVar = [&autoVars](const QString &k, const QString &v) { autoVars.insert(k, v); };
    svc.runAutomationFlow = [&ranFlows](const QString &flowId, QString *) {
        ranFlows.append(flowId);
        return true;
    };
    host->setServices(svc);
    host->load({make(QStringLiteral("v2all"), script, extra)});
    QTRY_VERIFY(host->isActive(QStringLiteral("acme.v2all")));

    QVariant result;
    QString err;
    QVERIFY2(host->executeCommand(QStringLiteral("acme.ops"), {}, &result, &err), qPrintable(err));
    QCOMPARE(result.toString(), QStringLiteral("4:4:50"));
    QCOMPARE(autoVars.value(QStringLiteral("TARGET")), QStringLiteral("88"));
    QCOMPARE(ranFlows, QStringList{QStringLiteral("BootFlow")});

    host->notifyConnectionChanged(true, QStringLiteral("COM9 @ 115200"));
    QVERIFY(host->updateConfiguration(QStringLiteral("acme.v2all"), QStringLiteral("acme.rate"), 25, &err));
    QCOMPARE(m_messages.size(), 2);
    QCOMPARE(m_messages.at(0).second, QStringLiteral("conn:true:COM9 @ 115200"));
    QCOMPARE(m_messages.at(1).second, QStringLiteral("cfg:acme.rate=25"));
}

void TestExtensionHost::snapshotDiffExample()
{
    Extension::Manifest manifest;
    QStringList problems;
    QVERIFY2(Extension::Manifest::load(QStringLiteral(VELIX_SOURCE_DIR "/assets/extensions/snapshot-diff"),
                                       &manifest, &problems),
             qPrintable(problems.join(QStringLiteral("; "))));
    QCOMPARE(manifest.id, QStringLiteral("velix.snapshot-diff"));
    QCOMPARE(manifest.contributes.sidebarViews.size(), 1);
    QCOMPARE(manifest.contributes.tiles.size(), 1);
    QCOMPARE(manifest.contributes.commands.size(), 6);
    QCOMPARE(manifest.contributes.statusBar.size(), 1);
    QCOMPARE(manifest.contributes.configuration.size(), 4);
    QCOMPARE(manifest.contributes.keybindings.size(), 1);

    QString pkgErr;
    const QJsonObject pkg = Extension::exportPackageToJson(manifest, &pkgErr);
    QVERIFY2(!pkg.isEmpty(), qPrintable(pkgErr));
    Extension::Manifest parsed;
    QMap<QString, QByteArray> files;
    QVERIFY2(Extension::parsePackageJson(pkg, &parsed, &files, &pkgErr), qPrintable(pkgErr));
    QCOMPARE(files.size(), 8);
    QVERIFY(files.contains(QStringLiteral("icon.svg")));
    QVERIFY(files.contains(QStringLiteral("analyzer.js")));
    QVERIFY(files.contains(QStringLiteral("report.js")));
    QVERIFY(files.contains(QStringLiteral("extension.js")));
    QVERIFY(files.contains(QStringLiteral("panel/index.html")));
    QVERIFY(files.contains(QStringLiteral("panel/style.css")));
    QVERIFY(files.contains(QStringLiteral("panel/app.js")));
    QVERIFY(files.contains(QStringLiteral("tile/index.html")));

    m_channels->applyMeta({
        {QStringLiteral("转速"), QStringLiteral("rpm")},
        {QStringLiteral("电流"), QStringLiteral("A")},
    });
    m_channels->appendFrames({{10.0f, 1.0f}, {12.0f, 1.2f}, {14.0f, 1.4f}});

    QString clipText;
    QString savedHtml;
    QString savedTitle;

    Host *host = newHost();
    Host::Services svc;
    svc.isConnected = [this] { return m_connected; };
    svc.showMessage = [this](const Extension::Manifest &, Host::Level level, const QString &text) {
        m_messages.append({level, text});
    };
    svc.approve = [this](const Extension::Manifest &) { return m_approve; };
    svc.clipboardRead = [&clipText] { return clipText; };
    svc.clipboardWrite = [&clipText](const QString &text) { clipText = text; };
    svc.showSaveDialog = [&savedHtml, &savedTitle](const QByteArray &content, const QJsonObject &opts) {
        savedHtml = QString::fromUtf8(content);
        savedTitle = opts.value(QStringLiteral("title")).toString();
        return std::optional<QJsonObject>(QJsonObject{
            {QStringLiteral("path"), QStringLiteral("/tmp/velix-snapshot-diff.html")},
            {QStringLiteral("bytesWritten"), int(content.size())},
        });
    };
    host->setServices(svc);

    QSignalSpy statusSpy(host, &Host::statusBarItemUpdated);
    QSignalSpy viewSpy(host, &Host::viewMessage);

    host->load({manifest});
    QTRY_VERIFY(host->isActive(QStringLiteral("velix.snapshot-diff")));
    QVERIFY(!statusSpy.isEmpty());
    QCOMPARE(statusSpy.last().at(1).toString(), QStringLiteral("velix.snapshot-diff.status"));
    QCOMPARE(statusSpy.last().at(2).toString(), QStringLiteral("快照 0"));

    QVariant res1;
    QString err;
    QVERIFY2(host->executeCommand(QStringLiteral("velix.snapshot-diff.quickCapture"),
                                  {QStringLiteral("基线测试")}, &res1, &err),
             qPrintable(err));
    QVERIFY(!res1.toString().isEmpty());

    m_channels->appendFrames({{20.0f, 2.0f}, {24.0f, 2.4f}, {28.0f, 2.8f}});
    QVariant res2;
    QVERIFY2(host->executeCommand(QStringLiteral("velix.snapshot-diff.quickCapture"),
                                  {QStringLiteral("对比测试")}, &res2, &err),
             qPrintable(err));
    QVERIFY(!res2.toString().isEmpty());
    QVERIFY(res1.toString() != res2.toString());
    QCOMPARE(statusSpy.last().at(2).toString(), QStringLiteral("快照 2"));

    QVariant mdOk;
    QVERIFY2(host->executeCommand(QStringLiteral("velix.snapshot-diff.copyMarkdown"), {}, &mdOk, &err),
             qPrintable(err));
    QCOMPARE(mdOk.toBool(), true);
    QVERIFY(clipText.contains(QStringLiteral("基线测试")));
    QVERIFY(clipText.contains(QStringLiteral("对比测试")));
    QVERIFY(clipText.contains(QStringLiteral("转速 [rpm]")));
    QVERIFY2(clipText.contains(QStringLiteral("+50.00%")), qPrintable(clipText));

    QVERIFY2(host->executeCommand(QStringLiteral("velix.snapshot-diff.exportHtml"), {}, nullptr, &err),
             qPrintable(err));
    QTRY_VERIFY(!savedHtml.isEmpty());
    QVERIFY(savedHtml.contains(QStringLiteral("<svg")));
    QVERIFY(savedHtml.contains(QStringLiteral("基线测试")));
    QVERIFY(savedHtml.contains(QStringLiteral("对比测试")));
    QVERIFY(!savedTitle.isEmpty());

    viewSpy.clear();
    QVERIFY(host->deliverViewMessage(QStringLiteral("velix.snapshot-diff.panel"),
                                     QJsonObject{{QStringLiteral("type"), QStringLiteral("loadDemo")}}));
    bool sawPanel = false;
    bool sawTile = false;
    for (const QList<QVariant> &args : std::as_const(viewSpy)) {
        const QString vid = args.at(0).toString();
        const QJsonObject payload = args.at(1).toJsonValue().toObject();
        if (payload.value(QStringLiteral("type")).toString() != QLatin1String("state"))
            continue;
        const QJsonArray diffRows = payload.value(QStringLiteral("diff")).toObject().value(QStringLiteral("channels")).toArray();
        QVERIFY(diffRows.size() >= 3);
        if (vid == QLatin1String("velix.snapshot-diff.panel"))
            sawPanel = true;
        else if (vid == QLatin1String("velix.snapshot-diff.summary-tile"))
            sawTile = true;
    }
    QVERIFY(sawPanel);
    QVERIFY(sawTile);
    QVERIFY2(errors().isEmpty(), qPrintable(errors().join(QStringLiteral("; "))));
}
