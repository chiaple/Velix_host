#pragma once

#include <QPointer>
#include <QTimer>

#include "comm/datasource.h"

class ChannelStore;

// 把一个通道的最新有效样本按文本模板发给当前下位机连接。
class ChannelSender : public QObject
{
    Q_OBJECT
public:
    struct Config {
        QString channelName;
        QString format = QStringLiteral("SET,{value}\\n");
        int intervalMs = 20;
    };

    explicit ChannelSender(ChannelStore *store, QObject *parent = nullptr);
    void setConfig(const Config &config) { m_config = config; }
    Config config() const { return m_config; }
    bool isRunning() const { return m_timer.isActive(); }
    bool start(DataSource *source, QString *error = nullptr);
    bool sendOnce(DataSource *source, QString *error = nullptr);
    void stop();

signals:
    void runningChanged(bool running);
    void sent(const QByteArray &payload);
    void failed(const QString &error);

private:
    bool sendLatest(DataSource *source, bool requireNew, QString *error);
    int channelIndex(QString *error) const;
    ChannelStore *m_store;
    Config m_config;
    QTimer m_timer;
    QPointer<DataSource> m_source;
    qint64 m_lastScannedFrame = -1;
};
