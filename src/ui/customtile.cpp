#include "ui/customtile.h"

#include "data/extensionpages.h"

#include <QApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QShowEvent>
#include <QStackedLayout>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

#include "automation/automationstore.h"
#include "data/channelstore.h"
#include "data/filestore.h"
#include "data/framelog.h"
#include "data/timewindow.h"
#include "ui/localmediaserver.h"
#include "ui/theme.h"
#include "ui/webviewhost.h"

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

QJsonArray CustomTile::snapshotChannels(const ChannelStore *store)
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

QJsonObject CustomTile::snapshotChannelStats(const ChannelStore *store)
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

QJsonObject CustomTile::snapshotTimeWindow(const TimeWindow *window)
{
    if (!window) {
        return QJsonObject{
            {QStringLiteral("size"), 0},
            {QStringLiteral("paused"), false},
            {QStringLiteral("firstFrame"), 0},
            {QStringLiteral("count"), 0},
            {QStringLiteral("viewFirst"), 0},
            {QStringLiteral("span"), 0},
            {QStringLiteral("frameIntervalUs"), 0.0},
            {QStringLiteral("cursorsShown"), false},
            {QStringLiteral("cursorA"), 0},
            {QStringLiteral("cursorB"), 0},
        };
    }
    const TimeWindow::Range range = window->currentRange();
    return QJsonObject{
        {QStringLiteral("size"), qint64(window->size())},
        {QStringLiteral("paused"), window->isPaused()},
        {QStringLiteral("firstFrame"), range.firstFrameNumber},
        {QStringLiteral("count"), qint64(range.count)},
        {QStringLiteral("viewFirst"), range.viewFirst()},
        {QStringLiteral("span"), qint64(range.span())},
        {QStringLiteral("frameIntervalUs"), window->frameIntervalUs()},
        {QStringLiteral("cursorsShown"), window->cursorsShown()},
        {QStringLiteral("cursorA"), window->cursorFrame(TimeWindow::CursorA)},
        {QStringLiteral("cursorB"), window->cursorFrame(TimeWindow::CursorB)},
    };
}

QJsonArray CustomTile::snapshotFrames(const FrameLog *log, qint64 sinceSeq, int maxCount, qint64 *outLastSeq)
{
    QJsonArray arr;
    if (!log) {
        if (outLastSeq)
            *outLastSeq = sinceSeq;
        return arr;
    }
    QList<FrameLog::Record> records = log->since(sinceSeq);
    if (maxCount > 0 && records.size() > maxCount)
        records = records.mid(records.size() - maxCount);

    qint64 lastSeq = sinceSeq;
    for (const FrameLog::Record &r : std::as_const(records)) {
        lastSeq = qMax(lastSeq, r.sequence);
        QString kindStr;
        switch (r.kind) {
        case FrameLog::Kind::Frame: kindStr = QStringLiteral("frame"); break;
        case FrameLog::Kind::Text: kindStr = QStringLiteral("text"); break;
        case FrameLog::Kind::Info: kindStr = QStringLiteral("info"); break;
        case FrameLog::Kind::Discarded: kindStr = QStringLiteral("discarded"); break;
        case FrameLog::Kind::Unknown: kindStr = QStringLiteral("unknown"); break;
        }
        QJsonArray vals;
        for (float v : r.values) {
            if (std::isfinite(v))
                vals.append(double(v));
            else
                vals.append(QJsonValue::Null);
        }
        arr.append(QJsonObject{
            {QStringLiteral("sequence"), r.sequence},
            {QStringLiteral("timestampMs"), r.msecs},
            {QStringLiteral("kind"), kindStr},
            {QStringLiteral("source"), r.source},
            {QStringLiteral("length"), qint64(r.length)},
            {QStringLiteral("rawHex"), QString::fromLatin1(r.raw.toHex(' '))},
            {QStringLiteral("values"), vals},
            {QStringLiteral("note"), r.note},
        });
    }
    if (outLastSeq)
        *outLastSeq = qMax(lastSeq, log->lastSequence());
    return arr;
}

QJsonArray CustomTile::snapshotFiles(const FileStore *files, const QString &hostId)
{
    Q_UNUSED(hostId);
    QJsonArray out;
    if (!files)
        return out;
    for (int i = 0; i < files->count(); ++i) {
        const FileEntry &fe = files->at(i);
        const QFileInfo info(fe.path);
        const bool local = !fe.path.isEmpty() && info.exists() && info.isFile();
        // 没下载的在线文件(#10)：媒体服务按段从在线位置读，直接在线播放
        const bool online = !local && !fe.remote.isEmpty();
        const bool exists = local || online;
        const QString url = local    ? LocalMediaServer::instance()->urlForPath(fe.path)
                          : online ? LocalMediaServer::instance()->urlForRemote(fe.remote)
                                   : QString();
        out.append(QJsonObject{
            {QStringLiteral("id"), fe.id},
            {QStringLiteral("name"), fe.name},
            {QStringLiteral("fileName"), fe.fileName()},
            {QStringLiteral("folder"), fe.folder},
            {QStringLiteral("tags"), QJsonArray::fromStringList(fe.tags)},
            {QStringLiteral("exists"), exists && !url.isEmpty()},
            {QStringLiteral("online"), online},
            {QStringLiteral("size"), local ? double(info.size()) : 0.0},
            {QStringLiteral("url"), url},
        });
    }
    return out;
}

bool CustomTile::applyTimeWindowCommand(const QString &type, const QJsonObject &message, TimeWindow *window)
{
    if (!window)
        return false;
    if (type == QLatin1String("timeWindow.setPaused")) {
        window->setPaused(message.value(QStringLiteral("paused")).toBool(false));
        return true;
    }
    if (type == QLatin1String("timeWindow.setSize")) {
        const qint64 frames = message.value(QStringLiteral("frames")).toInteger(5000);
        if (frames > 0)
            window->setSize(qsizetype(frames));
        return true;
    }
    if (type == QLatin1String("timeWindow.setCursorsShown")) {
        window->setCursorsShown(message.value(QStringLiteral("shown")).toBool(false));
        return true;
    }
    if (type == QLatin1String("timeWindow.setCursorFrame")) {
        const QJsonValue curVal = message.value(QStringLiteral("cursor"));
        TimeWindow::Cursor cursor = TimeWindow::CursorA;
        if (curVal.isString()) {
            const QString s = curVal.toString().trimmed().toUpper();
            cursor = (s == QLatin1String("B") || s == QLatin1String("1"))
                         ? TimeWindow::CursorB
                         : TimeWindow::CursorA;
        } else {
            cursor = (curVal.toInt(0) == 1) ? TimeWindow::CursorB : TimeWindow::CursorA;
        }
        window->setCursorFrame(cursor, message.value(QStringLiteral("frame")).toInteger(0));
        return true;
    }
    if (type == QLatin1String("timeWindow.scrollTo")) {
        window->setScrollBack(qMax<qint64>(0, message.value(QStringLiteral("scrollBackFrames")).toInteger(0)));
        return true;
    }
    return false;
}

QJsonArray CustomTile::snapshotChannelHistory(const ChannelStore *store,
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

QJsonObject CustomTile::snapshotThemeColors()
{
    QJsonObject obj;
    for (const Theme::ColorInfo &info : Theme::colorInfos())
        obj.insert(info.key, colorHex(Theme::color(info.key)));
    return obj;
}

QString CustomTile::buildCssVarsScript(const QJsonObject &themeColors, bool isDark)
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

QString CustomTile::buildDispatchScript(const QString &type, const QJsonValue &payload)
{
    const QString payloadJson = QString::fromUtf8(
        QJsonDocument(QJsonObject{{QStringLiteral("payload"), payload}}).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "if(window.__velixDispatch){window.__velixDispatch(%1,(%2).payload);}")
        .arg(toCompactJson(type), payloadJson);
}

QString CustomTile::buildResolveScript(const QString &reqId, const QJsonValue &result, const QString &error)
{
    QJsonObject wrap{{QStringLiteral("result"), result}};
    if (!error.isEmpty())
        wrap.insert(QStringLiteral("error"), error);
    const QString wrapJson = QString::fromUtf8(QJsonDocument(wrap).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "if(window.__velixResolve){const w=%1;window.__velixResolve(%2,w.result,w.error||'');}")
        .arg(wrapJson, toCompactJson(reqId));
}

QString CustomTile::buildBootstrapScript(const TileExtension &ext,
                                         const QJsonObject &themeColors,
                                         bool isDark,
                                         const QJsonObject &settings,
                                         const QJsonArray &channels,
                                         const QJsonObject &connectionState,
                                         const QJsonObject &timeWindowState,
                                         const QJsonObject &channelStats,
                                         const QJsonArray &files)
{
    const bool allowChannels = ext.permissions.contains(QStringLiteral("channels:read"));
    const bool allowTheme = ext.permissions.contains(QStringLiteral("theme:read"));
    const bool allowStorage = ext.permissions.contains(QStringLiteral("storage"));
    const bool allowFiles = ext.permissions.contains(QStringLiteral("files:read"));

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
                                      ? snapshotTimeWindow(nullptr)
                                      : timeWindowState;

    const QString cssVars = buildCssVarsScript(themeColors, isDark);
    const QString permsJson = toCompactJson(QJsonArray::fromStringList(ext.permissions));
    const QString channelsJson = toCompactJson(initialChannels);
    const QString statsJson = toCompactJson(initialStats);
    const QString settingsJson = toCompactJson(initialSettings);
    const QString colorsJson = toCompactJson(initialColors);
    const QString extIdJson = toCompactJson(ext.id);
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

CustomTile::CustomTile(const QString &title,
                       const QString &extensionId,
                       TileExtensionStore *extensions,
                       ChannelStore *store,
                       Automation::AutomationStore *automation,
                       QWidget *parent)
    : Tile(title, parent)
    , m_extensionId(extensionId)
    , m_extensions(extensions)
    , m_store(store)
    , m_automation(automation)
{
    auto *container = new QWidget(this);
    m_stack = new QStackedLayout(container);
    m_stack->setContentsMargins(0, 0, 0, 0);

    // 全幅无边框：鼠标悬停时名字、✕、缩放把手浮在网页上面，网页大小不变(变了视频之类的画面会跳)
    auto *webWrap = new QWidget(container);
    // 网页是原生视图，它外面这几层也会变成原生视图，原生视图默认不透明(黑底)：设成透明，透出控件底色
    container->setAttribute(Qt::WA_TranslucentBackground);
    webWrap->setAttribute(Qt::WA_TranslucentBackground);
    m_wrapLayout = new QVBoxLayout(webWrap);
    m_wrapLayout->setContentsMargins(0, 0, 0, 0);
    m_wrapLayout->setSpacing(2);

    m_errorBar = new QWidget(webWrap);
    m_errorBar->setVisible(false);
    m_errorBar->setStyleSheet(QStringLiteral(
        "background: rgba(229, 72, 77, 0.16); border: 1px solid rgba(229, 72, 77, 0.45); border-radius: 5px;"));
    auto *errLayout = new QHBoxLayout(m_errorBar);
    errLayout->setContentsMargins(6, 2, 4, 2);
    errLayout->setSpacing(4);
    m_errorLabel = new QLabel(m_errorBar);
    m_errorLabel->setStyleSheet(QStringLiteral("background: transparent; border: none; color: #ff6b72; font-size: 11px;"));
    m_errorLabel->setWordWrap(true);
    auto *dismissErrBtn = new QToolButton(m_errorBar);
    dismissErrBtn->setText(QStringLiteral("✕"));
    dismissErrBtn->setAutoRaise(true);
    dismissErrBtn->setStyleSheet(QStringLiteral("background: transparent; border: none; color: #ff6b72; font-size: 11px;"));
    connect(dismissErrBtn, &QToolButton::clicked, this, [this] { m_errorBar->setVisible(false); });
    errLayout->addWidget(m_errorLabel, 1);
    errLayout->addWidget(dismissErrBtn);

    m_web = new WebViewHost(webWrap);
    m_web->setStreamFileResolver([this](const QString &key) -> QString {
        if (key.startsWith(QLatin1String("picked:")))
            return m_pickedFiles.value(key);
        if (key.startsWith(QLatin1String("file:"))) {
            if (!hasPermission(QStringLiteral("files:read")) || !m_host.files)
                return {};
            const int idx = m_host.files->indexOf(key.mid(5));
            return (idx >= 0) ? m_host.files->at(idx).path : QString();
        }
        return {};
    });
    m_wrapLayout->addWidget(m_errorBar);
    m_wrapLayout->addWidget(m_web, 1);

    m_missingLabel = new QLabel(container);
    m_missingLabel->setAlignment(Qt::AlignCenter);
    m_missingLabel->setWordWrap(true);
    m_missingLabel->setProperty("role", "note");

    m_stack->addWidget(webWrap);
    m_stack->addWidget(m_missingLabel);
    setContent(container);
    makeChromeNative();

    connect(m_web, &WebViewHost::bridgeMessageReceived, this, &CustomTile::onBridgeMessage);
    connect(m_web, &WebViewHost::pageLoaded, this, [this] {
        m_pageLoaded = true;
        pushTheme();
        pushChannelsIfChanged(true);
        pushTimeWindowIfDirty(true);
        pushFiles();
        if (m_host.connectionState)
            onConnectionStateChanged(m_host.connectionState());
    });

    connect(Theme::notifier(), &Theme::Notifier::changed, this, &CustomTile::pushTheme);
    // 扩展发来的消息：同类型的控件都收到(页面还没载入完的收不到，跟 VS Code 的 webview 一样)
    connect(ExtensionPages::hub(), &ExtensionPages::Hub::messageToPage, this,
            [this](const QString &id, const QJsonValue &data) {
                if (id == m_extensionId && m_pageLoaded)
                    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("extension.message"), data));
            });

    if (m_store) {
        auto onTopo = [this] { pushTopologyChanged(); };
        connect(m_store, &ChannelStore::channelsChanged, this, onTopo);
        connect(m_store, &ChannelStore::virtualChannelInserted, this, onTopo);
        connect(m_store, &ChannelStore::virtualChannelRemoved, this, onTopo);
        connect(m_store, &ChannelStore::dataCleared, this, onTopo);
    }

    if (m_extensions) {
        connect(m_extensions, &TileExtensionStore::extensionUpserted, this, [this](const QString &id) {
            if (id == m_extensionId)
                reloadContent();
        });
        connect(m_extensions, &TileExtensionStore::extensionRemoved, this, [this](const QString &id) {
            if (id == m_extensionId)
                reloadContent();
        });
    }

    m_timer = new QTimer(this);
    m_timer->setInterval(33);
    connect(m_timer, &QTimer::timeout, this, &CustomTile::pushTick);
    if (isVisible())
        m_timer->start();

    reloadContent();
}

CustomTile::~CustomTile()
{
    if (m_frameLogAcquired && m_host.frameLog) {
        m_host.frameLog->release();
        m_frameLogAcquired = false;
    }
    if (m_timeWindowConn)
        QObject::disconnect(m_timeWindowConn);
    if (m_filesConn)
        QObject::disconnect(m_filesConn);
}

void CustomTile::setHostContext(const HostContext &ctx)
{
    if (m_frameLogAcquired && m_host.frameLog) {
        m_host.frameLog->release();
        m_frameLogAcquired = false;
    }
    if (m_timeWindowConn) {
        QObject::disconnect(m_timeWindowConn);
        m_timeWindowConn = {};
    }
    if (m_filesConn) {
        QObject::disconnect(m_filesConn);
        m_filesConn = {};
    }

    m_host = ctx;
    if (m_host.timeWindow) {
        m_timeWindowConn = connect(m_host.timeWindow, &TimeWindow::changed, this, [this] {
            m_timeWindowDirty = true;
        });
    }
    if (m_host.files) {
        m_filesConn = connect(m_host.files, &FileStore::changed, this, &CustomTile::pushFiles);
    }
    syncFrameLogAcquire();
    if (m_pageLoaded && isVisible()) {
        pushTimeWindowIfDirty(true);
        pushFiles();
        if (m_host.connectionState)
            onConnectionStateChanged(m_host.connectionState());
    }
}

QSize CustomTile::defaultGridSize() const
{
    return m_hasExtension ? m_ext.defaultSize : QSize(60, 36);
}

QSize CustomTile::minimumGridSize() const
{
    return m_hasExtension ? m_ext.minSize : QSize(24, 16);
}

bool CustomTile::hasPermission(const QString &perm) const
{
    return m_hasExtension && m_ext.permissions.contains(perm);
}

void CustomTile::syncFrameLogAcquire()
{
    const bool want = m_hasExtension && hasPermission(QStringLiteral("frames:read")) && isVisible() && m_host.frameLog;
    if (want && !m_frameLogAcquired) {
        m_host.frameLog->acquire();
        m_frameLogAcquired = true;
        m_lastFrameSeq = m_host.frameLog->lastSequence();
    } else if (!want && m_frameLogAcquired) {
        if (m_host.frameLog)
            m_host.frameLog->release();
        m_frameLogAcquired = false;
    }
}

void CustomTile::setRuntimeError(const QString &message)
{
    if (!m_errorBar || !m_errorLabel)
        return;
    m_errorLabel->setText(tr("JS 运行时错误：%1").arg(message));
    m_errorBar->setVisible(true);
}

void CustomTile::reloadContent()
{
    m_pageLoaded = false;
    if (m_errorBar)
        m_errorBar->setVisible(false);
    m_pendingTerminalLines = QJsonArray();

    if (m_extensions)
        m_extensionId = m_extensions->resolveId(m_extensionId);  // 旧控件被内置扩展取代：改用扩展的，保存布局时也存新 ID
    const auto found = m_extensions ? m_extensions->find(m_extensionId) : std::nullopt;
    if (!found) {
        m_hasExtension = false;
        syncFrameLogAcquire();
        m_missingLabel->setText(tr("未找到自定义控件「%1」\n可能已被删除或尚未导入。").arg(m_extensionId));
        m_stack->setCurrentWidget(m_missingLabel);
        return;
    }

    m_hasExtension = true;
    m_ext = *found;
    if (!m_ext.isApiCompatible()) {
        syncFrameLogAcquire();
        if (m_timer)
            m_timer->stop();
        m_missingLabel->setText(tr("控件「%1」需要 SDK v%2，当前软件支持到 SDK v%3，请升级 VelixHost。")
                                    .arg(m_ext.name)
                                    .arg(m_ext.minApiVersion)
                                    .arg(TileExtension::kSdkApiVersion));
        m_stack->setCurrentWidget(m_missingLabel);
        emit minimumGridSizeChanged();
        return;
    }

    if (m_settings.isEmpty() && !m_ext.defaultSettings.isEmpty())
        m_settings = m_ext.defaultSettings;

    m_stack->setCurrentIndex(0);
    m_web->setNetworkAllowed(hasPermission(QStringLiteral("network")));
    syncFrameLogAcquire();
    if (isVisible() && m_timer && !m_timer->isActive())
        m_timer->start();

    const QJsonObject colors = snapshotThemeColors();
    const bool allowCh = hasPermission(QStringLiteral("channels:read"));
    const QJsonArray channels = allowCh ? snapshotChannels(m_store) : QJsonArray();
    const QJsonObject stats = allowCh ? snapshotChannelStats(m_store) : snapshotChannelStats(nullptr);
    const QJsonObject conn = m_host.connectionState ? m_host.connectionState() : QJsonObject();
    const QJsonObject tw = snapshotTimeWindow(m_host.timeWindow);
    const QJsonArray files = hasPermission(QStringLiteral("files:read")) ? snapshotFiles(m_host.files, m_ext.id) : QJsonArray();
    const QString bootstrap = buildBootstrapScript(m_ext, colors, Theme::isDark(), m_settings, channels, conn, tw, stats, files);

    if (!m_ext.dirPath.isEmpty()) {
        m_web->setLocalAssetRoot(m_ext.dirPath, m_ext.id);
        m_web->setEntryHtmlOverride(QString(), QString());
        m_web->loadLocalEntry(m_ext.entry, bootstrap);
    } else {
        m_web->setHtml(m_ext.html, QUrl(), bootstrap);
    }
    emit minimumGridSizeChanged();
    emit ExtensionPages::hub()->pageOpened(m_extensionId);  // 扩展提供的控件：启动扩展
}

void CustomTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    if (m_hasExtension && m_ext.isApiCompatible()) {
        if (m_timer && !m_timer->isActive())
            m_timer->start();
        syncFrameLogAcquire();
        if (m_pageLoaded) {
            pushChannelsIfChanged(true);
            pushTimeWindowIfDirty(true);
            if (m_host.connectionState)
                onConnectionStateChanged(m_host.connectionState());
        }
    }
}

void CustomTile::hideEvent(QHideEvent *event)
{
    Tile::hideEvent(event);
    // 控件关闭(留着供撤销)或切到别的页面时只是隐藏，网页还活着：暂停里面的音视频，不然会在后台继续播放。
    // 窗口最小化这类系统隐藏不暂停
    if (m_web && !event->spontaneous())
        m_web->evaluateJavaScript(QStringLiteral(
            "document.querySelectorAll('video,audio').forEach(function(m){try{m.pause();}catch(e){}});"));
    if (m_timer && m_timer->isActive())
        m_timer->stop();
    if (m_frameLogAcquired && m_host.frameLog) {
        m_host.frameLog->release();
        m_frameLogAcquired = false;
    }
    m_pendingTerminalLines = QJsonArray();
    syncHoverChrome(true);
}

void CustomTile::enterEvent(QEnterEvent *event)
{
    Tile::enterEvent(event);
    syncHoverChrome();
}

void CustomTile::leaveEvent(QEvent *event)
{
    Tile::leaveEvent(event);
    syncHoverChrome();
}

// 名称、✕、缩放把手是叠在网页上的原生视图：淡入淡出时设系统视图的透明度
bool CustomTile::setNativeChromeOpacity(QWidget *widget, double opacity)
{
    return WebViewHost::setNativeViewOpacity(widget, opacity);
}

void CustomTile::syncHoverChrome(bool immediateCollapse)
{
    if (!m_wrapLayout)
        return;

    if (immediateCollapse) {
        m_leavePending = false;
        m_chromeExpanded = false;
        setChromeVisible(false);
        return;
    }

    const bool popupOpen = (QApplication::activePopupWidget() != nullptr) || (QApplication::activeModalWidget() != nullptr);
    // 鼠标下面是本窗口(不看是不是活动窗口：刚从控件库这类对话框回来时主窗口还没激活，标题和关闭按钮会出不来)
    const QPoint cursor = QCursor::pos();
    const bool inside = isVisible() && QApplication::topLevelAt(cursor) == window() && rect().contains(mapFromGlobal(cursor));
    if (inside || (m_chromeExpanded && popupOpen)) {
        m_leavePending = false;
        m_chromeExpanded = true;
        setChromeVisible(true);
        return;
    }

    if (!m_leavePending) {
        m_leavePending = true;
        m_leaveTimer.restart();
        return;
    }
    if (m_leaveTimer.elapsed() >= 180) {
        m_leavePending = false;
        m_chromeExpanded = false;
        setChromeVisible(false);
    }
}

void CustomTile::pushFiles()
{
    if (!m_pageLoaded || !hasPermission(QStringLiteral("files:read")))
        return;
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("files"), snapshotFiles(m_host.files, m_ext.id)));
}

void CustomTile::pushTick()
{
    syncHoverChrome();
    if (!m_pageLoaded || !isVisible())
        return;
    pushChannelsIfChanged(false);
    pushTimeWindowIfDirty(false);
    pushFramesSinceLast();
    flushTerminalLines();
}

void CustomTile::pushChannelsIfChanged(bool force)
{
    if (!m_pageLoaded || !m_store || !isVisible() || !hasPermission(QStringLiteral("channels:read")))
        return;
    const int n = m_store->count();
    bool changed = force || (n != m_lastChannelCount);
    if (!changed) {
        for (int i = 0; i < n; ++i) {
            const double v = double(m_store->latestValue(i));
            const double prev = m_lastValues.at(i);
            if ((std::isnan(v) != std::isnan(prev)) || (std::isfinite(v) && v != prev)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed)
        return;

    m_lastChannelCount = n;
    m_lastValues.resize(n);
    for (int i = 0; i < n; ++i)
        m_lastValues[i] = double(m_store->latestValue(i));

    const QJsonObject payload{
        {QStringLiteral("channels"), snapshotChannels(m_store)},
        {QStringLiteral("stats"), snapshotChannelStats(m_store)},
    };
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("channels"), payload));
}

void CustomTile::pushTopologyChanged()
{
    if (!m_pageLoaded || !m_store || !isVisible() || !hasPermission(QStringLiteral("channels:read")))
        return;
    const QJsonObject payload{
        {QStringLiteral("channels"), snapshotChannels(m_store)},
        {QStringLiteral("stats"), snapshotChannelStats(m_store)},
    };
    m_lastChannelCount = m_store->count();
    m_lastValues.resize(m_lastChannelCount);
    for (int i = 0; i < m_lastChannelCount; ++i)
        m_lastValues[i] = double(m_store->latestValue(i));
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("channels.topology"), payload));
}

void CustomTile::pushTimeWindowIfDirty(bool force)
{
    if (!m_pageLoaded || !m_host.timeWindow || !isVisible())
        return;
    if (!force && !m_timeWindowDirty)
        return;
    m_timeWindowDirty = false;
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("timeWindow"), snapshotTimeWindow(m_host.timeWindow)));
}

void CustomTile::pushFramesSinceLast()
{
    if (!m_pageLoaded || !m_host.frameLog || !isVisible() || !hasPermission(QStringLiteral("frames:read")))
        return;
    qint64 nextSeq = m_lastFrameSeq;
    const QJsonArray arr = snapshotFrames(m_host.frameLog, m_lastFrameSeq, 60, &nextSeq);
    m_lastFrameSeq = nextSeq;
    if (!arr.isEmpty())
        m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("frames"), arr));
}

void CustomTile::flushTerminalLines()
{
    if (!m_pageLoaded || !isVisible() || m_pendingTerminalLines.isEmpty() || !hasPermission(QStringLiteral("terminal:read")))
        return;
    const QJsonArray batch = m_pendingTerminalLines;
    m_pendingTerminalLines = QJsonArray();
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("terminal"), batch));
}

void CustomTile::onConnectionStateChanged(const QJsonObject &state)
{
    if (!m_pageLoaded || !isVisible())
        return;
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("connection"), state));
}

void CustomTile::onTerminalLineAdded(const QJsonObject &entry)
{
    if (!m_hasExtension || !isVisible() || !hasPermission(QStringLiteral("terminal:read")))
        return;
    m_pendingTerminalLines.append(entry);
    while (m_pendingTerminalLines.size() > 100)
        m_pendingTerminalLines.removeFirst();
}

void CustomTile::pushTheme()
{
    if (!m_pageLoaded || !m_hasExtension)
        return;
    const QJsonObject colors = snapshotThemeColors();
    const bool dark = Theme::isDark();
    m_web->evaluateJavaScript(buildCssVarsScript(colors, dark));
    const QJsonObject payload{
        {QStringLiteral("dark"), dark},
        {QStringLiteral("colors"), hasPermission(QStringLiteral("theme:read")) ? colors : QJsonObject()},
    };
    m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("theme"), payload));
}

void CustomTile::onBridgeMessage(const QJsonObject &message)
{
    const QString type = message.value(QStringLiteral("type")).toString();
    const QString reqId = message.value(QStringLiteral("reqId")).toString();

    if (type == QLatin1String("channels.history")) {
        if (!hasPermission(QStringLiteral("channels:read"))) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(), QStringLiteral("missing channels:read")));
            return;
        }
        int idx = -1;
        QString chName;
        QString chUnit;
        const QJsonArray vals = snapshotChannelHistory(
            m_store,
            message.value(QStringLiteral("channel")),
            message.value(QStringLiteral("maxPoints")).toInt(200),
            &idx,
            &chName,
            &chUnit);
        if (!reqId.isEmpty()) {
            const QJsonObject res{
                {QStringLiteral("index"), idx},
                {QStringLiteral("name"), chName},
                {QStringLiteral("unit"), chUnit},
                {QStringLiteral("values"), vals},
            };
            m_web->evaluateJavaScript(buildResolveScript(reqId, res));
        }
    } else if (type == QLatin1String("channels.range")) {
        if (!hasPermission(QStringLiteral("channels:read"))) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(), QStringLiteral("missing channels:read")));
            return;
        }
        const QJsonObject res = TileExtension::queryChannelRange(
            m_store,
            message.value(QStringLiteral("channel")),
            message.value(QStringLiteral("fromFrame")).toInteger(-1),
            message.value(QStringLiteral("count")).toInteger(5000),
            message.value(QStringLiteral("targetPoints")).toInt(1000));
        if (!reqId.isEmpty())
            m_web->evaluateJavaScript(buildResolveScript(reqId, res));
    } else if (type == QLatin1String("terminal.recent")) {
        if (!hasPermission(QStringLiteral("terminal:read"))) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(), QStringLiteral("missing terminal:read")));
            return;
        }
        const int limit = qBound(1, message.value(QStringLiteral("limit")).toInt(50), 300);
        const QJsonArray arr = m_host.recentTerminalLines ? m_host.recentTerminalLines(limit) : QJsonArray();
        if (!reqId.isEmpty())
            m_web->evaluateJavaScript(buildResolveScript(reqId, arr));
    } else if (type == QLatin1String("frames.recent")) {
        if (!hasPermission(QStringLiteral("frames:read"))) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(), QStringLiteral("missing frames:read")));
            return;
        }
        const int limit = qBound(1, message.value(QStringLiteral("limit")).toInt(50), 500);
        const QJsonArray arr = snapshotFrames(m_host.frameLog, 0, limit);
        if (!reqId.isEmpty())
            m_web->evaluateJavaScript(buildResolveScript(reqId, arr));
    } else if (type.startsWith(QLatin1String("timeWindow."))) {
        if (hasPermission(QStringLiteral("timewindow:control")))
            applyTimeWindowCommand(type, message, m_host.timeWindow);
    } else if (type == QLatin1String("debug.log")) {
        const QString level = message.value(QStringLiteral("level")).toString(QStringLiteral("log"));
        const QString msg = message.value(QStringLiteral("message")).toString();
        emit runtimeLogReceived(level, msg);
        if (level == QLatin1String("error") && !msg.isEmpty())
            setRuntimeError(msg);
    } else if (type == QLatin1String("device.send")) {
        if (!hasPermission(QStringLiteral("device:send")))
            return;
        const QString data = message.value(QStringLiteral("data")).toString();
        const bool isHex = message.value(QStringLiteral("hex")).toBool(false);
        const QByteArray bytes = isHex ? QByteArray::fromHex(data.toLatin1()) : data.toUtf8();
        if (!bytes.isEmpty())
            emit commandRequested(bytes);
    } else if (type == QLatin1String("automation.getVar")) {
        if (!hasPermission(QStringLiteral("automation")) || !m_automation) {
            if (!reqId.isEmpty())
                m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(), QStringLiteral("automation unavailable")));
            return;
        }
        const QString varName = message.value(QStringLiteral("name")).toString();
        if (!reqId.isEmpty())
            m_web->evaluateJavaScript(buildResolveScript(reqId, m_automation->variables().value(varName)));
    } else if (type == QLatin1String("automation.setVar")) {
        if (!hasPermission(QStringLiteral("automation")) || !m_automation)
            return;
        const QString varName = message.value(QStringLiteral("name")).toString();
        const QString val = message.value(QStringLiteral("value")).toString();
        if (m_automation->isKept(varName))
            m_automation->setSharedValue(varName, val);
        else
            m_automation->setVariableValues({{varName, val}});
    } else if (type == QLatin1String("automation.runFlow")) {
        if (!hasPermission(QStringLiteral("automation")))
            return;
        const QString flowId = message.value(QStringLiteral("flowId")).toString().trimmed();
        if (!flowId.isEmpty())
            emit flowRequested(flowId);
    } else if (type == QLatin1String("storage.set")) {
        if (!hasPermission(QStringLiteral("storage")))
            return;
        const QString key = message.value(QStringLiteral("key")).toString();
        if (!key.isEmpty())
            m_settings.insert(key, message.value(QStringLiteral("value")));
    } else if (type == QLatin1String("storage.setAll")) {
        if (!hasPermission(QStringLiteral("storage")))
            return;
        m_settings = message.value(QStringLiteral("settings")).toObject();
    } else if (type == QLatin1String("extension.postMessage")) {
        emit ExtensionPages::hub()->messageFromPage(m_extensionId, message.value(QStringLiteral("data")));
    } else if (type == QLatin1String("tile.setTitle")) {
        const QString nextTitle = message.value(QStringLiteral("title")).toString().trimmed();
        if (!nextTitle.isEmpty())
            setTitle(nextTitle);
    } else if (type == QLatin1String("tile.fitAspectRatio")) {
        const double w = message.value(QStringLiteral("width")).toDouble();
        const double h = message.value(QStringLiteral("height")).toDouble();
        if (w > 0 && h > 0)
            emit aspectRatioRequested(w / h);
    } else if (type == QLatin1String("tile.setAspectLock")) {
        const double w = message.value(QStringLiteral("width")).toDouble();
        const double h = message.value(QStringLiteral("height")).toDouble();
        setAspectLock(w > 0 && h > 0 ? w / h : 0.0);
    } else if (type == QLatin1String("files.pick")) {
        const QString title = message.value(QStringLiteral("title")).toString().trimmed();
        const QString filter = message.value(QStringLiteral("filter")).toString().trimmed();
        QPointer<CustomTile> guard(this);
        QTimer::singleShot(0, this, [guard, reqId, title, filter] {
            if (!guard)
                return;
            const QString path = QFileDialog::getOpenFileName(
                guard->window(),
                title.isEmpty() ? tr("选择文件") : title,
                QString(),
                filter.isEmpty() ? tr("所有文件 (*)") : filter);
            if (!guard)
                return;
            if (path.isEmpty()) {
                if (!reqId.isEmpty() && guard->m_web)
                    guard->m_web->evaluateJavaScript(buildResolveScript(reqId, QJsonValue(QJsonValue::Null)));
                return;
            }
            const QFileInfo info(path);
            const QString url = LocalMediaServer::instance()->urlForPath(path);
            const QJsonObject out{
                {QStringLiteral("name"), info.fileName()},
                {QStringLiteral("fileName"), info.fileName()},
                {QStringLiteral("size"), double(info.size())},
                {QStringLiteral("url"), url},
            };
            if (!reqId.isEmpty() && guard->m_web)
                guard->m_web->evaluateJavaScript(buildResolveScript(reqId, out));
        });
    }
}

QJsonObject CustomTile::saveSettings() const
{
    return m_settings;
}

void CustomTile::loadSettings(const QJsonObject &settings)
{
    m_settings = settings;
    if (m_pageLoaded && hasPermission(QStringLiteral("storage")))
        m_web->evaluateJavaScript(buildDispatchScript(QStringLiteral("settings"), m_settings));
}

void CustomTile::fillContextMenu(QMenu *menu)
{
    const bool providedByExtension = m_extensions && m_extensions->isProvided(m_extensionId);
    if (providedByExtension) {
        menu->addAction(tr("重新加载"), this, &CustomTile::reloadContent);
        if (m_hasExtension && !m_ext.dirPath.isEmpty() && !m_ext.dirPath.startsWith(QLatin1String(":/"))) {
            menu->addAction(tr("打开扩展目录"), this, [this] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(m_ext.dirPath));
            });
        }
        menu->addSeparator();
        return;
    }

    menu->addAction(tr("编辑控件代码…"), this, [this] {
        emit editExtensionRequested(m_extensionId);
    });
    menu->addAction(tr("重新加载"), this, &CustomTile::reloadContent);
    if (m_extensions && m_hasExtension && m_ext.isDevLinked()) {
        menu->addAction(tr("打开外部开发目录"), this, [this] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(m_ext.sourceDir));
        });
        menu->addAction(tr("转为软件托管（脱离外部目录）"), this, [this] {
            QString error;
            if (!m_extensions->adoptDevFolder(m_extensionId, &error)) {
                QMessageBox::warning(this, tr("转换失败"), error);
                return;
            }
            QMessageBox::information(this, tr("已转为软件托管"),
                                     tr("控件「%1」已完整复制进软件内部目录托管，后续不再受外部目录修改或删除影响。")
                                         .arg(m_ext.name));
        });
    }
    if (m_extensions && m_hasExtension) {
        menu->addAction(tr("导出为 .velixtile…"), this, [this] {
            const QString suggested = m_extensionId + QStringLiteral(".velixtile");
            const QString path = QFileDialog::getSaveFileName(
                this, tr("导出自定义控件"), suggested, tr("Velix 自定义控件 (*.velixtile)"));
            if (path.isEmpty())
                return;
            QString error;
            if (!m_extensions->exportPackage(m_extensionId, path, &error)) {
                QMessageBox::warning(this, tr("导出失败"), error);
                return;
            }
            QMessageBox::information(this, tr("导出成功"), tr("已导出控件到：\n%1").arg(QDir::toNativeSeparators(path)));
        });
    }
    menu->addSeparator();
}
