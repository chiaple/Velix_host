#include "data/extensionhost.h"

#include "data/channelstore.h"
#include "data/commandregistry.h"
#include "data/scriptwatchdog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJSValueIterator>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace Extension {

namespace {

// velix.* 接口：用 JS 包一层原生的 bridge(权限检查、数据转换都在原生那边)，
// 让扩展拿到的是 VS Code 那种写法：registerCommand 返回带 dispose() 的对象、事件用 onDidXxx(回调)
const char kPrelude[] = R"JS(
(function (bridge, info) {
    'use strict';
    function disposable(fn) {
        var done = false;
        return { dispose: function () { if (!done) { done = true; fn(); } } };
    }
    function needFunction(fn) {
        if (typeof fn !== 'function')
            throw new TypeError('参数应为函数');
    }
    function listen(event, fn) {
        needFunction(fn);
        var handle = bridge.addListener(event, fn);
        return disposable(function () { bridge.removeListener(handle); });
    }
    function text(args) {
        return Array.prototype.map.call(args, function (a) {
            if (typeof a === 'string') return a;
            if (a instanceof Error) return String(a);
            try { var s = JSON.stringify(a); return s === undefined ? String(a) : s; } catch (e) { return String(a); }
        }).join(' ');
    }
    function bytes(data) {
        if (typeof data === 'string') return data;
        if (data instanceof ArrayBuffer) data = new Uint8Array(data);
        if (data && typeof data.length === 'number') {
            var out = [];
            for (var i = 0; i < data.length; ++i) out.push(Number(data[i]) & 0xff);
            return out;
        }
        throw new TypeError('send 只接受文本、字节数组、Uint8Array 或 ArrayBuffer');
    }
    var velix = {
        extension: Object.freeze(info),
        commands: Object.freeze({
            registerCommand: function (id, fn) {
                needFunction(fn);
                id = String(id);
                bridge.registerCommand(id, fn);
                return disposable(function () { bridge.unregisterCommand(id); });
            },
            executeCommand: function (id) {
                return bridge.executeCommand(String(id), Array.prototype.slice.call(arguments, 1));
            },
            getCommands: function () { return bridge.commandIds(); }
        }),
        channels: Object.freeze({
            list: function () { return bridge.channelList(); },
            latest: function (key) { return bridge.channelLatest(key); },
            onDidUpdate: function (fn) { return listen('channels', fn); }
        }),
        device: Object.freeze({
            isConnected: function () { return bridge.deviceConnected(); },
            send: function (data) { return bridge.deviceSend(bytes(data)); },
            onDidReceiveLine: function (fn) { return listen('line', fn); }
        }),
        window: Object.freeze({
            showInformationMessage: function (m) { bridge.message(0, String(m)); },
            showWarningMessage: function (m) { bridge.message(1, String(m)); },
            showErrorMessage: function (m) { bridge.message(2, String(m)); },
            setStatusBarMessage: function (m, ms) { bridge.statusMessage(String(m), Number(ms) || 0); }
        }),
        storage: Object.freeze({
            get: function (key, fallback) {
                var v = bridge.storageGet(String(key));
                return v === undefined ? fallback : v;
            },
            set: function (key, value) { bridge.storageSet(String(key), value); },
            keys: function () { return bridge.storageKeys(); }
        }),
        views: Object.freeze({
            postMessage: function (id, data) { bridge.postToView(String(id), data === undefined ? null : data); },
            onDidReceiveMessage: function (id, fn) { return listen('view:' + String(id), fn); }
        }),
        configuration: Object.freeze({
            get: function (key) { return bridge.configGet(String(key)); },
            update: function (key, value) { bridge.configUpdate(String(key), value); }
        })
    };
    var console = Object.freeze({
        log: function () { bridge.log(0, text(arguments)); },
        info: function () { bridge.log(0, text(arguments)); },
        warn: function () { bridge.log(1, text(arguments)); },
        error: function () { bridge.log(2, text(arguments)); }
    });
    return {
        velix: Object.freeze(velix),
        console: console,
        setTimeout: function (fn, ms) { needFunction(fn); return bridge.setTimer(fn, Number(ms) || 0, false); },
        setInterval: function (fn, ms) { needFunction(fn); return bridge.setTimer(fn, Number(ms) || 0, true); },
        clearTimeout: function (id) { bridge.clearTimer(Number(id) || 0); },
        clearInterval: function (id) { bridge.clearTimer(Number(id) || 0); },
        // activate / 命令返回 Promise 时：失败了记下来(没人等它)
        watch: function (result) {
            if (result && typeof result.then === 'function')
                result.then(undefined, function (e) { bridge.log(2, text([e])); });
        },
        dispose: function (list) {
            for (var i = list.length - 1; i >= 0; --i) {
                try { if (list[i] && typeof list[i].dispose === 'function') list[i].dispose(); }
                catch (e) { bridge.log(2, text([e])); }
            }
        }
    };
})
)JS";

// 返回值写成文字存进变量：整数不带 .0，对象 / 数组写成 JSON
QString resultText(const QJSValue &value)
{
    if (value.isUndefined() || value.isNull())
        return QString();
    if (value.isBool())
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isNumber()) {
        const double number = value.toNumber();
        if (std::isfinite(number) && number == std::floor(number) && std::abs(number) < 1e15)
            return QString::number(qint64(number));
        return QString::number(number, 'g', 15);
    }
    if (value.isString())
        return value.toString();
    return QString::fromUtf8(QJsonDocument::fromVariant(value.toVariant()).toJson(QJsonDocument::Compact));
}

QJsonObject readJsonFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

} // namespace

// 一个扩展运行起来的样子：自己的 JS 引擎、看门狗、注册的命令、定时器和事件回调。
// 自己(QObject)就是给 JS 的 bridge
class Runtime : public QObject
{
    Q_OBJECT
public:
    Runtime(Host *host, const Manifest &manifest)
        : m_host(host)
        , m_manifest(manifest)
        , m_engine(std::make_unique<QJSEngine>())
    {
        QJSEngine::setObjectOwnership(this, QJSEngine::CppOwnership);
    }
    ~Runtime() override { shutdown(); }

    const Manifest &manifest() const { return m_manifest; }
    bool hasCommand(const QString &id) const { return m_commands.contains(id); }
    bool hasPermission(const QString &permission) const { return m_manifest.permissions.contains(permission); }

    bool start(QString *error);
    void stop();      // 调 deactivate、dispose subscriptions，再 shutdown
    void shutdown();  // 不再进 JS：停定时器、清回调

    // 在看门狗下调 JS。超时 = 停用扩展；异常 = 记下来。返回是否成功
    bool call(const QJSValue &fn, const QJSValueList &args, const QString &what, QJSValue *result = nullptr,
              QString *error = nullptr);
    bool runCommand(const QString &id, const QVariantList &args, QVariant *result, QString *error);
    void runFlowStep(const FlowStep &declaration, StepCall *call);
    void emitEvent(const QString &event, const QJSValueList &args);
    bool hasListeners(const QString &event) const;
    QJSValue toScript(const QJsonValue &value) { return m_engine->toScriptValue(value.toVariant()); }

    // ---- 给 JS 的 bridge ----
    Q_INVOKABLE void registerCommand(const QString &id, const QJSValue &fn);
    Q_INVOKABLE void unregisterCommand(const QString &id);
    Q_INVOKABLE QJSValue executeCommand(const QString &id, const QJSValue &args);
    Q_INVOKABLE QStringList commandIds() const;
    Q_INVOKABLE QJSValue channelList();
    Q_INVOKABLE QJSValue channelLatest(const QJSValue &key);
    Q_INVOKABLE int addListener(const QString &event, const QJSValue &fn);
    Q_INVOKABLE void removeListener(int handle);
    Q_INVOKABLE bool deviceConnected() const;
    Q_INVOKABLE bool deviceSend(const QJSValue &data);
    Q_INVOKABLE void message(int level, const QString &text);
    Q_INVOKABLE void statusMessage(const QString &text, int timeoutMs);
    Q_INVOKABLE QJSValue storageGet(const QString &key);
    Q_INVOKABLE void storageSet(const QString &key, const QJSValue &value);
    Q_INVOKABLE QStringList storageKeys();
    Q_INVOKABLE QJSValue configGet(const QString &key);
    Q_INVOKABLE void configUpdate(const QString &key, const QJSValue &value);
    Q_INVOKABLE int setTimer(const QJSValue &fn, int ms, bool repeat);
    Q_INVOKABLE void clearTimer(int id);
    Q_INVOKABLE void log(int level, const QString &text);
    Q_INVOKABLE void postToView(const QString &viewId, const QJSValue &data);

private:
    bool loadModule(const QString &file, QJSValue *exports, QString *error);
    bool require(const QString &permission);
    void throwError(const QString &message);
    QJsonObject &storage();
    void saveStorage();
    void checkChannels();

    Host *m_host;
    Manifest m_manifest;
    std::unique_ptr<QJSEngine> m_engine;
    ScriptWatchdog m_watchdog;
    QJSValue m_helpers;   // kPrelude 返回的对象
    QJSValue m_exports;   // module.exports
    QJSValue m_context;   // 传给 activate 的 context
    QHash<QString, QJSValue> m_commands;
    QHash<QString, QJSValue> m_stepModules;  // 流程步骤的 handler 文件 → exports(同一个文件只执行一次)
    QHash<int, QPair<QString, QJSValue>> m_listeners;  // 编号 → (事件, 回调)
    QHash<int, QTimer *> m_timers;
    QTimer *m_channelTimer = nullptr;
    qint64 m_lastFrames = -1;
    int m_nextId = 1;
    int m_depth = 0;
    bool m_dead = false;
    bool m_storageLoaded = false;
    QJsonObject m_storage;
};

bool Runtime::start(QString *error)
{
    QJSValue prelude = m_engine->evaluate(QString::fromUtf8(kPrelude), QStringLiteral("velix-prelude.js"));
    QJSValue info = m_engine->newObject();
    info.setProperty(QStringLiteral("id"), m_manifest.id);
    info.setProperty(QStringLiteral("name"), m_manifest.name);
    info.setProperty(QStringLiteral("version"), m_manifest.version);
    info.setProperty(QStringLiteral("path"), m_manifest.dirPath);
    m_helpers = prelude.call({m_engine->newQObject(this), info});
    if (m_helpers.isError()) {
        *error = scriptErrorText(m_helpers);
        return false;
    }
    QJSValue global = m_engine->globalObject();
    for (const char *name : {"velix", "console", "setTimeout", "setInterval", "clearTimeout", "clearInterval"})
        global.setProperty(QString::fromLatin1(name), m_helpers.property(QString::fromLatin1(name)));

    m_context = m_engine->newObject();
    m_context.setProperty(QStringLiteral("subscriptions"), m_engine->newArray());
    m_context.setProperty(QStringLiteral("extensionPath"), m_manifest.dirPath);
    m_context.setProperty(QStringLiteral("extensionId"), m_manifest.id);
    if (m_manifest.main.isEmpty())
        return true;  // 只有流程步骤这类单独文件的扩展：没有 activate
    if (!loadModule(m_manifest.main, &m_exports, error))
        return false;
    const QJSValue activate = m_exports.property(QStringLiteral("activate"));
    if (activate.isCallable()) {
        QJSValue result;
        if (!call(activate, {m_context}, QStringLiteral("activate"), &result, error))
            return false;
        m_helpers.property(QStringLiteral("watch")).call({result});
    }
    return !m_dead;
}

// 按 CommonJS 执行扩展里的一个 JS 文件，拿到它的 exports
bool Runtime::loadModule(const QString &file, QJSValue *exports, QString *error)
{
    QFile handle(QDir(m_manifest.dirPath).filePath(file));
    if (!handle.open(QIODevice::ReadOnly)) {
        *error = tr("无法读取 %1").arg(file);
        return false;
    }
    const QString source = QString::fromUtf8(handle.readAll());
    // 包成函数(开头不换行，报错的行号跟文件对得上)
    QJSValue module = m_engine->newObject();
    module.setProperty(QStringLiteral("exports"), m_engine->newObject());
    QJSValue factory;
    QString failure;
    const bool loaded = m_watchdog.execute(m_engine.get(), [&] {
        factory = m_engine->evaluate(QStringLiteral("(function (module, exports) {") + source + QStringLiteral("\n})"),
                                     file);
    }, failure, Host::kCallTimeoutMs);
    if (!loaded || factory.isError()) {
        *error = loaded ? scriptErrorText(factory) : failure;
        return false;
    }
    if (!call(factory, {module, module.property(QStringLiteral("exports"))}, tr("加载 %1").arg(file), nullptr, error))
        return false;
    *exports = module.property(QStringLiteral("exports"));
    return true;
}

// 流程步骤：handler 文件导出 run(args, ctx)。ctx.vars 读写变量，ctx.line 最近等到的一行，ctx.log(...) 写日志；
// 返回 false 或抛异常算失败，其他返回值存进 saveAs。返回 Promise 不等(流程是同步执行的)，算出错
void Runtime::runFlowStep(const FlowStep &declaration, StepCall *call)
{
    QJSValue exports = m_stepModules.value(declaration.handler);
    if (exports.isUndefined()) {
        if (!loadModule(declaration.handler, &exports, &call->error))
            return;
        m_stepModules.insert(declaration.handler, exports);
    }
    const QJSValue run = exports.property(QStringLiteral("run"));
    if (!run.isCallable()) {
        call->error = tr("%1 未导出 run(args, ctx) 函数").arg(declaration.handler);
        return;
    }
    // 参数按声明的类型转换：number → 数字，boolean → true / false，其余是文字
    QJSValue args = m_engine->newObject();
    for (auto it = call->args.cbegin(); it != call->args.cend(); ++it) {
        const QString text = it.value().toString();
        QString type;
        for (const StepParam &param : declaration.params) {
            if (param.name == it.key())
                type = param.type;
        }
        bool isNumber = false;
        const double number = text.trimmed().toDouble(&isNumber);
        if (type == QLatin1String("number") && isNumber)
            args.setProperty(it.key(), number);
        else if (type == QLatin1String("boolean"))
            args.setProperty(it.key(), text.trimmed() == QLatin1String("true") || text.trimmed() == QLatin1String("1"));
        else
            args.setProperty(it.key(), text);
    }
    // 变量：像数的是数(跟「执行脚本」一样)；跑完跟原来的比，改了的交回去
    QJSValue vars = m_engine->newObject();
    QHash<QString, QJSValue> before;
    for (auto it = call->vars.cbegin(); it != call->vars.cend(); ++it) {
        bool isNumber = false;
        const double number = it.value().trimmed().toDouble(&isNumber);
        const QJSValue value = isNumber && !it.value().trimmed().isEmpty() ? QJSValue(number) : QJSValue(it.value());
        vars.setProperty(it.key(), value);
        before.insert(it.key(), value);
    }
    QJSValue logs = m_engine->newArray();
    QJSValue ctx = m_engine->evaluate(QStringLiteral(
        "(function (vars, line, logs, text) { return { vars: vars, line: line, "
        "log: function () { logs.push(Array.prototype.map.call(arguments, function (a) {"
        " return typeof a === 'string' ? a : JSON.stringify(a); }).join(' ')); } }; })"))
        .call({vars, QJSValue(call->line), logs});
    QJSValue value;
    const bool ran = this->call(run, {args, ctx}, tr("流程步骤 %1").arg(declaration.type), &value, &call->error);
    const int count = logs.property(QStringLiteral("length")).toInt();
    for (int i = 0; i < count && i < 50; ++i)
        call->logs.append(logs.property(quint32(i)).toString());
    if (!ran)
        return;
    QJSValueIterator it(vars);
    while (it.hasNext()) {
        it.next();
        const auto old = before.constFind(it.name());
        if (old != before.cend() && old->strictlyEquals(it.value()))
            continue;
        call->changedVars.insert(it.name(), resultText(it.value()));
    }
    if (value.isBool() && !value.toBool())
        return;  // ok 保持 false，error 空：引擎写「返回了 false」
    if (value.isObject() && value.property(QStringLiteral("then")).isCallable()) {
        call->error = tr("流程步骤 %1 返回了 Promise：run 需要直接返回结果，不能是 async 函数").arg(declaration.type);
        return;
    }
    call->result = resultText(value);
    call->ok = true;
}

void Runtime::stop()
{
    if (m_dead)
        return;
    const QJSValue deactivate = m_exports.property(QStringLiteral("deactivate"));
    if (deactivate.isCallable())
        call(deactivate, {}, QStringLiteral("deactivate"));
    if (!m_dead && !m_context.isUndefined())
        call(m_helpers.property(QStringLiteral("dispose")), {m_context.property(QStringLiteral("subscriptions"))},
             QStringLiteral("dispose"));
    shutdown();
}

void Runtime::shutdown()
{
    m_dead = true;
    // 可能正在某个定时器自己的 timeout 里(超时停用)：停下来，稍后再删
    for (QTimer *timer : std::as_const(m_timers)) {
        timer->stop();
        timer->deleteLater();
    }
    m_timers.clear();
    if (m_channelTimer) {
        m_channelTimer->stop();
        m_channelTimer->deleteLater();
        m_channelTimer = nullptr;
    }
    m_listeners.clear();
    m_commands.clear();
}

bool Runtime::call(const QJSValue &fn, const QJSValueList &args, const QString &what, QJSValue *result,
                   QString *error)
{
    if (m_dead || !fn.isCallable())
        return false;
    QJSValue value;
    QString failure;
    auto operation = [&] { value = fn.call(args); };
    if (m_depth > 0) {
        operation();  // 扩展自己调自己(executeCommand 自己的命令)：外层的看门狗已经在计时
    } else {
        ++m_depth;
        m_watchdog.execute(m_engine.get(), operation, failure, Host::kCallTimeoutMs);
        --m_depth;
    }
    if (!failure.isEmpty()) {
        const QString text = tr("%1 执行超过 %2 秒，扩展已停用(请检查是否存在死循环)")
                                 .arg(what).arg(Host::kCallTimeoutMs / 1000.0);
        if (error)
            *error = text;
        m_host->fail(m_manifest.id, text);
        return false;
    }
    if (value.isError()) {
        const QString text = QStringLiteral("%1：%2").arg(what, scriptErrorText(value));
        if (error)
            *error = text;
        emit m_host->logMessage(m_manifest.id, Host::Level::Error, text);
        return false;
    }
    if (result)
        *result = value;
    return true;
}

bool Runtime::runCommand(const QString &id, const QVariantList &args, QVariant *result, QString *error)
{
    const QJSValue handler = m_commands.value(id);
    QJSValueList list;
    for (const QVariant &arg : args)
        list.append(m_engine->toScriptValue(arg));
    QJSValue value;
    if (!call(handler, list, tr("命令 %1").arg(id), &value, error))
        return false;
    if (m_dead)
        return false;
    m_helpers.property(QStringLiteral("watch")).call({value});
    if (result)
        *result = (value.isUndefined() || value.isCallable()) ? QVariant() : value.toVariant();
    return true;
}

void Runtime::emitEvent(const QString &event, const QJSValueList &args)
{
    // 回调里可能 dispose 自己：先拷一份
    const auto listeners = m_listeners;
    for (auto it = listeners.cbegin(); it != listeners.cend() && !m_dead; ++it) {
        if (it.value().first == event && m_listeners.contains(it.key()))
            call(it.value().second, args, event == QLatin1String("line")       ? QStringLiteral("onDidReceiveLine")
                                          : event.startsWith(QLatin1String("view:")) ? QStringLiteral("onDidReceiveMessage")
                                                                                      : QStringLiteral("onDidUpdate"));
    }
}

bool Runtime::hasListeners(const QString &event) const
{
    for (const auto &entry : m_listeners) {
        if (entry.first == event)
            return true;
    }
    return false;
}

void Runtime::throwError(const QString &message)
{
    m_engine->throwError(QJSValue::GenericError, message);
}

bool Runtime::require(const QString &permission)
{
    if (hasPermission(permission))
        return true;
    throwError(tr("扩展未申请「%1」权限(请在 manifest.json 的 permissions 中添加 \"%2\")")
                   .arg(permissionLabel(permission), permission));
    return false;
}

void Runtime::registerCommand(const QString &id, const QJSValue &fn)
{
    if (!id.startsWith(m_manifest.publisher + QLatin1Char('.'))) {
        throwError(tr("命令 ID 必须以「%1.」开头：%2").arg(m_manifest.publisher, id));
        return;
    }
    if (m_commands.contains(id)) {
        throwError(tr("命令已注册：%1").arg(id));
        return;
    }
    m_commands.insert(id, fn);
}

void Runtime::unregisterCommand(const QString &id)
{
    m_commands.remove(id);
}

QJSValue Runtime::executeCommand(const QString &id, const QJSValue &args)
{
    // 自己或别的扩展的命令：马上执行，返回命令的返回值
    if (m_host->providesCommand(id)) {
        QVariantList list;
        const int n = args.property(QStringLiteral("length")).toInt();
        for (int i = 0; i < n; ++i)
            list.append(args.property(quint32(i)).toVariant());
        QString error;
        QVariant result;
        if (!m_host->executeCommand(id, list, &result, &error)) {
            throwError(error);
            return {};
        }
        return m_engine->toScriptValue(result);
    }
    // 内置命令：发送、运行流程要有相应权限。排到当前这段扩展代码结束后再执行
    // (内置命令可能弹对话框，不能在看门狗计时里等用户)
    CommandRegistry *registry = m_host->m_commands;
    if (!registry || !registry->find(id, nullptr)) {
        throwError(tr("找不到命令：%1").arg(id));
        return QJSValue(false);
    }
    if ((id.startsWith(QLatin1String("velix.command.send:")) || id == QLatin1String("velix.connect"))
        && !require(QStringLiteral("device:send")))
        return QJSValue(false);
    if (id.startsWith(QLatin1String("velix.flow.")) && !require(QStringLiteral("automation")))
        return QJSValue(false);
    QPointer<CommandRegistry> guard(registry);
    QTimer::singleShot(0, registry, [guard, id] {
        if (guard)
            guard->execute(id);
    });
    return QJSValue(true);
}

QStringList Runtime::commandIds() const
{
    QStringList ids;
    if (m_host->m_commands) {
        for (const auto &command : m_host->m_commands->all())
            ids.append(command.id);
    }
    for (const auto &runtime : m_host->m_runtimes) {
        for (auto it = runtime->m_commands.cbegin(); it != runtime->m_commands.cend(); ++it) {
            if (!ids.contains(it.key()))
                ids.append(it.key());
        }
    }
    return ids;
}

QJSValue Runtime::channelList()
{
    if (!require(QStringLiteral("channels:read")))
        return {};
    ChannelStore *store = m_host->m_channels;
    QJSValue list = m_engine->newArray();
    for (int i = 0; store && i < store->count(); ++i) {
        const ChannelStore::Channel &c = store->channel(i);
        QJSValue item = m_engine->newObject();
        item.setProperty(QStringLiteral("index"), i);
        item.setProperty(QStringLiteral("name"), c.name);
        item.setProperty(QStringLiteral("unit"), c.unit);
        item.setProperty(QStringLiteral("address"), c.address);
        item.setProperty(QStringLiteral("virtual"), c.virtualChannel);
        list.setProperty(quint32(i), item);
    }
    return list;
}

QJSValue Runtime::channelLatest(const QJSValue &key)
{
    if (!require(QStringLiteral("channels:read")))
        return {};
    ChannelStore *store = m_host->m_channels;
    if (!store)
        return QJSValue(QJSValue::NullValue);
    const int index = key.isNumber() ? key.toInt() : store->findChannel(key.toString());
    if (index < 0 || index >= store->count())
        return QJSValue(QJSValue::NullValue);
    const float value = store->latestValue(index);
    return std::isnan(value) ? QJSValue(QJSValue::NullValue) : QJSValue(double(value));
}

int Runtime::addListener(const QString &event, const QJSValue &fn)
{
    if (event == QLatin1String("channels")) {
        if (!require(QStringLiteral("channels:read")))
            return 0;
        if (!m_channelTimer) {
            // 通道数据每秒可能几千帧：不逐帧通知，最多每 100 ms 一次，有新数据才发
            m_channelTimer = new QTimer;
            m_channelTimer->setInterval(Host::kChannelEventIntervalMs);
            connect(m_channelTimer, &QTimer::timeout, this, &Runtime::checkChannels);
            m_lastFrames = m_host->m_channels ? m_host->m_channels->totalFrames() : 0;
            m_channelTimer->start();
        }
    } else if (event == QLatin1String("line")) {
        if (!require(QStringLiteral("terminal:read")))
            return 0;
    } else if (event.startsWith(QLatin1String("view:"))) {
        const QString viewId = event.mid(5);
        if (m_host->ownerOfView(viewId) != m_manifest.id) {
            throwError(tr("只能接收自己声明的面板或控件的消息：%1").arg(viewId));
            return 0;
        }
    } else {
        throwError(tr("不支持的事件：%1").arg(event));
        return 0;
    }
    const int handle = m_nextId++;
    m_listeners.insert(handle, {event, fn});
    return handle;
}

void Runtime::removeListener(int handle)
{
    m_listeners.remove(handle);
    if (m_channelTimer && !hasListeners(QStringLiteral("channels"))) {
        m_channelTimer->deleteLater();
        m_channelTimer = nullptr;
    }
}

void Runtime::checkChannels()
{
    ChannelStore *store = m_host->m_channels;
    if (!store || m_dead)
        return;
    const qint64 frames = store->totalFrames();
    if (frames == m_lastFrames)
        return;
    m_lastFrames = frames;
    QJSValue event = m_engine->newObject();
    event.setProperty(QStringLiteral("frames"), double(frames));
    emitEvent(QStringLiteral("channels"), {event});
}

bool Runtime::deviceConnected() const
{
    return m_host->m_services.isConnected && m_host->m_services.isConnected();
}

bool Runtime::deviceSend(const QJSValue &data)
{
    if (!require(QStringLiteral("device:send")))
        return false;
    QByteArray bytes;
    if (data.isString()) {
        bytes = data.toString().toUtf8();
    } else {
        const int n = data.property(QStringLiteral("length")).toInt();
        bytes.reserve(n);
        for (int i = 0; i < n; ++i)
            bytes.append(char(data.property(quint32(i)).toInt() & 0xff));
    }
    if (bytes.isEmpty()) {
        throwError(tr("发送的内容为空"));
        return false;
    }
    QString error = tr("当前环境不支持发送");
    if (!m_host->m_services.send || !m_host->m_services.send(bytes, &error)) {
        throwError(error);
        return false;
    }
    return true;
}

void Runtime::message(int level, const QString &text)
{
    if (m_host->m_services.showMessage)
        m_host->m_services.showMessage(m_manifest, Host::Level(qBound(0, level, 2)), text);
}

void Runtime::statusMessage(const QString &text, int timeoutMs)
{
    if (m_host->m_services.statusMessage)
        m_host->m_services.statusMessage(text, qMax(0, timeoutMs));
}

QJsonObject &Runtime::storage()
{
    if (!m_storageLoaded) {
        m_storageLoaded = true;
        if (!m_host->m_storageDir.isEmpty())
            m_storage = readJsonFile(QDir(m_host->m_storageDir).filePath(m_manifest.id + QStringLiteral(".json")));
    }
    return m_storage;
}

void Runtime::saveStorage()
{
    if (m_host->m_storageDir.isEmpty())
        return;
    QDir().mkpath(m_host->m_storageDir);
    QSaveFile file(QDir(m_host->m_storageDir).filePath(m_manifest.id + QStringLiteral(".json")));
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(m_storage).toJson(QJsonDocument::Compact));
        file.commit();
    }
}

QJSValue Runtime::storageGet(const QString &key)
{
    if (!require(QStringLiteral("storage")))
        return {};
    const QJsonValue value = storage().value(key);
    if (value.isUndefined())
        return {};
    return m_engine->toScriptValue(value.toVariant());
}

void Runtime::storageSet(const QString &key, const QJSValue &value)
{
    if (!require(QStringLiteral("storage")))
        return;
    if (m_host->m_storageDir.isEmpty()) {
        throwError(tr("未配置扩展数据的存储位置"));
        return;
    }
    if (value.isUndefined())
        storage().remove(key);
    else
        storage().insert(key, QJsonValue::fromVariant(value.toVariant()));
    saveStorage();
}

QStringList Runtime::storageKeys()
{
    if (!require(QStringLiteral("storage")))
        return {};
    return storage().keys();
}

QJSValue Runtime::configGet(const QString &key)
{
    const QJsonValue value = m_host->configuration(m_manifest.id, key);
    if (value.isUndefined()) {
        throwError(tr("设置项未在 contributes.configuration 中声明：%1").arg(key));
        return {};
    }
    return m_engine->toScriptValue(value.toVariant());
}

void Runtime::configUpdate(const QString &key, const QJSValue &value)
{
    QString error;
    if (!m_host->updateConfiguration(m_manifest.id, key, QJsonValue::fromVariant(value.toVariant()), &error))
        throwError(error);
}

int Runtime::setTimer(const QJSValue &fn, int ms, bool repeat)
{
    if (m_dead)
        return 0;
    const int id = m_nextId++;
    auto *timer = new QTimer;
    timer->setSingleShot(!repeat);
    timer->setInterval(qMax(repeat ? 10 : 0, ms));  // 间隔太小的 setInterval 会占满主线程
    connect(timer, &QTimer::timeout, this, [this, id, fn, repeat] {
        if (!repeat)
            clearTimer(id);
        call(fn, {}, repeat ? QStringLiteral("setInterval") : QStringLiteral("setTimeout"));
    });
    m_timers.insert(id, timer);
    timer->start();
    return id;
}

void Runtime::clearTimer(int id)
{
    if (QTimer *timer = m_timers.take(id)) {
        timer->stop();
        timer->deleteLater();  // 可能正在它自己的 timeout 里
    }
}

void Runtime::postToView(const QString &viewId, const QJSValue &data)
{
    if (m_host->ownerOfView(viewId) != m_manifest.id) {
        throwError(tr("只能给自己声明的面板或控件发消息：%1").arg(viewId));
        return;
    }
    emit m_host->viewMessage(viewId, QJsonValue::fromVariant(data.toVariant()));
}

void Runtime::log(int level, const QString &text)
{
    emit m_host->logMessage(m_manifest.id, Host::Level(qBound(0, level, 2)), text);
}

// ================= Host =================

Host::Host(CommandRegistry *commands, ChannelStore *channels, QObject *parent)
    : QObject(parent)
    , m_commands(commands)
    , m_channels(channels)
{
}

Host::~Host()
{
    // 软件退出时主窗口可能已经拆了一半：停用扩展时不再回调主窗口、不再发信号
    m_services = {};
    blockSignals(true);
    unloadAll();
}

const Manifest *Host::find(const QString &id) const
{
    for (const Manifest &manifest : m_extensions) {
        if (manifest.id == id)
            return &manifest;
    }
    return nullptr;
}

void Host::load(const QList<Manifest> &extensions)
{
    unloadAll();
    m_approvals.clear();  // 重新加载(可能换了版本、改了权限)：重新问
    m_extensions = extensions;
    QStringList startup;
    for (const Manifest &manifest : std::as_const(m_extensions)) {
        m_status.insert(manifest.id, {});
        registerContributedCommands(manifest);
        if (manifest.activationEvents.contains(QStringLiteral("*"))
            || manifest.activationEvents.contains(QStringLiteral("onStartup")))
            startup.append(manifest.id);
    }
    if (!startup.isEmpty()) {
        QTimer::singleShot(0, this, [this, startup] {
            for (const QString &id : startup) {
                if (find(id))
                    activate(id);
            }
        });
    }
}

void Host::unloadAll()
{
    const QStringList ids = m_runtimes.keys();
    for (const QString &id : ids)
        deactivate(id);
    if (m_commands) {
        for (const Manifest &manifest : std::as_const(m_extensions))
            m_commands->removeSource(manifest.id);
    }
    m_extensions.clear();
    m_status.clear();
}

void Host::registerContributedCommands(const Manifest &manifest)
{
    if (!m_commands)
        return;
    for (const Command &declared : manifest.contributes.commands) {
        CommandRegistry::Command command;
        command.id = declared.command;
        command.title = declared.title;
        command.category = declared.category.isEmpty() ? manifest.name : declared.category;
        command.source = manifest.id;
        const QString id = declared.command;
        const QString extensionId = manifest.id;
        command.run = [this, id] { executeCommand(id); };  // 出错的经 logMessage 报给主窗口
        command.enabled = [this, extensionId] { return status(extensionId).state != State::Failed; };
        m_commands->add(command);
    }
}

bool Host::approved(const Manifest &manifest)
{
    const bool dangerous = std::any_of(manifest.permissions.cbegin(), manifest.permissions.cend(), isDangerousPermission);
    if (!dangerous)
        return true;
    if (m_approvals.contains(manifest.id))
        return m_approvals.value(manifest.id);
    const bool ok = m_services.approve && m_services.approve(manifest);
    m_approvals.insert(manifest.id, ok);
    return ok;
}

bool Host::activate(const QString &id, QString *error)
{
    if (m_runtimes.contains(id))
        return true;
    QString failure;
    const Manifest *manifest = find(id);
    if (!manifest) {
        failure = tr("未找到扩展：%1").arg(id);
    } else if (manifest->main.isEmpty() && manifest->contributes.flowSteps.isEmpty()) {
        setState(id, State::Active);  // 只有声明(面板、控件、协议)、没有代码的扩展
        return true;
    } else if (!approved(*manifest)) {
        failure = tr("用户未授权扩展「%1」使用其申请的权限").arg(manifest->name);
        m_status[id].lastError = failure;
        emit stateChanged(id);
        emit logMessage(id, Level::Error, failure);
    } else {
        auto runtime = std::make_shared<Runtime>(this, *manifest);
        m_runtimes.insert(id, runtime);
        if (runtime->start(&failure)) {
            setState(id, State::Active);
            return true;
        }
        if (m_runtimes.contains(id))  // 超时的已经在 fail() 里处理过了
            fail(id, tr("启动失败：%1").arg(failure));
    }
    if (error)
        *error = failure;
    return false;
}

void Host::deactivate(const QString &id)
{
    std::shared_ptr<Runtime> runtime = m_runtimes.take(id);
    if (runtime) {
        runtime->stop();
        // 可能正从这个扩展自己的代码里调过来：等这一轮事件循环结束再销毁引擎
        QTimer::singleShot(0, this, [runtime] {});
    }
    if (m_status.contains(id) && m_status.value(id).state == State::Active)
        setState(id, State::Inactive);
}

bool Host::isActive(const QString &id) const
{
    return status(id).state == State::Active;
}

void Host::fail(const QString &id, const QString &error)
{
    std::shared_ptr<Runtime> runtime = m_runtimes.take(id);
    if (runtime) {
        runtime->shutdown();  // 超时的引擎不能再进：不调 deactivate
        QTimer::singleShot(0, this, [runtime] {});
    }
    setState(id, State::Failed, error);
    emit logMessage(id, Level::Error, error);
}

void Host::setState(const QString &id, State state, const QString &error)
{
    Status &status = m_status[id];
    status.state = state;
    if (!error.isEmpty() || state == State::Active)
        status.lastError = error;
    emit stateChanged(id);
}

bool Host::providesCommand(const QString &commandId) const
{
    for (const auto &runtime : m_runtimes) {
        if (runtime->hasCommand(commandId))
            return true;
    }
    for (const Manifest &manifest : m_extensions) {
        for (const Command &command : manifest.contributes.commands) {
            if (command.command == commandId)
                return true;
        }
    }
    return false;
}

bool Host::executeCommand(const QString &commandId, const QVariantList &args, QVariant *result, QString *error)
{
    std::shared_ptr<Runtime> runtime;
    for (const auto &candidate : std::as_const(m_runtimes)) {
        if (candidate->hasCommand(commandId)) {
            runtime = candidate;
            break;
        }
    }
    if (!runtime) {
        const Manifest *owner = nullptr;
        for (const Manifest &manifest : std::as_const(m_extensions)) {
            for (const Command &command : manifest.contributes.commands) {
                if (command.command == commandId)
                    owner = &manifest;
            }
        }
        if (!owner) {
            if (error)
                *error = tr("没有扩展提供命令：%1").arg(commandId);
            return false;
        }
        const QString ownerId = owner->id;
        const QString ownerName = owner->name;
        QString failure;
        if (!activate(ownerId, &failure)) {
            if (error)
                *error = failure;
            return false;
        }
        runtime = m_runtimes.value(ownerId);
        if (!runtime || !runtime->hasCommand(commandId)) {
            const QString text = tr("扩展「%1」启动后未注册命令 %2(请在 activate 中调用 velix.commands.registerCommand)")
                                     .arg(ownerName, commandId);
            if (error)
                *error = text;
            emit logMessage(ownerId, Level::Error, text);
            return false;
        }
    }
    return runtime->runCommand(commandId, args, result, error);
}

bool Host::providesFlowStep(const QString &type) const
{
    for (const Manifest &manifest : m_extensions) {
        for (const FlowStep &step : manifest.contributes.flowSteps) {
            if (step.type == type)
                return true;
        }
    }
    return false;
}

void Host::runFlowStep(StepCall *call)
{
    const Manifest *owner = nullptr;
    const FlowStep *declaration = nullptr;
    for (const Manifest &manifest : std::as_const(m_extensions)) {
        for (const FlowStep &step : manifest.contributes.flowSteps) {
            if (step.type == call->step) {
                owner = &manifest;
                declaration = &step;
            }
        }
    }
    if (!owner)
        return;  // handled 保持 false
    call->handled = true;
    const FlowStep step = *declaration;  // 先拷一份：启动扩展时 m_extensions 可能被改动
    const QString ownerId = owner->id;
    if (!activate(ownerId, &call->error))
        return;
    const std::shared_ptr<Runtime> runtime = m_runtimes.value(ownerId);
    if (!runtime) {
        call->error = tr("扩展「%1」未运行").arg(owner->name);
        return;
    }
    runtime->runFlowStep(step, call);
}

void Host::notifyLine(const QString &line)
{
    const auto runtimes = m_runtimes;  // 回调里可能停用扩展
    for (const auto &runtime : runtimes) {
        if (runtime->hasListeners(QStringLiteral("line")))
            runtime->emitEvent(QStringLiteral("line"), {QJSValue(line)});
    }
}

QString Host::ownerOfView(const QString &viewId) const
{
    for (const Manifest &manifest : m_extensions) {
        for (const SidebarView &view : manifest.contributes.sidebarViews) {
            if (view.id == viewId)
                return manifest.id;
        }
        for (const Tile &tile : manifest.contributes.tiles) {
            if (tile.type == viewId)
                return manifest.id;
        }
    }
    return {};
}

void Host::viewOpened(const QString &viewId)
{
    const QString owner = ownerOfView(viewId);
    if (!owner.isEmpty() && !m_runtimes.contains(owner) && status(owner).state != State::Failed)
        activate(owner);
}

bool Host::deliverViewMessage(const QString &viewId, const QJsonValue &data)
{
    const QString owner = ownerOfView(viewId);
    if (owner.isEmpty())
        return false;
    if (!m_runtimes.contains(owner) && (status(owner).state == State::Failed || !activate(owner)))
        return false;
    const std::shared_ptr<Runtime> runtime = m_runtimes.value(owner);
    if (!runtime)
        return false;
    runtime->emitEvent(QStringLiteral("view:") + viewId, {runtime->toScript(data)});
    return true;
}

QJsonValue Host::configuration(const QString &extensionId, const QString &key) const
{
    const Manifest *manifest = find(extensionId);
    if (!manifest)
        return QJsonValue::Undefined;
    for (const Setting &setting : manifest->contributes.configuration) {
        if (setting.key != key)
            continue;
        const QVariant saved = QSettings().value(m_settingsPrefix + QLatin1Char('/') + extensionId + QLatin1Char('/') + key);
        if (saved.isValid()) {
            const QJsonValue value = QJsonDocument::fromJson(saved.toString().toUtf8()).object().value(QStringLiteral("v"));
            if (!value.isUndefined())
                return value;
        }
        return setting.defaultValue.isUndefined() ? QJsonValue(QJsonValue::Null) : setting.defaultValue;
    }
    return QJsonValue::Undefined;
}

bool Host::updateConfiguration(const QString &extensionId, const QString &key, const QJsonValue &value,
                               QString *error)
{
    const Manifest *manifest = find(extensionId);
    const Setting *setting = nullptr;
    for (int i = 0; manifest && i < manifest->contributes.configuration.size(); ++i) {
        if (manifest->contributes.configuration.at(i).key == key)
            setting = &manifest->contributes.configuration.at(i);
    }
    auto reject = [error](const QString &text) {
        if (error)
            *error = text;
        return false;
    };
    if (!setting)
        return reject(tr("设置项未在 contributes.configuration 中声明：%1").arg(key));
    const QString settingsKey = m_settingsPrefix + QLatin1Char('/') + extensionId + QLatin1Char('/') + key;
    if (value.isNull() || value.isUndefined()) {
        QSettings().remove(settingsKey);  // 恢复默认
        return true;
    }
    const QString &type = setting->type;
    if (type == QLatin1String("number") && !value.isDouble())
        return reject(tr("设置项 %1 应为数字").arg(key));
    if (type == QLatin1String("boolean") && !value.isBool())
        return reject(tr("设置项 %1 应为 true 或 false").arg(key));
    if (type == QLatin1String("string") && !value.isString())
        return reject(tr("设置项 %1 应为文本").arg(key));
    if (type == QLatin1String("enum") && !setting->enumValues.contains(value.toString()))
        return reject(tr("设置项 %1 只能是：%2").arg(key, setting->enumValues.join(QStringLiteral("、"))));
    QSettings().setValue(settingsKey,
                         QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("v"), value}}).toJson(QJsonDocument::Compact)));
    return true;
}

} // namespace Extension

#include "extensionhost.moc"
