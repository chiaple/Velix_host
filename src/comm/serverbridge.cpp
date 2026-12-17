#include "comm/serverbridge.h"

#include <QJsonDocument>
#include <QSettings>

#include <cmath>

#include "comm/mqttsource.h"
#include "comm/tcpclientsource.h"
#ifdef VELIX_HAS_WEBSOCKETS
#include "comm/websocketsource.h"
#endif
#include "data/channelstore.h"

namespace {
const char *const kKinds[] = {"mqtt", "websocket", "tcp"};
const char *const kUploads[] = {"off", "raw", "values"};

template <typename T>
T pick(const QJsonValue &value, const char *const (&names)[3], T fallback)
{
    for (int i = 0; i < 3; ++i) {
        if (value.toString() == QLatin1String(names[i]))
            return T(i);
    }
    return fallback;
}
} // namespace

QJsonObject ServerBridge::Config::toJson() const
{
    return {{"enabled", enabled},
            {"kind", QLatin1String(kKinds[int(kind)])},
            {"host", host},
            {"port", int(port)},
            {"url", url},
            {"username", username},
            {"password", password},
            {"clientId", clientId},
            {"uploadTopic", uploadTopic},
            {"commandTopic", commandTopic},
            {"upload", QLatin1String(kUploads[int(upload)])},
            {"intervalMs", intervalMs},
            {"allowCommands", allowCommands}};
}

ServerBridge::Config ServerBridge::Config::fromJson(const QJsonObject &json)
{
    Config c;
    c.enabled = json.value("enabled").toBool(false);
    c.kind = pick(json.value("kind"), kKinds, Kind::Mqtt);
    c.host = json.value("host").toString().trimmed();
    c.port = quint16(qBound(1, json.value("port").toInt(1883), 65535));
    c.url = json.value("url").toString().trimmed();
    c.username = json.value("username").toString();
    c.password = json.value("password").toString();
    c.clientId = json.value("clientId").toString();
    c.uploadTopic = json.value("uploadTopic").toString(c.uploadTopic);
    c.commandTopic = json.value("commandTopic").toString(c.commandTopic);
    c.upload = pick(json.value("upload"), kUploads, Upload::Raw);
    c.intervalMs = qBound(20, json.value("intervalMs").toInt(200), 60000);
    c.allowCommands = json.value("allowCommands").toBool(false);
    return c;
}

ServerBridge::Config ServerBridge::Config::load()
{
    return fromJson(QJsonDocument::fromJson(QSettings().value(QStringLiteral("server/bridge")).toByteArray()).object());
}

void ServerBridge::Config::save() const
{
    QSettings().setValue(QStringLiteral("server/bridge"), QJsonDocument(toJson()).toJson(QJsonDocument::Compact));
}

ServerBridge::ServerBridge(ChannelStore *store, QObject *parent)
    : QObject(parent), m_store(store)
{
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &ServerBridge::connectLink);
    connect(&m_flush, &QTimer::timeout, this, &ServerBridge::flush);
}

ServerBridge::~ServerBridge()
{
    dropLink();
}

QString ServerBridge::stateText() const
{
    const QString where = m_config.kind == Config::Kind::WebSocket ? m_config.url
                                                                   : QStringLiteral("%1:%2").arg(m_config.host).arg(m_config.port);
    switch (m_state) {
    case State::Off:
        return tr("没开");
    case State::Connecting:
        return tr("正在连接 %1…").arg(where);
    case State::Connected:
        return tr("已连接 %1").arg(where);
    case State::Waiting:
        return m_detail.isEmpty() ? tr("%1 秒后重连").arg(kRetryMs / 1000)
                                  : tr("%1 秒后重连(%2)").arg(kRetryMs / 1000).arg(m_detail);
    }
    return {};
}

void ServerBridge::setState(State state, const QString &detail)
{
    if (state == m_state && detail == m_detail)
        return;
    m_state = state;
    m_detail = detail;
    emit stateChanged();
}

void ServerBridge::setConfig(const Config &config)
{
    const bool reconnect = !(config == m_config);
    m_config = config;
    m_config.intervalMs = qBound(20, m_config.intervalMs, 60000);
    if (!reconnect)
        return;
    dropLink();
    m_pending.clear();
    m_lastFrame = -1;
    m_retry.stop();
    m_flush.stop();
    if (!m_config.enabled) {
        setState(State::Off);
        return;
    }
    connectLink();
}

void ServerBridge::dropLink()
{
    if (!m_link)
        return;
    DataSource *link = m_link.release();
    link->disconnect(this);
    link->close();
    link->deleteLater();
}

void ServerBridge::connectLink()
{
    dropLink();
    if (!m_config.enabled)
        return;
    const bool remote = m_config.kind == Config::Kind::WebSocket ? !m_config.url.isEmpty() : !m_config.host.isEmpty();
    if (!remote) {
        setState(State::Waiting, tr("没填服务器地址"));
        return;  // 不重试：填好地址保存后重新连
    }
    DataSource *link = nullptr;
    switch (m_config.kind) {
    case Config::Kind::Mqtt: {
        auto *mqtt = new MqttSource(this);
        MqttSource::Options options;
        options.host = m_config.host;
        options.port = m_config.port;
        options.connect.clientId = m_config.clientId.isEmpty() ? QStringLiteral("velix-bridge") : m_config.clientId;
        options.connect.username = m_config.username;
        options.connect.password = m_config.password;
        options.publishTopic = m_config.uploadTopic;
        options.subscribeTopic = m_config.allowCommands ? m_config.commandTopic : QString();
        options.appendNewline = false;  // 下发的命令原样转给设备
        m_link.reset(mqtt);
        link = mqtt;
        connect(link, &DataSource::opened, this, [this] { setState(State::Connected); });
        connect(link, &DataSource::bytesReceived, this, [this](const QByteArray &data) {
            handleIncoming(data);
        });
        connect(link, &DataSource::closed, this, [this] {
            if (m_config.enabled) {
                setState(State::Waiting, m_detail);
                m_retry.start(kRetryMs);
            }
        });
        connect(link, &DataSource::errorOccurred, this, [this](const QString &message) { m_detail = message; });
        setState(State::Connecting);
        mqtt->open(options);
        break;
    }
    case Config::Kind::WebSocket:
#ifdef VELIX_HAS_WEBSOCKETS
    {
        auto *socket = new WebSocketSource(this);
        m_link.reset(socket);
        link = socket;
        connect(link, &DataSource::opened, this, [this] { setState(State::Connected); });
        connect(link, &DataSource::bytesReceived, this, [this](const QByteArray &data) {
            handleIncoming(data);
        });
        connect(link, &DataSource::closed, this, [this] {
            if (m_config.enabled) {
                setState(State::Waiting, m_detail);
                m_retry.start(kRetryMs);
            }
        });
        connect(link, &DataSource::errorOccurred, this, [this](const QString &message) { m_detail = message; });
        setState(State::Connecting);
        // 最新值是 JSON 文字，按文本消息发；原样转发是设备的字节，按二进制发
        socket->open(m_config.url, m_config.upload == Config::Upload::Values);
        break;
    }
#else
        setState(State::Waiting, tr("这个版本没编 WebSocket"));
        return;
#endif
    case Config::Kind::Tcp: {
        auto *tcp = new TcpClientSource(this);
        m_link.reset(tcp);
        link = tcp;
        connect(link, &DataSource::opened, this, [this] { setState(State::Connected); });
        connect(link, &DataSource::bytesReceived, this, [this](const QByteArray &data) {
            handleIncoming(data);
        });
        connect(link, &DataSource::closed, this, [this] {
            if (m_config.enabled) {
                setState(State::Waiting, m_detail);
                m_retry.start(kRetryMs);
            }
        });
        connect(link, &DataSource::errorOccurred, this, [this](const QString &message) { m_detail = message; });
        setState(State::Connecting);
        tcp->open(m_config.host, m_config.port);
        break;
    }
    }
    if (m_config.upload != Config::Upload::Off)
        m_flush.start(m_config.intervalMs);
}

void ServerBridge::setRpcHandler(RpcHandler handler)
{
    m_rpcHandler = std::move(handler);
}

bool ServerBridge::parseRpcRequest(const QByteArray &data, QString *id, QString *tool, QJsonObject *arguments)
{
    const QByteArray trimmed = data.trimmed();
    if (!trimmed.startsWith('{') || !trimmed.endsWith('}'))
        return false;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("velixRpc")).toInt() != 1)
        return false;
    const QString toolName = obj.value(QStringLiteral("tool")).toString().trimmed();
    if (toolName.isEmpty())
        return false;
    if (id)
        *id = obj.value(QStringLiteral("id")).toVariant().toString();
    if (tool)
        *tool = toolName;
    if (arguments)
        *arguments = obj.value(QStringLiteral("arguments")).toObject();
    return true;
}

void ServerBridge::handleIncoming(const QByteArray &data)
{
    if (!m_config.allowCommands || data.isEmpty())
        return;
    QString id;
    QString tool;
    QJsonObject arguments;
    if (m_rpcHandler && parseRpcRequest(data, &id, &tool, &arguments)) {
        m_rpcHandler(tool, arguments, [this, id, tool](bool ok, const QString &output) {
            sendReply(QJsonObject{
                {QStringLiteral("velixRpcReply"), 1},
                {QStringLiteral("id"), id},
                {QStringLiteral("tool"), tool},
                {QStringLiteral("ok"), ok},
                {QStringLiteral("output"), output},
            });
        });
        return;
    }
    emit commandReceived(data);
}

void ServerBridge::sendReply(const QJsonObject &reply)
{
    if (!m_link || !m_link->isOpen())
        return;
    const QByteArray bytes = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
    const qint64 written = m_link->write(bytes);
    if (written > 0)
        m_uploaded += written;
}

void ServerBridge::deviceBytesReceived(const QByteArray &data)
{
    if (!m_config.enabled || m_config.upload != Config::Upload::Raw || data.isEmpty())
        return;
    m_pending.append(data);
    if (m_pending.size() > kMaxPending)  // 服务器一直没连上：只留最新的
        m_pending.remove(0, m_pending.size() - kMaxPending);
}

QByteArray ServerBridge::valuesPayload(const ChannelStore &store, const QDateTime &time)
{
    if (store.count() == 0 || store.totalFrames() == 0)
        return {};
    QJsonObject values;
    for (int i = 0; i < store.count(); ++i) {
        const float value = store.latestValue(i);
        values.insert(store.channel(i).name, std::isfinite(value) ? QJsonValue(double(value)) : QJsonValue());
    }
    const QJsonObject json{{"time", time.toString(Qt::ISODateWithMs)},
                           {"frame", store.totalFrames() - 1},
                           {"values", values}};
    return QJsonDocument(json).toJson(QJsonDocument::Compact) + '\n';
}

void ServerBridge::flush()
{
    if (m_state != State::Connected || !m_link)
        return;
    QByteArray payload;
    if (m_config.upload == Config::Upload::Raw) {
        payload = m_pending;
        m_pending.clear();
    } else if (m_config.upload == Config::Upload::Values && m_store && m_store->totalFrames() - 1 != m_lastFrame) {
        payload = valuesPayload(*m_store, QDateTime::currentDateTime());
        m_lastFrame = m_store->totalFrames() - 1;
    }
    if (payload.isEmpty())
        return;
    const qint64 written = m_link->write(payload);
    if (written > 0)
        m_uploaded += written;
}
