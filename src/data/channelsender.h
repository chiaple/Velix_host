#pragma once

#include <QPointer>
#include <QTimer>

#include "comm/datasource.h"

class ChannelStore;
class CommandStore;

// 把一个通道的最新有效样本按文本模板发给当前下位机连接。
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

signals:
    void runningChanged(bool running);
    void sent(const QByteArray &payload);
    void failed(const QString &error);

private:
    bool sendLatest(DataSource *source, bool requireNew, QString *error);
    bool sendFrame(DataSource *source, qint64 frame, QString *error);
    int channelIndex(QString *error) const;
    ChannelStore *m_store;
    const CommandStore *m_commands = nullptr;
    Config m_config;
    QTimer m_timer;
    QPointer<DataSource> m_source;
    qint64 m_lastScannedFrame = -1;
    bool m_running = false;
};
