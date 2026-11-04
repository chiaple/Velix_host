#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QJSValue>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <memory>
#include <vector>

class ChannelStore;
class QJSEngine;
class VirtualContext;
class ScriptWatchdog;
class IdleFrameSource;

// 虚拟通道的一帧实际输入值。JS 里用 ctx.value("通道名") 取
class VirtualContext : public QObject
{
    Q_OBJECT
    Q_PROPERTY(qint64 frame READ frame)
    Q_PROPERTY(double time READ time)
    Q_PROPERTY(double rate READ rate)
    Q_PROPERTY(QJSValue state READ state)

public:
    explicit VirtualContext(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    Q_INVOKABLE double value(const QString &name) const { return m_values.value(name, 0.0); }
    qint64 frame() const { return m_frame; }
    double time() const { return m_time; }
    double rate() const { return m_rate; }
    QJSValue state() const { return m_state; }

    void setFrame(qint64 frame) { m_frame = frame; }
    void setTime(double time) { m_time = time; }
    void setRate(double rate) { m_rate = rate; }
    void setValues(const QHash<QString, float> &values);
    void setState(const QJSValue &state) { m_state = state; }
    void clearValues() { m_values.clear(); }

private:
    qint64 m_frame = 0;
    double m_time = 0.0;
    double m_rate = 0.0;
    QHash<QString, double> m_values;
    QJSValue m_state;
};

// 侧边栏新增的虚拟通道：每个通道一段 JavaScript，function tick(ctx) { return ...; }
// 有实际帧时跟实际帧走；设备没数据时每 20ms 按经过的时间批量补虚拟帧。
class VirtualChannelManager : public QObject
{
    Q_OBJECT

public:
    explicit VirtualChannelManager(ChannelStore *store, QObject *parent = nullptr);
    ~VirtualChannelManager() override;

    // code 里要定义 function tick(ctx)。出错时返回 false，error 里放原因，通道不会留下
    bool addVirtualChannel(const QString &name, const QString &unit, const QColor &color,
                           const QString &code, QString *error = nullptr);
    void clear();
    bool updateVirtualChannel(int storeIndex, const QString &name, const QString &unit,
                              const QColor &color, const QString &code,
                              QString *error = nullptr);
    QString code(int storeIndex) const;
    QString channelError(int storeIndex) const;
    bool restartChannel(int storeIndex, QString *error = nullptr);
    bool removeVirtualChannel(int storeIndex, QString *error = nullptr);

    // 保存 / 恢复虚拟通道定义(名称、单位、颜色、代码)。回放和布局都靠它
    QJsonArray definitions() const;
    void setDefinitions(const QJsonArray &definitions);
    // 与设备到达时间相同的单调时钟（秒）。回放可传录制时间；测试可传确定的时间。
    void processFramesAt(const QList<QList<float>> &frames, double seconds);
    void advanceIdleTo(double seconds);
    // 负数切回实时；非负数为当前回放段的录制时间，禁止用墙上时间补帧。
    void setInputTimestamp(double seconds) { m_inputTimestamp = seconds; }
    double currentTime() const;

    // 空闲时钟也替别人(function)出数：没有设备数据时按大家要的最高采样率追加空闲帧，各方填自己的通道
    void addIdleSource(IdleFrameSource *source);
    void removeIdleSource(IdleFrameSource *source);

public slots:
    void processFrames(const QList<QList<float>> &frames);

signals:
    void channelStateChanged(int storeIndex, const QString &error);

private:
    struct Definition
    {
        QString name;
        QString unit;
        QString code;
        QColor color;
        int storeIndex = -1;
        int actualChannelCount = 0;
    };

    struct Entry
    {
        int definitionIndex = -1;
        int storeIndex = -1;
        QString name;
        QString code;
        int sampleRate = 1000;  // 没有实际数据时，虚拟定时器的采样率(Hz)
        QString error;  // 非空时暂停执行，避免每帧重复报错
        // context 由 QJSEngine::newQObject 接管，不能再用 unique_ptr 删一次
        VirtualContext *context = nullptr;
        std::unique_ptr<QJSEngine> engine;
        QJSValue function;
        QJSValue contextObject;
    };

    void evaluate(Entry &entry, qint64 frame, double time, const QHash<QString, float> &values,
                  double rate);
    double evaluateValue(Entry &entry, qint64 frame, double time, const QHash<QString, float> &values,
                         double rate);
    void onIdle();
    void updateIdleInterval();
    void clearLiveChannels();
    void materialize();
    bool initialize(Entry &entry, const QString &code, QString &error);

    ChannelStore *m_store;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    std::vector<Definition> m_definitions;
    std::vector<std::unique_ptr<Entry>> m_entries;
    std::vector<IdleFrameSource *> m_idleSources;
    QTimer m_idleTimer;
    QElapsedTimer m_clock;
    double m_lastActualTime = -1.0;
    double m_lastIdleTime = 0.0;
    double m_idleRemainder = 0.0;
    bool m_legacyPending = false;
    double m_inputTimestamp = -1.0;
    double m_time = 0.0;
};
