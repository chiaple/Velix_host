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

// 虚拟通道的一帧实际输入值。JS 里用 ctx.value("通道名") 取
class VirtualContext : public QObject
{
    Q_OBJECT
    Q_PROPERTY(qint64 frame READ frame)
    Q_PROPERTY(double time READ time)
    Q_PROPERTY(double rate READ rate)

public:
    explicit VirtualContext(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    Q_INVOKABLE double value(const QString &name) const { return m_values.value(name, 0.0); }
    qint64 frame() const { return m_frame; }
    double time() const { return m_time; }
    double rate() const { return m_rate; }

    void setFrame(qint64 frame) { m_frame = frame; }
    void setTime(double time) { m_time = time; }
    void setRate(double rate) { m_rate = rate; }
    void setValues(const QHash<QString, float> &values);
    void clearValues() { m_values.clear(); }

private:
    qint64 m_frame = 0;
    double m_time = 0.0;
    double m_rate = 1000.0;
    QHash<QString, double> m_values;
};

// 侧边栏新增的虚拟通道：每个通道一段 JavaScript，function tick(ctx) { return ...; }
// 有实际帧时跟实际帧走；设备没数据时用 20ms 定时器补虚拟帧。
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

    // 保存 / 恢复虚拟通道定义(名称、单位、颜色、代码)。回放和布局都靠它
    QJsonArray definitions() const;
    void setDefinitions(const QJsonArray &definitions);

public slots:
    void processFrames(const QList<QList<float>> &frames);

private:
    struct Definition
    {
        QString name;
        QString unit;
        QString code;
        QColor color;
    };

    struct Entry
    {
        int definitionIndex = -1;
        int storeIndex = -1;
        QString name;
        QString code;
        int sampleRate = 1000;  // 没有实际数据时，虚拟定时器的采样率(Hz)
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
    bool hasActualChannels() const;
    void clearLiveChannels();
    void materialize();

    ChannelStore *m_store;
    std::vector<Definition> m_definitions;
    std::vector<std::unique_ptr<Entry>> m_entries;
    QTimer m_idleTimer;
    QElapsedTimer m_lastActual;
    QElapsedTimer m_idleClock;
    double m_time = 0.0;
};
