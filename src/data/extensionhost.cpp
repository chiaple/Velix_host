#include "data/extensionhost.h"

#include "data/channelstore.h"
#include "data/commandregistry.h"
#include "data/scriptwatchdog.h"
#include "data/tileextension.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJSValueIterator>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace Extension {

namespace {

constexpr qint64 kMaxFetchBytes = 10LL * 1024 * 1024;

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
    var _nextReqId = 1;
    var _pending = {};
    function makeAsync(starter) {
        return new Promise(function (resolve, reject) {
            var id = _nextReqId++;
            _pending[id] = { resolve: resolve, reject: reject };
            try {
                starter(id);
            } catch (e) {
                delete _pending[id];
                reject(e);
            }
        });
    }
    function settle(id, ok, value, errMsg) {
        var entry = _pending[id];
        if (!entry) return;
        delete _pending[id];
        if (ok) entry.resolve(value);
        else entry.reject(new Error(errMsg || '操作失败'));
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
            stats: function () { return bridge.channelStats(); },
            range: function (key, opts) { return bridge.channelRange(key, opts === undefined ? {} : opts); },
            onDidUpdate: function (fn) { return listen('channels', fn); }
        }),
        device: Object.freeze({
            isConnected: function () { return bridge.deviceConnected(); },
            send: function (data) { return bridge.deviceSend(bytes(data)); },
            onDidReceiveLine: function (fn) { return listen('line', fn); },
            onDidChangeConnection: function (fn) { return listen('connection', fn); }
        }),
        window: Object.freeze({
            showInformationMessage: function (m) { bridge.message(0, String(m)); },
            showWarningMessage: function (m) { bridge.message(1, String(m)); },
            showErrorMessage: function (m) { bridge.message(2, String(m)); },
            setStatusBarMessage: function (m, ms) { bridge.statusMessage(String(m), Number(ms) || 0); },
            setStatusBarItem: function (itemId, opts) {
                var o = (opts && typeof opts === 'object') ? opts : { text: String(opts === undefined ? '' : opts) };
                bridge.setStatusBarItem(String(itemId || ''), o);
            },
            showInputBox: function (opts) {
                return makeAsync(function (id) {
                    bridge.windowInputBox(id, (opts && typeof opts === 'object') ? opts : {});
                });
            },
            showQuickPick: function (items, opts) {
                var list = Array.isArray(items) ? items.slice() : [];
                if (list.length === 0) return Promise.resolve(null);
                return makeAsync(function (id) {
                    bridge.windowQuickPick(id, list, (opts && typeof opts === 'object') ? opts : {});
                }).then(function (idx) {
                    return (typeof idx === 'number' && idx >= 0 && idx < list.length) ? list[idx] : null;
                });
            },
            showOpenDialog: function (opts) {
                return makeAsync(function (id) {
                    bridge.windowOpenDialog(id, (opts && typeof opts === 'object') ? opts : {});
                });
            },
            showSaveDialog: function (content, opts) {
                return makeAsync(function (id) {
                    bridge.windowSaveDialog(id, content === undefined ? '' : content,
                                            (opts && typeof opts === 'object') ? opts : {});
                });
            }
        }),
        net: Object.freeze({
            fetch: function (url, options) {
                return makeAsync(function (id) {
                    bridge.netFetch(id, String(url || ''), (options && typeof options === 'object') ? options : {});
                }).then(function (res) {
                    return Object.freeze({
                        ok: !!res.ok,
                        status: Number(res.status) || 0,
                        statusText: String(res.statusText || ''),
                        url: String(res.url || ''),
                        headers: res.headers || {},
                        text: String(res.text || ''),
                        json: function () { return JSON.parse(String(res.text || 'null')); }
                    });
                });
            }
        }),
        clipboard: Object.freeze({
            readText: function () { return bridge.clipboardReadText(); },
            writeText: function (s) { bridge.clipboardWriteText(String(s === undefined ? '' : s)); }
        }),
        automation: Object.freeze({
            getVar: function (name) { return bridge.automationGetVar(String(name || '')); },
            setVar: function (name, value) { bridge.automationSetVar(String(name || ''), String(value === undefined ? '' : value)); },
            runFlow: function (flowId) { return bridge.automationRunFlow(String(flowId || '')); }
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
            update: function (key, value) { bridge.configUpdate(String(key), value); },
            onDidChange: function (fn) { return listen('config', fn); }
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
        makeRequire: function (fromDir) {
            return function require(request) { return bridge.requireModule(fromDir, String(request || '')); };
        },
        settle: settle,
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

QJSValue toJsValue(QJSEngine *engine, const QJsonValue &value)
{
    if (!engine)
        return {};
    switch (value.type()) {
    case QJsonValue::Undefined:
        return QJSValue(QJSValue::UndefinedValue);
    case QJsonValue::Null:
        return QJSValue(QJSValue::NullValue);
    case QJsonValue::Bool:
        return QJSValue(value.toBool());
    case QJsonValue::Double:
        return QJSValue(value.toDouble());
    case QJsonValue::String:
        return QJSValue(value.toString());
    case QJsonValue::Array: {
        const QJsonArray arr = value.toArray();
        QJSValue jsArr = engine->newArray(uint(arr.size()));
        for (int i = 0; i < arr.size(); ++i)
            jsArr.setProperty(quint32(i), toJsValue(engine, arr.at(i)));
        return jsArr;
    }
    case QJsonValue::Object: {
        const QJsonObject obj = value.toObject();
        QJSValue jsObj = engine->newObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            jsObj.setProperty(it.key(), toJsValue(engine, it.value()));
        return jsObj;
    }
    }
    return QJSValue(QJSValue::UndefinedValue);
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
    QJSValue toScript(const QJsonValue &value) { return toJsValue(m_engine.get(), value); }

    // ---- 给 JS 的 bridge ----
    Q_INVOKABLE void registerCommand(const QString &id, const QJSValue &fn);
    Q_INVOKABLE void unregisterCommand(const QString &id);
    Q_INVOKABLE QJSValue executeCommand(const QString &id, const QJSValue &args);
    Q_INVOKABLE QStringList commandIds() const;
    Q_INVOKABLE QJSValue channelList();
    Q_INVOKABLE QJSValue channelLatest(const QJSValue &key);
    Q_INVOKABLE QJSValue channelStats();
    Q_INVOKABLE QJSValue channelRange(const QJSValue &key, const QJSValue &opts);
    Q_INVOKABLE int addListener(const QString &event, const QJSValue &fn);
    Q_INVOKABLE void removeListener(int handle);
    Q_INVOKABLE bool deviceConnected() const;
    Q_INVOKABLE bool deviceSend(const QJSValue &data);
    Q_INVOKABLE void message(int level, const QString &text);
    Q_INVOKABLE void statusMessage(const QString &text, int timeoutMs);
    Q_INVOKABLE void setStatusBarItem(const QString &itemId, const QJSValue &opts);
    Q_INVOKABLE void windowInputBox(int reqId, const QJSValue &opts);
    Q_INVOKABLE void windowQuickPick(int reqId, const QJSValue &items, const QJSValue &opts);
    Q_INVOKABLE void windowOpenDialog(int reqId, const QJSValue &opts);
    Q_INVOKABLE void windowSaveDialog(int reqId, const QJSValue &content, const QJSValue &opts);
    Q_INVOKABLE void netFetch(int reqId, const QString &url, const QJSValue &opts);
    Q_INVOKABLE QString clipboardReadText();
    Q_INVOKABLE void clipboardWriteText(const QString &text);
    Q_INVOKABLE QString automationGetVar(const QString &name);
    Q_INVOKABLE void automationSetVar(const QString &name, const QString &value);
    Q_INVOKABLE bool automationRunFlow(const QString &flowId);
    Q_INVOKABLE QJSValue storageGet(const QString &key);
    Q_INVOKABLE void storageSet(const QString &key, const QJSValue &value);
    Q_INVOKABLE QStringList storageKeys();
    Q_INVOKABLE QJSValue configGet(const QString &key);
    Q_INVOKABLE void configUpdate(const QString &key, const QJSValue &value);
    Q_INVOKABLE QJSValue requireModule(const QString &fromDir, const QString &request);
    Q_INVOKABLE int setTimer(const QJSValue &fn, int ms, bool repeat);
    Q_INVOKABLE void clearTimer(int id);
    Q_INVOKABLE void log(int level, const QString &text);
    Q_INVOKABLE void postToView(const QString &viewId, const QJSValue &data);

private:
    bool loadModule(const QString &file, QJSValue *exports, QString *error);
    void settleAsync(int reqId, bool ok, const QJSValue &value, const QString &error = {});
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
    QHash<QString, QJSValue> m_moduleCache;  // require('./...') 已加载模块缓存
    QHash<int, QPair<QString, QJSValue>> m_listeners;  // 编号 → (事件, 回调)
    QHash<int, QTimer *> m_timers;
    QNetworkAccessManager *m_nam = nullptr;
    QSet<QNetworkReply *> m_replies;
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
    QJSValue initialExports = m_engine->newObject();
    module.setProperty(QStringLiteral("exports"), initialExports);
    m_moduleCache.insert(file, initialExports);

    QJSValue factory;
    QString failure;
    const QString wrapped = QStringLiteral("(function (module, exports, require) {") + source + QStringLiteral("\n})");
    bool loaded = true;
    if (m_depth > 0) {
        factory = m_engine->evaluate(wrapped, file);
    } else {
        loaded = m_watchdog.execute(m_engine.get(), [&] {
            factory = m_engine->evaluate(wrapped, file);
        }, failure, Host::kCallTimeoutMs);
    }
    if (!loaded || factory.isError()) {
        m_moduleCache.remove(file);
        *error = loaded ? scriptErrorText(factory) : failure;
        return false;
    }

    const QString modDir = QFileInfo(file).path();
    const QString cleanDir = (modDir == QLatin1String(".")) ? QString() : modDir;
    const QJSValue reqFn = m_helpers.property(QStringLiteral("makeRequire")).call({QJSValue(cleanDir)});
    if (!call(factory, {module, initialExports, reqFn}, tr("加载 %1").arg(file), nullptr, error)) {
        m_moduleCache.remove(file);
        return false;
    }
    const QJSValue finalExports = module.property(QStringLiteral("exports"));
    m_moduleCache.insert(file, finalExports);
    *exports = finalExports;
    return true;
}

QJSValue Runtime::requireModule(const QString &fromDir, const QString &request)
{
    if (m_manifest.dirPath.isEmpty()) {
        throwError(tr("当前扩展无目录上下文，无法加载模块：%1").arg(request));
        return {};
    }
    const QString trimmed = request.trimmed();
    if (!trimmed.startsWith(QLatin1String("./")) && !trimmed.startsWith(QLatin1String("../"))) {
        throwError(tr("仅支持扩展目录内的相对路径模块（例如 ./utils.js）：%1").arg(request));
        return {};
    }

    const QString joined = fromDir.isEmpty() ? trimmed : (fromDir + QLatin1Char('/') + trimmed);
    const QString cleaned = QDir::cleanPath(joined);
    QStringList candidates;
    if (cleaned == QLatin1String(".")) {
        candidates << QStringLiteral("index.js");
    } else {
        candidates << cleaned;
        if (!cleaned.endsWith(QLatin1String(".js"), Qt::CaseInsensitive)
            && !cleaned.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) {
            candidates << (cleaned + QStringLiteral(".js"))
                       << (cleaned + QStringLiteral(".json"))
                       << (cleaned + QStringLiteral("/index.js"));
        }
    }

    const bool isResource = m_manifest.dirPath.startsWith(QLatin1String(":/"));
    const QString canonRoot = isResource ? QString() : QFileInfo(m_manifest.dirPath).canonicalFilePath();

    QString resolvedRel;
    for (const QString &cand : std::as_const(candidates)) {
        if (!isSafeRelativePath(cand))
            continue;
        const QString fullPath = QDir(m_manifest.dirPath).filePath(cand);
        const QFileInfo fi(fullPath);
        if (!fi.exists() || !fi.isFile())
            continue;
        if (!isResource) {
            const QString canonFile = fi.canonicalFilePath();
            if (canonRoot.isEmpty() || canonFile.isEmpty() || !canonFile.startsWith(canonRoot + QLatin1Char('/'))) {
                throwError(tr("模块路径超出扩展目录沙盒：%1").arg(request));
                return {};
            }
        }
        resolvedRel = cand;
        break;
    }

    if (resolvedRel.isEmpty()) {
        throwError(tr("找不到模块：%1").arg(request));
        return {};
    }
    if (m_moduleCache.contains(resolvedRel))
        return m_moduleCache.value(resolvedRel);

    if (resolvedRel.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) {
        QFile f(QDir(m_manifest.dirPath).filePath(resolvedRel));
        if (!f.open(QIODevice::ReadOnly)) {
            throwError(tr("无法读取模块 %1").arg(resolvedRel));
            return {};
        }
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
        if (pe.error != QJsonParseError::NoError) {
            throwError(tr("JSON 模块解析失败 %1：%2").arg(resolvedRel, pe.errorString()));
            return {};
        }
        const QJsonValue rootVal = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
        const QJSValue val = toScript(rootVal);
        m_moduleCache.insert(resolvedRel, val);
        return val;
    }

    QJSValue exports;
    QString err;
    if (!loadModule(resolvedRel, &exports, &err)) {
        throwError(err);
        return {};
    }
    return exports;
}

void Runtime::settleAsync(int reqId, bool ok, const QJSValue &value, const QString &error)
{
    if (m_dead || !m_helpers.isObject())
        return;
    const QJSValue settleFn = m_helpers.property(QStringLiteral("settle"));
    if (settleFn.isCallable())
        call(settleFn, {QJSValue(reqId), QJSValue(ok), value, QJSValue(error)}, QStringLiteral("asyncCallback"));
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
    const auto replies = m_replies;
    m_replies.clear();
    for (QNetworkReply *reply : replies) {
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
    if (m_channelTimer) {
        m_channelTimer->stop();
        m_channelTimer->deleteLater();
        m_channelTimer = nullptr;
    }
    m_moduleCache.clear();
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
            call(it.value().second, args,
                 event == QLatin1String("line")
                     ? QStringLiteral("onDidReceiveLine")
                     : (event == QLatin1String("connection")
                            ? QStringLiteral("onDidChangeConnection")
                            : (event == QLatin1String("config")
                                   ? QStringLiteral("onDidChange")
                                   : (event.startsWith(QLatin1String("view:")) ? QStringLiteral("onDidReceiveMessage")
                                                                               : QStringLiteral("onDidUpdate")))));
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

QJSValue Runtime::channelStats()
{
    if (!require(QStringLiteral("channels:read")))
        return {};
    ChannelStore *store = m_host->m_channels;
    QJSValue obj = m_engine->newObject();
    obj.setProperty(QStringLiteral("count"), store ? store->count() : 0);
    obj.setProperty(QStringLiteral("totalFrames"), store ? double(store->totalFrames()) : 0.0);
    obj.setProperty(QStringLiteral("bufferedFrames"), store ? double(store->bufferedFrames()) : 0.0);
    obj.setProperty(QStringLiteral("capacity"), store ? double(store->capacity()) : 0.0);
    return obj;
}

QJSValue Runtime::channelRange(const QJSValue &key, const QJSValue &opts)
{
    if (!require(QStringLiteral("channels:read")))
        return {};
    qint64 fromFrame = -1;
    qint64 count = 5000;
    int targetPoints = 1000;
    if (opts.isObject()) {
        const QJSValue fv = opts.property(QStringLiteral("fromFrame"));
        if (fv.isNumber())
            fromFrame = qint64(fv.toNumber());
        const QJSValue cv = opts.property(QStringLiteral("count"));
        if (cv.isNumber())
            count = qint64(cv.toNumber());
        const QJSValue tv = opts.property(QStringLiteral("targetPoints"));
        if (tv.isNumber())
            targetPoints = tv.toInt();
    }
    const QJsonValue keyJson = QJsonValue::fromVariant(key.toVariant());
    const QJsonObject res = TileExtension::queryChannelRange(m_host->m_channels, keyJson, fromFrame, count, targetPoints);
    return toScript(res);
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
    } else if (event == QLatin1String("connection") || event == QLatin1String("config")) {
        // 连接状态和扩展自身配置变更无需额外危险权限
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

void Runtime::setStatusBarItem(const QString &itemId, const QJSValue &opts)
{
    const StatusItem *declared = nullptr;
    for (const StatusItem &s : m_manifest.contributes.statusBar) {
        if (s.id == itemId) {
            declared = &s;
            break;
        }
    }
    if (!declared) {
        throwError(tr("状态栏项未在 contributes.statusBar 中声明：%1").arg(itemId));
        return;
    }
    QString text = declared->text;
    QString tooltip = declared->tooltip;
    bool visible = true;
    if (opts.isObject()) {
        const QJSValue tv = opts.property(QStringLiteral("text"));
        if (!tv.isUndefined())
            text = tv.toString();
        const QJSValue tipv = opts.property(QStringLiteral("tooltip"));
        if (!tipv.isUndefined())
            tooltip = tipv.toString();
        const QJSValue vv = opts.property(QStringLiteral("visible"));
        if (!vv.isUndefined())
            visible = vv.toBool();
    }
    emit m_host->statusBarItemUpdated(m_manifest.id, itemId, text, tooltip, visible);
}

void Runtime::windowInputBox(int reqId, const QJSValue &opts)
{
    const QJsonObject optObj = opts.isObject() ? QJsonValue::fromVariant(opts.toVariant()).toObject() : QJsonObject();
    QPointer<Runtime> guard(this);
    QTimer::singleShot(0, this, [guard, reqId, optObj] {
        if (!guard || guard->m_dead)
            return;
        if (!guard->m_host->m_services.showInputBox) {
            guard->settleAsync(reqId, false, QJSValue(), tr("当前环境不支持输入框"));
            return;
        }
        const std::optional<QString> res = guard->m_host->m_services.showInputBox(optObj);
        if (!guard || guard->m_dead)
            return;
        guard->settleAsync(reqId, true, res ? QJSValue(*res) : QJSValue(QJSValue::NullValue));
    });
}

void Runtime::windowQuickPick(int reqId, const QJSValue &items, const QJSValue &opts)
{
    QJsonArray itemArr;
    const int n = items.property(QStringLiteral("length")).toInt();
    for (int i = 0; i < n; ++i) {
        const QJSValue it = items.property(quint32(i));
        if (it.isObject()) {
            QJsonObject obj;
            obj.insert(QStringLiteral("label"), it.property(QStringLiteral("label")).toString());
            const QJSValue desc = it.property(QStringLiteral("description"));
            if (!desc.isUndefined())
                obj.insert(QStringLiteral("description"), desc.toString());
            const QJSValue detail = it.property(QStringLiteral("detail"));
            if (!detail.isUndefined())
                obj.insert(QStringLiteral("detail"), detail.toString());
            itemArr.append(obj);
        } else {
            itemArr.append(QJsonObject{{QStringLiteral("label"), it.toString()}});
        }
    }
    const QJsonObject optObj = opts.isObject() ? QJsonValue::fromVariant(opts.toVariant()).toObject() : QJsonObject();
    QPointer<Runtime> guard(this);
    QTimer::singleShot(0, this, [guard, reqId, itemArr, optObj] {
        if (!guard || guard->m_dead)
            return;
        if (!guard->m_host->m_services.showQuickPick) {
            guard->settleAsync(reqId, false, QJSValue(), tr("当前环境不支持快选列表"));
            return;
        }
        const std::optional<int> picked = guard->m_host->m_services.showQuickPick(itemArr, optObj);
        if (!guard || guard->m_dead)
            return;
        guard->settleAsync(reqId, true, picked ? QJSValue(*picked) : QJSValue(QJSValue::NullValue));
    });
}

void Runtime::windowOpenDialog(int reqId, const QJSValue &opts)
{
    const QJsonObject optObj = opts.isObject() ? QJsonValue::fromVariant(opts.toVariant()).toObject() : QJsonObject();
    QPointer<Runtime> guard(this);
    QTimer::singleShot(0, this, [guard, reqId, optObj] {
        if (!guard || guard->m_dead)
            return;
        if (!guard->m_host->m_services.showOpenDialog) {
            guard->settleAsync(reqId, false, QJSValue(), tr("当前环境不支持文件打开对话框"));
            return;
        }
        const std::optional<QJsonObject> res = guard->m_host->m_services.showOpenDialog(optObj);
        if (!guard || guard->m_dead)
            return;
        guard->settleAsync(reqId, true,
                           res ? guard->toScript(*res) : QJSValue(QJSValue::NullValue));
    });
}

void Runtime::windowSaveDialog(int reqId, const QJSValue &content, const QJSValue &opts)
{
    const QJsonObject optObj = opts.isObject() ? QJsonValue::fromVariant(opts.toVariant()).toObject() : QJsonObject();
    const QString encoding = optObj.value(QStringLiteral("encoding")).toString(QStringLiteral("utf8")).toLower();
    QByteArray bytes;
    if (content.isString()) {
        const QString s = content.toString();
        bytes = (encoding == QLatin1String("base64")) ? QByteArray::fromBase64(s.toLatin1()) : s.toUtf8();
    } else if (content.isArray()) {
        const int n = content.property(QStringLiteral("length")).toInt();
        bytes.reserve(n);
        for (int i = 0; i < n; ++i)
            bytes.append(char(content.property(quint32(i)).toInt() & 0xff));
    }

    QPointer<Runtime> guard(this);
    QTimer::singleShot(0, this, [guard, reqId, bytes, optObj] {
        if (!guard || guard->m_dead)
            return;
        if (!guard->m_host->m_services.showSaveDialog) {
            guard->settleAsync(reqId, false, QJSValue(), tr("当前环境不支持文件保存对话框"));
            return;
        }
        const std::optional<QJsonObject> res = guard->m_host->m_services.showSaveDialog(bytes, optObj);
        if (!guard || guard->m_dead)
            return;
        guard->settleAsync(reqId, true,
                           res ? guard->toScript(*res) : QJSValue(QJSValue::NullValue));
    });
}

void Runtime::netFetch(int reqId, const QString &urlStr, const QJSValue &opts)
{
    if (!require(QStringLiteral("network")))
        return;

    const QUrl url(urlStr.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        throwError(tr("仅支持 http/https 请求：%1").arg(urlStr));
        return;
    }

    QString method = QStringLiteral("GET");
    QByteArray body;
    int timeoutMs = 15000;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "VelixHost/2.0");

    if (opts.isObject()) {
        const QJSValue mv = opts.property(QStringLiteral("method"));
        if (!mv.isUndefined() && !mv.toString().trimmed().isEmpty())
            method = mv.toString().trimmed().toUpper();
        const QJSValue hv = opts.property(QStringLiteral("headers"));
        if (hv.isObject()) {
            QJSValueIterator it(hv);
            while (it.hasNext()) {
                it.next();
                req.setRawHeader(it.name().toUtf8(), it.value().toString().toUtf8());
            }
        }
        const QJSValue bv = opts.property(QStringLiteral("body"));
        if (!bv.isUndefined() && !bv.isNull())
            body = bv.toString().toUtf8();
        const QJSValue tv = opts.property(QStringLiteral("timeoutMs"));
        if (tv.isNumber())
            timeoutMs = qBound(1000, tv.toInt(), 30000);
    }

    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);

    if (!body.isEmpty() && !req.hasRawHeader("Content-Type"))
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain; charset=utf-8"));

    QNetworkReply *reply = m_nam->sendCustomRequest(req, method.toLatin1(), body);
    if (!reply) {
        throwError(tr("无法创建网络请求"));
        return;
    }
    m_replies.insert(reply);

    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    auto timedOut = std::make_shared<bool>(false);
    auto tooLarge = std::make_shared<bool>(false);
    QPointer<Runtime> guard(this);

    connect(timer, &QTimer::timeout, reply, [reply, timedOut] {
        *timedOut = true;
        reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply, tooLarge](qint64 rec, qint64 tot) {
        if (rec > kMaxFetchBytes || tot > kMaxFetchBytes) {
            *tooLarge = true;
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [guard, reqId, reply, timer, timedOut, tooLarge] {
        timer->stop();
        timer->deleteLater();
        if (guard)
            guard->m_replies.remove(reply);

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString statusText = reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString();
        const QString finalUrl = reply->url().toString();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        const auto rawHeaders = reply->rawHeaderPairs();
        const QByteArray payload = (*timedOut || *tooLarge) ? QByteArray() : reply->readAll();
        reply->deleteLater();

        if (!guard || guard->m_dead)
            return;
        if (*timedOut) {
            guard->settleAsync(reqId, false, QJSValue(), tr("网络请求超时"));
            return;
        }
        if (*tooLarge) {
            guard->settleAsync(reqId, false, QJSValue(), tr("响应体超过 10MB 限制"));
            return;
        }
        if (netErr != QNetworkReply::NoError && status == 0) {
            guard->settleAsync(reqId, false, QJSValue(), errStr);
            return;
        }

        QJSValue resObj = guard->m_engine->newObject();
        resObj.setProperty(QStringLiteral("ok"), status >= 200 && status < 300);
        resObj.setProperty(QStringLiteral("status"), status);
        resObj.setProperty(QStringLiteral("statusText"), statusText);
        resObj.setProperty(QStringLiteral("url"), finalUrl);
        resObj.setProperty(QStringLiteral("text"), QString::fromUtf8(payload));
        QJSValue hdrObj = guard->m_engine->newObject();
        for (const auto &pair : rawHeaders)
            hdrObj.setProperty(QString::fromLatin1(pair.first).toLower(), QString::fromUtf8(pair.second));
        resObj.setProperty(QStringLiteral("headers"), hdrObj);
        guard->settleAsync(reqId, true, resObj);
    });
    timer->start(timeoutMs);
}

QString Runtime::clipboardReadText()
{
    return m_host->m_services.clipboardRead ? m_host->m_services.clipboardRead() : QString();
}

void Runtime::clipboardWriteText(const QString &text)
{
    if (m_host->m_services.clipboardWrite)
        m_host->m_services.clipboardWrite(text);
}

QString Runtime::automationGetVar(const QString &name)
{
    if (!require(QStringLiteral("automation")))
        return {};
    return m_host->m_services.getAutomationVar ? m_host->m_services.getAutomationVar(name) : QString();
}

void Runtime::automationSetVar(const QString &name, const QString &value)
{
    if (!require(QStringLiteral("automation")))
        return;
    if (m_host->m_services.setAutomationVar)
        m_host->m_services.setAutomationVar(name, value);
}

bool Runtime::automationRunFlow(const QString &flowId)
{
    if (!require(QStringLiteral("automation")))
        return false;
    QString err = tr("当前环境不支持运行自动化流程");
    if (!m_host->m_services.runAutomationFlow || !m_host->m_services.runAutomationFlow(flowId, &err)) {
        throwError(err);
        return false;
    }
    return true;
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
    return toScript(value);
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
    return toScript(value);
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

void Host::notifyConnectionChanged(bool connected, const QString &description)
{
    const auto runtimes = m_runtimes;
    for (const auto &runtime : runtimes) {
        if (!runtime->hasListeners(QStringLiteral("connection")))
            continue;
        const QJsonObject payload{
            {QStringLiteral("connected"), connected},
            {QStringLiteral("description"), description},
        };
        runtime->emitEvent(QStringLiteral("connection"), {runtime->toScript(payload)});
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
    } else {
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
    }
    const QJsonValue effective = configuration(extensionId, key);
    emit configurationChanged(extensionId, key, effective);
    if (const std::shared_ptr<Runtime> runtime = m_runtimes.value(extensionId);
        runtime && runtime->hasListeners(QStringLiteral("config"))) {
        const QJsonObject ev{{QStringLiteral("key"), key}, {QStringLiteral("value"), effective}};
        runtime->emitEvent(QStringLiteral("config"), {runtime->toScript(ev)});
    }
    return true;
}

} // namespace Extension

#include "extensionhost.moc"
