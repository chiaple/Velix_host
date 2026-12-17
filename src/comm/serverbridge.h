#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>

class ChannelStore;
class DataSource;

// 连着设备的同时，再连一条到自己的服务器(「设置」→「服务器」)：
//   - 上传：设备发来的原始字节原样转发(透传)，或者每隔一段时间发一次各通道的最新值(JSON)，异地也能看、能存档
//   - 远程下发(要勾上才行)：服务器发来的东西当成命令发给设备，命令行里记一笔
// 「远程接收」(设备把数据发到服务器、上位机从服务器收)不归这里管：连接方式选 MQTT / WebSocket / TCP 客户端就行。
// 服务器那边用什么协议还没定，三种都能选，复用连接方式里的客户端(MqttSource / WebSocketSource / TcpClientSource)。
// 断了每 5 秒重连一次，直到关掉
class ServerBridge : public QObject
{
    Q_OBJECT

public:
    struct Config
    {
        enum class Kind { Mqtt = 0, WebSocket = 1, Tcp = 2 };
        enum class Upload { Off = 0, Raw = 1, Values = 2 };

        bool enabled = false;
        Kind kind = Kind::Mqtt;
        QString host;               // MQTT、TCP
        quint16 port = 1883;
        QString url;                // WebSocket：ws:// 或 wss://
        QString username;           // MQTT
        QString password;
        QString clientId;
        QString uploadTopic = QStringLiteral("velix/data");  // MQTT：上传发到这个主题
        QString commandTopic = QStringLiteral("velix/cmd");  // MQTT：订阅这个主题收下发的命令
        Upload upload = Upload::Raw;
        int intervalMs = 200;       // 原样转发攒多久发一次；最新值隔多久发一次
        bool allowCommands = false;  // 服务器发来的东西转给设备

        QJsonObject toJson() const;
        static Config fromJson(const QJsonObject &json);
        static Config load();  // QSettings 的 server/bridge
        void save() const;
        bool operator==(const Config &other) const { return toJson() == other.toJson(); }
    };

    enum class State { Off, Connecting, Connected, Waiting };

    explicit ServerBridge(ChannelStore *store, QObject *parent = nullptr);
    ~ServerBridge() override;

    void setConfig(const Config &config);  // 改了连接参数会重连
    const Config &config() const { return m_config; }
    State state() const { return m_state; }
    QString stateText() const;  // 「已连接 broker:1883」「5 秒后重连(连接被拒绝)」……
    qint64 uploadedBytes() const { return m_uploaded; }

    // 结构化远程控制回调：服务器下发 {"velixRpc":1,"id":"...","tool":"...","arguments":{...}} 时调用，
    // 执行完通过 done(ok, output) 把结果 JSON 回传给服务器(跨外网中转控制流程、Modbus、变量、工作台等)
    using RpcDone = std::function<void(bool ok, const QString &output)>;
    using RpcHandler = std::function<void(const QString &tool, const QJsonObject &arguments, RpcDone done)>;
    void setRpcHandler(RpcHandler handler);

    // 解析是否为结构化远程指令(velixRpc == 1 且包含非空 tool 字段)
    static bool parseRpcRequest(const QByteArray &data, QString *id, QString *tool, QJsonObject *arguments);

    // 设备发来的字节(原样转发用)
    void deviceBytesReceived(const QByteArray &data);
    // 「最新值」上传的内容：{"time": "2026-11-21T10:00:00.123", "frame": 1234, "values": {"Speed": 1500, ...}}
    // 没有通道或者没有新数据返回空
    static QByteArray valuesPayload(const ChannelStore &store, const QDateTime &time);

    static constexpr int kRetryMs = 5000;
    static constexpr int kMaxPending = 1024 * 1024;  // 原样转发时服务器没连上，最多先攒这么多，多的丢掉

signals:
    void stateChanged();
    void commandReceived(const QByteArray &data);  // 只在允许远程下发时发
    void notice(const QString &message);

private:
    void connectLink();
    void dropLink();
    void flush();
    void handleIncoming(const QByteArray &data);
    void sendReply(const QJsonObject &reply);
    void setState(State state, const QString &detail = QString());

    ChannelStore *m_store;
    Config m_config;
    RpcHandler m_rpcHandler;
    std::unique_ptr<DataSource> m_link;
    QTimer m_retry;
    QTimer m_flush;
    QByteArray m_pending;      // 原样转发：攒着等下一次发
    qint64 m_lastFrame = -1;   // 最新值：上次发到哪一帧，没新数据不发
    qint64 m_uploaded = 0;
    State m_state = State::Off;
    QString m_detail;
};
