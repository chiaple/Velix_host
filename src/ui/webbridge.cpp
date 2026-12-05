#include "ui/webbridge.h"

#include <QColor>
#include <QJsonDocument>

#include <cmath>

#include "data/channelstore.h"
#include "ui/theme.h"

namespace {

QString colorHex(const QColor &c)
{
    if (!c.isValid())
        return QStringLiteral("#888888");
    if (c.alpha() == 255)
        return c.name(QColor::HexRgb);
    return QStringLiteral("rgba(%1,%2,%3,%4)")
        .arg(c.red())
        .arg(c.green())
        .arg(c.blue())
        .arg(c.alphaF(), 0, 'f', 3);
}

QString toCompactJson(const QJsonValue &val)
{
    if (val.isObject())
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Compact));
    if (val.isArray())
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Compact));
    const QString wrapped = QString::fromUtf8(QJsonDocument(QJsonArray{val}).toJson(QJsonDocument::Compact));
    return wrapped.mid(1, wrapped.size() - 2);
}

} // namespace

QJsonArray WebBridge::snapshotChannels(const ChannelStore *store)
{
    QJsonArray arr;
    if (!store)
        return arr;
    const int n = store->count();
    for (int i = 0; i < n; ++i) {
        const auto &ch = store->channel(i);
        const double val = double(store->latestValue(i));
        QJsonObject item;
        item.insert(QStringLiteral("index"), i);
        item.insert(QStringLiteral("name"), ch.name);
        item.insert(QStringLiteral("unit"), ch.unit);
        item.insert(QStringLiteral("color"), ch.color.isValid() ? ch.color.name(QColor::HexRgb) : QString());
        item.insert(QStringLiteral("virtual"), ch.virtualChannel);
        item.insert(QStringLiteral("static"), ch.staticChannel);
        if (std::isfinite(val))
            item.insert(QStringLiteral("value"), val);
        else
            item.insert(QStringLiteral("value"), QJsonValue::Null);
        arr.append(item);
    }
    return arr;
}

QJsonObject WebBridge::snapshotChannelStats(const ChannelStore *store)
{
    if (!store) {
        return QJsonObject{
            {QStringLiteral("count"), 0},
            {QStringLiteral("totalFrames"), 0},
            {QStringLiteral("bufferedFrames"), 0},
            {QStringLiteral("capacity"), 0},
        };
    }
    return QJsonObject{
        {QStringLiteral("count"), store->count()},
        {QStringLiteral("totalFrames"), store->totalFrames()},
        {QStringLiteral("bufferedFrames"), qint64(store->bufferedFrames())},
        {QStringLiteral("capacity"), qint64(store->capacity())},
    };
}

QJsonArray WebBridge::snapshotChannelHistory(const ChannelStore *store,
                                              const QJsonValue &nameOrIndex,
                                              int maxPoints,
                                              int *resolvedIndex,
                                              QString *resolvedName,
                                              QString *resolvedUnit)
{
    QJsonArray values;
    if (resolvedIndex) *resolvedIndex = -1;
    if (resolvedName) resolvedName->clear();
    if (resolvedUnit) resolvedUnit->clear();
    if (!store || store->count() <= 0)
        return values;

    int idx = -1;
    if (nameOrIndex.isDouble()) {
        idx = nameOrIndex.toInt(-1);
    } else {
        const QString key = nameOrIndex.toString().trimmed();
        bool ok = false;
        const int parsed = key.toInt(&ok);
        idx = ok ? parsed : store->findChannel(key);
    }
    if (idx < 0 || idx >= store->count())
        return values;

    const auto &ch = store->channel(idx);
    if (resolvedIndex) *resolvedIndex = idx;
    if (resolvedName) *resolvedName = ch.name;
    if (resolvedUnit) *resolvedUnit = ch.unit;

    const qsizetype n = ch.samples.size();
    const qsizetype take = qBound(1, maxPoints, 2000);
    const qsizetype actual = qMin(n, take);
    const qsizetype from = n - actual;
    ch.samples.forEach(from, actual, [&](float v) {
        if (std::isfinite(v))
            values.append(double(v));
        else
            values.append(QJsonValue::Null);
    });
    return values;
}

QJsonObject WebBridge::snapshotThemeColors()
{
    QJsonObject obj;
    for (const Theme::ColorInfo &info : Theme::colorInfos())
        obj.insert(info.key, colorHex(Theme::color(info.key)));
    return obj;
}

QString WebBridge::buildCssVarsScript(const QJsonObject &themeColors, bool isDark)
{
    auto pick = [&](const char *key, const char *fallback) {
        const QString v = themeColors.value(QString::fromLatin1(key)).toString();
        return v.isEmpty() ? QString::fromLatin1(fallback) : v;
    };
    const QString varsJson = QString::fromUtf8(QJsonDocument(QJsonObject{
        {QStringLiteral("--velix-accent"), pick("accent", "#3b82f6")},
        {QStringLiteral("--velix-text"), pick("text", isDark ? "#e6e8eb" : "#1f2328")},
        {QStringLiteral("--velix-muted"), pick("mutedText", isDark ? "#8a9099" : "#5f6773")},
        {QStringLiteral("--velix-bg"), pick("tileBg", isDark ? "#16181c" : "#ffffff")},
        {QStringLiteral("--velix-surface"), pick("surfaceBg", isDark ? "#1c1f24" : "#f4f5f7")},
        {QStringLiteral("--velix-border"), pick("cardBorder", isDark ? "#2a2e37" : "#dfe2e8")},
        {QStringLiteral("--velix-success"), pick("success", "#30a46c")},
        {QStringLiteral("--velix-warning"), pick("warning", "#f5a524")},
        {QStringLiteral("--velix-danger"), pick("danger", "#e5484d")},
        // 别名：生成的页面常用这几个名字，没有就会退回页面里写死的深色
        {QStringLiteral("--velix-tile-bg"), pick("tileBg", isDark ? "#16181c" : "#ffffff")},
        {QStringLiteral("--velix-text-muted"), pick("mutedText", isDark ? "#8a9099" : "#5f6773")},
        {QStringLiteral("--velix-surface-alt"), pick("buttonBg", isDark ? "#22262d" : "#eef0f3")},
    }).toJson(QJsonDocument::Compact));

    return QStringLiteral(
               "(function(){const v=%1;const r=document.documentElement;if(!r)return;"
               "for(const k in v){r.style.setProperty(k,v[k]);}"
               "r.setAttribute('data-theme',%2?'dark':'light');})();")
        .arg(varsJson, isDark ? QStringLiteral("true") : QStringLiteral("false"));
}

QString WebBridge::buildDispatchScript(const QString &type, const QJsonValue &payload)
{
    const QString payloadJson = QString::fromUtf8(
        QJsonDocument(QJsonObject{{QStringLiteral("payload"), payload}}).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "if(window.__velixDispatch){window.__velixDispatch(%1,(%2).payload);}")
        .arg(toCompactJson(type), payloadJson);
}

QString WebBridge::buildResolveScript(const QString &reqId, const QJsonValue &result, const QString &error)
{
    QJsonObject wrap{{QStringLiteral("result"), result}};
    if (!error.isEmpty())
        wrap.insert(QStringLiteral("error"), error);
    const QString wrapJson = QString::fromUtf8(QJsonDocument(wrap).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "if(window.__velixResolve){const w=%1;window.__velixResolve(%2,w.result,w.error||'');}")
        .arg(wrapJson, toCompactJson(reqId));
}

QString WebBridge::buildBootstrapScript(const QString &pageId, const QStringList &permissions,
                                         const QJsonObject &themeColors,
                                         bool isDark,
                                         const QJsonObject &settings,
                                         const QJsonArray &channels,
                                         const QJsonObject &connectionState,
                                         const QJsonObject &timeWindowState,
                                         const QJsonObject &channelStats,
                                         const QJsonArray &files)
{
    const bool allowChannels = permissions.contains(QStringLiteral("channels:read"));
    const bool allowTheme = permissions.contains(QStringLiteral("theme:read"));
    const bool allowStorage = permissions.contains(QStringLiteral("storage"));
    const bool allowFiles = permissions.contains(QStringLiteral("files:read"));

    const QJsonObject initialColors = allowTheme ? themeColors : QJsonObject();
    const QJsonArray initialChannels = allowChannels ? channels : QJsonArray();
    const QJsonObject initialSettings = allowStorage ? settings : QJsonObject();
    const QJsonArray initialFiles = allowFiles ? files : QJsonArray();
    const QJsonObject initialStats = (allowChannels && !channelStats.isEmpty())
                                         ? channelStats
                                         : snapshotChannelStats(nullptr);
    const QJsonObject initialConn = connectionState.isEmpty()
                                        ? QJsonObject{
                                              {QStringLiteral("connected"), false},
                                              {QStringLiteral("connecting"), false},
                                              {QStringLiteral("description"), QString()},
                                          }
                                        : connectionState;
    const QJsonObject initialTw = timeWindowState.isEmpty()
                                      ? QJsonObject{{QStringLiteral("size"), 0}, {QStringLiteral("paused"), false},
                                                    {QStringLiteral("firstFrame"), 0}, {QStringLiteral("count"), 0},
                                                    {QStringLiteral("viewFirst"), 0}, {QStringLiteral("span"), 0},
                                                    {QStringLiteral("frameIntervalUs"), 0.0},
                                                    {QStringLiteral("cursorsShown"), false},
                                                    {QStringLiteral("cursorA"), 0}, {QStringLiteral("cursorB"), 0}}
                                      : timeWindowState;

    const QString cssVars = buildCssVarsScript(themeColors, isDark);
    const QString permsJson = toCompactJson(QJsonArray::fromStringList(permissions));
    const QString channelsJson = toCompactJson(initialChannels);
    const QString statsJson = toCompactJson(initialStats);
    const QString settingsJson = toCompactJson(initialSettings);
    const QString colorsJson = toCompactJson(initialColors);
    const QString extIdJson = toCompactJson(pageId);
    const QString connJson = toCompactJson(initialConn);
    const QString twJson = toCompactJson(initialTw);
    const QString filesJson = toCompactJson(initialFiles);

    QString script = QStringLiteral(R"JS((function(){
  if (window.velix) return;
  const perms = new Set(%1);
  let _channels = %2;
  let _stats = %3;
  let _settings = %4;
  let _colors = %5;
  let _dark = %6;
  let _connection = %8;
  let _timeWindow = %9;
  let _files = %10;
  let _reqSeq = 1;
  const _pendingReqs = new Map();
  const _frameListeners = new Set();
  const _topologyListeners = new Set();
  const _terminalListeners = new Set();
  const _framesListeners = new Set();
  const _connectionListeners = new Set();
  const _timeWindowListeners = new Set();
  const _themeListeners = new Set();
  const _extensionListeners = new Set();
  const _fileListeners = new Set();
  const _storageListeners = new Set();

  function post(obj) {
    const raw = JSON.stringify(obj);
    try {
      const wk = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.velixBridge;
      if (wk) { wk.postMessage(raw); return; }
      const wv2 = window.chrome && window.chrome.webview;
      if (wv2 && typeof wv2.postMessage === 'function') { wv2.postMessage(obj); return; }
      if (window.velixNative && typeof window.velixNative.postMessage === 'function') {
        window.velixNative.postMessage(raw);
      }
    } catch (e) {}
  }

  // 限流捕获运行时错误与 warn/error 日志，回传工作室控制台与控件错误条
  let _logCount = 0;
  let _logResetAt = 0;
  function sendDebug(level, msg) {
    const now = Date.now();
    if (now - _logResetAt > 1000) { _logCount = 0; _logResetAt = now; }
    if (_logCount >= 50) return;
    ++_logCount;
    post({ type: 'debug.log', level: level, message: String(msg || '').slice(0, 1200) });
  }
  window.addEventListener('error', (ev) => {
    const loc = ev.filename ? (' (' + ev.filename + ':' + ev.lineno + ':' + ev.colno + ')') : '';
    sendDebug('error', (ev.message || 'Uncaught error') + loc);
  });
  window.addEventListener('unhandledrejection', (ev) => {
    const r = ev.reason;
    const msg = (r && r.message) ? r.message : String(r || 'Unhandled promise rejection');
    sendDebug('error', msg);
  });
  for (const lvl of ['warn', 'error']) {
    const orig = console[lvl];
    if (typeof orig === 'function') {
      console[lvl] = function(...args) {
        try { orig.apply(console, args); } catch (e) {}
        try {
          const text = args.map(a => typeof a === 'object' ? JSON.stringify(a) : String(a)).join(' ');
          sendDebug(lvl, text);
        } catch (e) {}
      };
    }
  }

  function request(type, payload) {
    return new Promise((resolve, reject) => {
      const id = 'r' + (_reqSeq++);
      _pendingReqs.set(id, { resolve, reject });
      post(Object.assign({ type: type, reqId: id }, payload || {}));
    });
  }

  window.__velixResolve = function(reqId, result, error) {
    const entry = _pendingReqs.get(reqId);
    if (!entry) return;
    _pendingReqs.delete(reqId);
    if (error) entry.reject(new Error(error));
    else entry.resolve(result);
  };

  window.__velixDispatch = function(type, payload) {
    if (type === 'channels') {
      if (Array.isArray(payload)) {
        _channels = payload;
      } else if (payload && typeof payload === 'object') {
        _channels = Array.isArray(payload.channels) ? payload.channels : [];
        if (payload.stats) _stats = payload.stats;
      }
      _frameListeners.forEach(fn => { try { fn(_channels, _stats); } catch (e) {} });
    } else if (type === 'channels.topology') {
      if (payload && typeof payload === 'object') {
        if (Array.isArray(payload.channels)) _channels = payload.channels;
        if (payload.stats) _stats = payload.stats;
      }
      const ev = { channels: _channels.slice(), stats: Object.assign({}, _stats) };
      _topologyListeners.forEach(fn => { try { fn(ev); } catch (e) {} });
    } else if (type === 'terminal') {
      const items = Array.isArray(payload) ? payload : (payload ? [payload] : []);
      items.forEach(item => { _terminalListeners.forEach(fn => { try { fn(item); } catch (e) {} }); });
    } else if (type === 'frames') {
      const items = Array.isArray(payload) ? payload : (payload ? [payload] : []);
      items.forEach(item => { _framesListeners.forEach(fn => { try { fn(item); } catch (e) {} }); });
    } else if (type === 'connection') {
      if (payload && typeof payload === 'object') _connection = payload;
      const snap = Object.assign({}, _connection);
      _connectionListeners.forEach(fn => { try { fn(snap); } catch (e) {} });
    } else if (type === 'timeWindow') {
      if (payload && typeof payload === 'object') _timeWindow = payload;
      const snap = Object.assign({}, _timeWindow);
      _timeWindowListeners.forEach(fn => { try { fn(snap); } catch (e) {} });
    } else if (type === 'theme') {
      _dark = !!(payload && payload.dark);
      if (payload && payload.colors) _colors = payload.colors;
      _themeListeners.forEach(fn => { try { fn({ dark: _dark, colors: Object.assign({}, _colors) }); } catch (e) {} });
    } else if (type === 'settings') {
      if (payload && typeof payload === 'object') _settings = payload;
      // 设置被软件改了(AI 助手、导入布局)：通知页面
      const snap = Object.assign({}, _settings);
      _storageListeners.forEach(fn => { try { fn(snap); } catch (e) {} });
    } else if (type === 'files') {
      _files = Array.isArray(payload) ? payload : [];
      _fileListeners.forEach(fn => { try { fn(_files.slice()); } catch (e) {} });
    } else if (type === 'extension.message') {
      _extensionListeners.forEach(fn => { try { fn(payload); } catch (e) {} });
    }
  };

  window.velix = Object.freeze({
    version: 2,
    sdkVersion: '2.0.0',
    extensionId: %7,
    permissions: Array.from(perms),
    channels: Object.freeze({
      list() { return perms.has('channels:read') ? _channels.slice() : []; },
      get(nameOrIndex) {
        if (!perms.has('channels:read')) return null;
        if (typeof nameOrIndex === 'number') return _channels[nameOrIndex] || null;
        return _channels.find(c => c.name === String(nameOrIndex)) || null;
      },
      stats() { return perms.has('channels:read') ? Object.assign({}, _stats) : { count: 0, totalFrames: 0, bufferedFrames: 0, capacity: 0 }; },
      history(nameOrIndex, maxPoints) {
        if (!perms.has('channels:read'))
          return Promise.reject(new Error('missing channels:read permission'));
        return request('channels.history', {
          channel: nameOrIndex === undefined ? 0 : nameOrIndex,
          maxPoints: maxPoints || 200
        });
      },
      range(nameOrIndex, opts) {
        if (!perms.has('channels:read'))
          return Promise.reject(new Error('missing channels:read permission'));
        const o = (opts && typeof opts === 'object') ? opts : {};
        return request('channels.range', {
          channel: nameOrIndex === undefined ? 0 : nameOrIndex,
          fromFrame: o.fromFrame === undefined ? -1 : o.fromFrame,
          count: o.count === undefined ? 5000 : o.count,
          targetPoints: o.targetPoints === undefined ? 1000 : o.targetPoints
        });
      },
      onFrame(cb) {
        if (typeof cb !== 'function') return () => {};
        _frameListeners.add(cb);
        return () => _frameListeners.delete(cb);
      },
      onTopologyChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _topologyListeners.add(cb);
        return () => _topologyListeners.delete(cb);
      }
    }),
    terminal: Object.freeze({
      recent(limit) {
        if (!perms.has('terminal:read'))
          return Promise.reject(new Error('missing terminal:read permission'));
        return request('terminal.recent', { limit: limit || 50 });
      },
      onLine(cb) {
        if (typeof cb !== 'function') return () => {};
        _terminalListeners.add(cb);
        return () => _terminalListeners.delete(cb);
      }
    }),
    frames: Object.freeze({
      recent(limit) {
        if (!perms.has('frames:read'))
          return Promise.reject(new Error('missing frames:read permission'));
        return request('frames.recent', { limit: limit || 50 });
      },
      onFrame(cb) {
        if (typeof cb !== 'function') return () => {};
        _framesListeners.add(cb);
        return () => _framesListeners.delete(cb);
      }
    }),
    connection: Object.freeze({
      state() { return Object.assign({}, _connection); },
      onChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _connectionListeners.add(cb);
        return () => _connectionListeners.delete(cb);
      }
    }),
    timeWindow: Object.freeze({
      state() { return Object.assign({}, _timeWindow); },
      onChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _timeWindowListeners.add(cb);
        return () => _timeWindowListeners.delete(cb);
      },
      setPaused(paused) {
        if (!perms.has('timewindow:control')) return false;
        post({ type: 'timeWindow.setPaused', paused: !!paused });
        return true;
      },
      setSize(frames) {
        if (!perms.has('timewindow:control')) return false;
        post({ type: 'timeWindow.setSize', frames: Number(frames) || 5000 });
        return true;
      },
      setCursorsShown(shown) {
        if (!perms.has('timewindow:control')) return false;
        post({ type: 'timeWindow.setCursorsShown', shown: !!shown });
        return true;
      },
      setCursorFrame(cursor, frame) {
        if (!perms.has('timewindow:control')) return false;
        post({ type: 'timeWindow.setCursorFrame', cursor: cursor, frame: Number(frame) || 0 });
        return true;
      },
      scrollTo(scrollBackFrames) {
        if (!perms.has('timewindow:control')) return false;
        post({ type: 'timeWindow.scrollTo', scrollBackFrames: Number(scrollBackFrames) || 0 });
        return true;
      }
    }),
    device: Object.freeze({
      send(data, opts) {
        if (!perms.has('device:send')) {
          console.warn('[velix] missing device:send permission');
          return false;
        }
        post({ type: 'device.send', data: String(data || ''), hex: !!(opts && opts.hex) });
        return true;
      }
    }),
    automation: Object.freeze({
      getVar(name) {
        if (!perms.has('automation'))
          return Promise.reject(new Error('missing automation permission'));
        return request('automation.getVar', { name: String(name || '') });
      },
      setVar(name, value) {
        if (!perms.has('automation')) return false;
        post({ type: 'automation.setVar', name: String(name || ''), value: String(value === undefined ? '' : value) });
        return true;
      },
      runFlow(flowId) {
        if (!perms.has('automation')) return false;
        post({ type: 'automation.runFlow', flowId: String(flowId || '') });
        return true;
      }
    }),
    theme: Object.freeze({
      isDark() { return _dark; },
      colors() { return perms.has('theme:read') ? Object.assign({}, _colors) : {}; },
      onChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _themeListeners.add(cb);
        return () => _themeListeners.delete(cb);
      }
    }),
    storage: Object.freeze({
      getAll() { return Object.assign({}, _settings); },
      get(key, fallback) { return (key in _settings) ? _settings[key] : fallback; },
      set(key, value) {
        if (!perms.has('storage')) return false;
        _settings[key] = value;
        post({ type: 'storage.set', key: String(key), value: value });
        return true;
      },
      setAll(obj) {
        if (!perms.has('storage')) return false;
        _settings = (obj && typeof obj === 'object') ? Object.assign({}, obj) : {};
        post({ type: 'storage.setAll', settings: _settings });
        return true;
      },
      // 设置被软件改了时回调(页面自己 set 的不回调)
      onChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _storageListeners.add(cb);
        return () => _storageListeners.delete(cb);
      }
    }),
    tile: Object.freeze({
      setTitle(title) {
        post({ type: 'tile.setTitle', title: String(title || '') });
      },
      // 按内容的长宽比调整控件大小(比如视频的 videoWidth / videoHeight)；布局锁定时不调整
      fitAspectRatio(width, height) {
        post({ type: 'tile.fitAspectRatio', width: Number(width) || 0, height: Number(height) || 0 });
      },
      // 锁定长宽比：用户拖动缩放时保持这个比例；传 0 取消
      setAspectLock(width, height) {
        post({ type: 'tile.setAspectLock', width: Number(width) || 0, height: Number(height) || 0 });
      }
    }),
    files: Object.freeze({
      list() { return perms.has('files:read') ? _files.slice() : []; },
      onChange(cb) {
        if (typeof cb !== 'function') return () => {};
        _fileListeners.add(cb);
        return () => _fileListeners.delete(cb);
      },
      pick(opts) {
        const o = (opts && typeof opts === 'object') ? opts : {};
        return request('files.pick', {
          title: String(o.title || ''),
          filter: String(o.filter || '')
        });
      }
    }),
    // 扩展(#9)的面板 / 控件页面跟扩展的 JS 互发消息(扩展那边是 velix.views.postMessage / onDidReceiveMessage)
    extension: Object.freeze({
      postMessage(data) {
        post({ type: 'extension.postMessage', data: data === undefined ? null : data });
      },
      onMessage(cb) {
        if (typeof cb !== 'function') return () => {};
        _extensionListeners.add(cb);
        return () => _extensionListeners.delete(cb);
      }
    })
  });
})();)JS")
                         .arg(permsJson,
                              channelsJson,
                              statsJson,
                              settingsJson,
                              colorsJson,
                              isDark ? QStringLiteral("true") : QStringLiteral("false"),
                              extIdJson,
                              connJson,
                              twJson,
                              filesJson);

    script += QStringLiteral(
                  "\n(function(){const fn=()=>{%1};"
                  "if(document.documentElement)fn();"
                  "else document.addEventListener('DOMContentLoaded',fn,{once:true});})();")
                  .arg(cssVars);
    return script;
}

