#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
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
    void nmeaExample();  // 内置扩展 assets/extensions/nmea-gps：协议解析、「检查定位」步骤、「距起点距离」function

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
