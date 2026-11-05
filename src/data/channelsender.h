#pragma once

#include <QPointer>
#include <QTimer>

#include "comm/datasource.h"

class ChannelStore;
class CommandStore;

// 把一个通道的最新有效样本按文本模板发给当前下位机连接。
//
// 发出去的值另外记在一个「<通道名> · 已发送」通道里(开始发送时自动建，在通道列表的 function 那一段)：
// 发出一个值后，后面每一帧都记这个值，直到下一次发送——画出来是阶梯线，就是下位机收到并保持的值。
// 跟原通道放进同一个波形就能对比：间隔太大丢了细节、哪段时间没发出去，一眼看得出来。
// 停止后不再往后记，已经记下的留着，下次开始接着用这个通道
class ChannelSender : public QObject
{
    Q_OBJECT
public:
    struct Config {
        enum class Mode { Interval, FollowData };
        QString channelName;
        QString format = QStringLiteral("SET,{value}\\n");
        int intervalMs = 20;
        QString commandId;  // 非空时按指令 ID 取最新文本与行尾；指令编辑后自动生效
        Mode mode = Mode::Interval;
    };

    explicit ChannelSender(ChannelStore *store, QObject *parent = nullptr);
    void setConfig(const Config &config) { m_config = config; }
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }
    Config config() const { return m_config; }
    bool isRunning() const { return m_running; }
    bool start(DataSource *source, QString *error = nullptr);
    bool sendOnce(DataSource *source, QString *error = nullptr);
    void stop();
    void onFramesReady(qint64 firstFrame, int count);
    // 「已发送」通道的名字(按现在配置的通道)
    QString echoChannelName() const;
    void setEchoLabel(const QString &label);
    // 删掉这个发送配置时一起删掉它的「已发送」通道(没有就什么都不做)
    void removeEchoChannel();
    // 这个名字是不是「… · 已发送」通道：它不能再拿来发送(不然会生成「已发送 · 已发送」)
    static bool isEchoChannelName(const QString &name);

signals:
    void runningChanged(bool running);
    void sent(const QByteArray &payload);
    void failed(const QString &error);

private:
    bool sendLatest(DataSource *source, bool requireNew, QString *error);
    bool sendFrame(DataSource *source, qint64 frame, QString *error);
    int channelIndex(QString *error) const;
    int echoIndex(bool create);  // 找「已发送」通道；create 为 true 时没有就建一个
    void writeEcho(qint64 from, qint64 to, float value);  // from ~ to 这几帧记成 value
    ChannelStore *m_store;
    const CommandStore *m_commands = nullptr;
    Config m_config;
    QTimer m_timer;
    QPointer<DataSource> m_source;
    qint64 m_lastScannedFrame = -1;
    bool m_hasHeld = false;      // 发出过值：后面的帧记这个值(阶梯线)
    float m_held = 0.0f;
    qint64 m_echoFilledUpTo = -1;  // 「已发送」通道记到第几帧了
    bool m_running = false;
    QString m_echoLabel;  // 命名发送配置的回显通道带上配置名，避免多套配置写同一通道
};
