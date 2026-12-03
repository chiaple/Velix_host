#include "comm/scriptprotocol.h"

#include <QCoreApplication>
#include <QJSEngine>

#include <cmath>
#include <limits>

#include "comm/customprotocol.h"
#include "data/scriptwatchdog.h"

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("ScriptProtocol", text);
}

// 给用户脚本用的小函数。b 是 Uint8Array，i 是下标
const char *const kPrelude = R"JS(
function u8(b, i) { return b[i]; }
function i8(b, i) { var v = b[i]; return v > 127 ? v - 256 : v; }
function u16le(b, i) { return b[i] | (b[i + 1] << 8); }
function u16be(b, i) { return (b[i] << 8) | b[i + 1]; }
function i16le(b, i) { var v = u16le(b, i); return v > 32767 ? v - 65536 : v; }
function i16be(b, i) { var v = u16be(b, i); return v > 32767 ? v - 65536 : v; }
function u32le(b, i) { return (b[i] | (b[i + 1] << 8) | (b[i + 2] << 16)) + b[i + 3] * 16777216; }
function u32be(b, i) { return b[i] * 16777216 + ((b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3]); }
function i32le(b, i) { return b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24); }
function i32be(b, i) { return (b[i] << 24) | (b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3]; }
function __view(b, i, n) { return new DataView(b.buffer, b.byteOffset + i, n); }
function f32le(b, i) { return __view(b, i, 4).getFloat32(0, true); }
function f32be(b, i) { return __view(b, i, 4).getFloat32(0, false); }
function f64le(b, i) { return __view(b, i, 8).getFloat64(0, true); }
function f64be(b, i) { return __view(b, i, 8).getFloat64(0, false); }
function sum8(b, from, to) { var s = 0; for (var i = from; i < to; i++) s = (s + b[i]) & 255; return s; }
function xor8(b, from, to) { var s = 0; for (var i = from; i < to; i++) s ^= b[i]; return s; }
function crc8(b, from, to) {
    var c = 0;
    for (var i = from; i < to; i++) { c ^= b[i]; for (var k = 0; k < 8; k++) c = (c & 0x80) ? ((c << 1) ^ 0x07) & 255 : (c << 1) & 255; }
    return c;
}
function crc16modbus(b, from, to) {
    var c = 0xFFFF;
    for (var i = from; i < to; i++) { c ^= b[i]; for (var k = 0; k < 8; k++) c = (c & 1) ? (c >>> 1) ^ 0xA001 : c >>> 1; }
    return c;
}
function crc16ccitt(b, from, to) {
    var c = 0xFFFF;
    for (var i = from; i < to; i++) { c ^= b[i] << 8; for (var k = 0; k < 8; k++) c = (c & 0x8000) ? ((c << 1) ^ 0x1021) & 0xFFFF : (c << 1) & 0xFFFF; }
    return c;
}
function find(b, pattern, from) {
    from = from || 0;
    outer: for (var i = from; i + pattern.length <= b.length; i++) {
        for (var k = 0; k < pattern.length; k++) if (b[i + k] !== pattern[k]) continue outer;
        return i;
    }
    return -1;
}
function ascii(b, from, to) { var s = ""; for (var i = from; i < to; i++) s += String.fromCharCode(b[i]); return s; }
)JS";

// 包一层：抓住异常，把返回值整理成 {kind, length, values, text}，在 JS 里转好，C++ 这边只读简单的字段
const char *const kWrapper = R"JS(
(function(parse, names) {
    return function(buffer) {
        try {
            var r = parse(new Uint8Array(buffer));
            if (r === undefined || r === null) return {kind: "more"};
            if (typeof r !== "object") return {kind: "notObject"};
            if (r.skip !== undefined) return {kind: "skip", length: +r.skip};
            if (r.length === undefined) return {kind: "noLength"};
            if (r.text !== undefined) return {kind: "text", length: +r.length, text: "" + r.text};
            var st = r["static"];
            if (st !== undefined && r.values === undefined) {
                var keys = [], vals = [];
                for (var k in st) { keys.push("" + k); vals.push(+st[k]); }
                return {kind: "static", length: +r.length, keys: keys, values: vals};
            }
            if (r.values === undefined) return {kind: "consume", length: +r.length};
            var values = [];
            if (Array.isArray(r.values) || ArrayBuffer.isView(r.values)) {
                for (var i = 0; i < r.values.length; i++) values.push(+r.values[i]);
            } else {
                for (var j = 0; j < names.length; j++) {
                    var v = r.values[names[j]];
                    values.push(v === undefined ? NaN : +v);
                }
            }
            return {kind: "frame", length: +r.length, values: values};
        } catch (e) {
            try { return {kind: "error", message: "" + e, line: +(e && e.lineNumber) || 0}; }
            catch (_) { return {kind: "error", message: "?", line: 0}; }
        }
    };
})
)JS";

} // namespace

ScriptProtocolParser::ScriptProtocolParser(const CustomProtocolDefinition &definition)
    : m_name(definition.name)
    , m_channels(definition.scriptChannels)
    , m_engine(std::make_unique<QJSEngine>())
    , m_watchdog(std::make_unique<ScriptWatchdog>())
{
    QString message;
    m_watchdog->execute(m_engine.get(), [&] {
        m_engine->evaluate(QString::fromUtf8(kPrelude), QStringLiteral("prelude.js"));
        QStringList stack;
        const QJSValue result = m_engine->evaluate(definition.script, QStringLiteral("protocol.js"), 1, &stack);
        if (result.isError() || m_engine->hasError() || !stack.isEmpty()) {
            message = scriptErrorText(m_engine->hasError() ? m_engine->catchError() : result);
            return;
        }
        const QJSValue parse = m_engine->globalObject().property(QStringLiteral("parse"));
        if (!parse.isCallable()) {
            message = tr("代码里要定义 function parse(bytes)");
            return;
        }
        QJSValue names = m_engine->newArray(uint(m_channels.size()));
        for (int i = 0; i < m_channels.size(); ++i)
            names.setProperty(quint32(i), m_channels.at(i).name);
        m_parse = m_engine->evaluate(QString::fromUtf8(kWrapper)).call({parse, names});
    }, message);
    m_ready = message.isEmpty() && m_parse.isCallable();
    m_lastError = message;
}

ScriptProtocolParser::~ScriptProtocolParser() = default;

bool ScriptProtocolParser::check(const QString &code, QString *error)
{
    CustomProtocolDefinition definition;
    definition.script = code;
    ScriptProtocolParser parser(definition);
    if (error)
        *error = parser.m_lastError;
    return parser.m_ready;
}

ScriptProtocolParser::Result ScriptProtocolParser::parse(QByteArrayView data) const
{
    Result result;
    if (!m_ready) {
        result.kind = Result::Error;
        result.error = m_lastError;
        return result;
    }
    const QByteArray input = data.first(qMin(data.size(), kMaxBytes)).toByteArray();
    if (m_hasCache && input == m_cachedInput)
        return m_cachedResult;

    QString message;
    QJSValue value;
    const bool ok = m_watchdog->execute(m_engine.get(), [&] {
        value = m_parse.call({m_engine->toScriptValue(input)});
    }, message);
    if (!ok || !message.isEmpty()) {
        result.kind = Result::Error;
        result.error = message;
    } else {
        const QString kind = value.property(QStringLiteral("kind")).toString();
        const double length = value.property(QStringLiteral("length")).toNumber();
        const bool lengthOk = std::isfinite(length) && length >= 1 && length <= double(input.size());
        if (kind == QLatin1String("more")) {
            result.kind = Result::NeedMore;
        } else if (kind == QLatin1String("notObject")) {
            result.kind = Result::Error;
            result.error = tr("parse 须返回一个对象，例如 {length: 8, values: [...]}");
        } else if (kind == QLatin1String("noLength")) {
            result.kind = Result::Error;
            result.error = tr("返回的对象中须包含 length(该帧的字节数)或 skip");
        } else if (kind == QLatin1String("error")) {
            result.kind = Result::Error;
            const int line = value.property(QStringLiteral("line")).toInt();
            const QString text = value.property(QStringLiteral("message")).toString();
            result.error = line > 0 ? tr("第 %1 行：%2").arg(line).arg(text) : text;
        } else if (!lengthOk) {
            result.kind = Result::Error;
            result.error = tr("返回的长度 %1 不对：要在 1 到现有的 %2 字节之间").arg(length).arg(input.size());
        } else {
            result.length = qsizetype(length);
            if (kind == QLatin1String("skip")) {
                result.kind = Result::Skip;
            } else if (kind == QLatin1String("text")) {
                result.kind = Result::Text;
                result.text = value.property(QStringLiteral("text")).toString();
            } else if (kind == QLatin1String("consume")) {
                result.kind = Result::Consume;
            } else if (kind == QLatin1String("static")) {
                // 静态通道：{length, static: {模式: 2, "目标转速[rpm]": 1500}}，名字可以带 [单位]
                result.kind = Result::Static;
                const QJSValue keys = value.property(QStringLiteral("keys"));
                const QJSValue values = value.property(QStringLiteral("values"));
                const int count = keys.property(QStringLiteral("length")).toInt();
                for (int i = 0; i < count; ++i) {
                    QString key = keys.property(quint32(i)).toString().trimmed();
                    ChannelMeta meta;
                    const qsizetype open = key.indexOf(QLatin1Char('['));
                    if (open > 0 && key.endsWith(QLatin1Char(']'))) {
                        meta.unit = key.mid(open + 1, key.size() - open - 2).trimmed();
                        key = key.left(open).trimmed();
                    }
                    meta.name = key;
                    const double number = values.property(quint32(i)).toNumber();
                    if (meta.name.isEmpty() || !std::isfinite(number))
                        continue;
                    result.staticNames.append(meta);
                    result.values.append(float(number));
                }
            } else {
                result.kind = Result::Frame;
                const QJSValue values = value.property(QStringLiteral("values"));
                const int count = values.property(QStringLiteral("length")).toInt();
                for (int i = 0; i < count; ++i)
                    result.values.append(float(values.property(quint32(i)).toNumber()));
                // 按通道数对齐：少了补空值，多了不要
                while (result.values.size() < m_channels.size())
                    result.values.append(std::numeric_limits<float>::quiet_NaN());
                if (!m_channels.isEmpty() && result.values.size() > m_channels.size())
                    result.values.resize(m_channels.size());
            }
        }
    }
    if (result.kind == Result::Error)
        m_lastError = result.error;
    m_cachedInput = input;
    m_cachedResult = result;
    m_hasCache = true;
    return result;
}

Match ScriptProtocolParser::probe(QByteArrayView data) const
{
    const Result result = parse(data);
    switch (result.kind) {
    case Result::NeedMore:
        return {data.size() >= kMaxBytes ? Match::NoMatch : Match::NeedMore, 0};
    case Result::Error:
        return {Match::NoMatch, 0};
    default:
        return {Match::Strong, result.length};
    }
}

Message ScriptProtocolParser::take(QByteArrayView data, qsizetype length)
{
    const Result result = parse(data);
    Message message;
    switch (result.kind) {
    case Result::Frame:
        message.kind = Message::Kind::Frame;
        message.values = result.values;
        break;
    case Result::Text:
        message.kind = Message::Kind::Text;
        message.text = result.text;
        break;
    case Result::Static:
        message.kind = result.staticNames.isEmpty() ? Message::Kind::Consumed : Message::Kind::StaticValues;
        message.channels = result.staticNames;
        message.values = result.values;
        break;
    case Result::Consume:  // 有用但不出数
        message.kind = Message::Kind::Consumed;
        break;
    default:  // skip：认不出，吃掉这些字节
        message.kind = Message::Kind::Discarded;
        break;
    }
    Q_UNUSED(length);
    m_hasCache = false;  // 用掉了：下一段数据从头算
    return message;
}
