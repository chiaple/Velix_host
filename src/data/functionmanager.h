#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJSValue>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "data/functiondefinition.h"

class ChannelStore;
class QJSEngine;
class ScriptWatchdog;

// function 脚本里的 ctx：这一帧的设备数据(ctx.value("通道名"))、帧号、时间、采样率、跨帧状态
class FunctionContext : public QObject
{
    Q_OBJECT
    Q_PROPERTY(qint64 frame READ frame)
    Q_PROPERTY(double time READ time)
    Q_PROPERTY(double rate READ rate)
    Q_PROPERTY(QJSValue state READ state)

public:
    explicit FunctionContext(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    // 按名字找这一帧里是第几路：名字 → 第几路的表一批帧建一次，每帧只换指向的那一行，不再每帧每个 function 建一张表
    Q_INVOKABLE double value(const QString &name) const
    {
        if (!m_columns || !m_row)
            return 0.0;
        const int column = m_columns->value(name, -1);
        return column >= 0 && column < m_row->size() ? double(m_row->at(column)) : 0.0;
    }
    // 自动化的变量：ctx.var("阈值")。值像数就是数，不然是文字；没有这个变量是 undefined。
    // 流程正在跑或跑过时是最近一次运行里的值，没跑过是「变量」里设的值(见 FunctionManager::setVariableReader)
    Q_INVOKABLE QJSValue var(const QString &name) const;
    using VariableReader = std::function<std::optional<QString>(const QString &name)>;
    void setVariableReader(const VariableReader *reader) { m_variableReader = reader; }
    qint64 frame() const { return m_frame; }
    double time() const { return m_time; }
    double rate() const { return m_rate; }
    QJSValue state() const { return m_state; }

    void setFrame(qint64 frame) { m_frame = frame; }
    void setTime(double time) { m_time = time; }
    void setRate(double rate) { m_rate = rate; }
    // columns：名字(地址、设备给的名字、显示的名字)→ 帧里第几路；row：这一帧。两个都由调用的人保管，算完 clearValues
    void setValues(const QHash<QString, int> *columns, const QList<float> *row)
    {
        m_columns = columns;
        m_row = row;
    }
    void setState(const QJSValue &state) { m_state = state; }
    void clearValues()
    {
        m_columns = nullptr;
        m_row = nullptr;
    }

private:
    qint64 m_frame = 0;
    double m_time = 0.0;
    double m_rate = 0.0;
    const QHash<QString, int> *m_columns = nullptr;
    const QList<float> *m_row = nullptr;
    QJSValue m_state;
    const VariableReader *m_variableReader = nullptr;  // 指向 FunctionManager 里那一份
};

// function：一段 JavaScript(function tick(ctx))，执行一次，返回一个数(一路输出)或 {key: 值}(多路输出)，
// 每路输出是 ChannelStore 里的一个通道。
//   - 有设备数据时跟着每一帧算；没有设备数据时每 20 ms 按经过的时间、以 tick.sampleRate(默认 1000 Hz)补帧
//   - 脚本放在看门狗(ScriptWatchdog)下执行，超过 100 ms 就打断，这个 function 暂停并发 functionStateChanged
//   - 输出通道的编号跟着数据中心调整(virtualChannelRemoved / virtualChannelInserted)：删了别的通道也不会写错地方
//   - 保存时记下每个输出在数据中心的位置，恢复布局 / 回放时放回原位，工作台上绑的通道不会错位
// 以前的「虚拟通道」(布局、录制里的 virtualChannels)读进来时转成一路输出的 function，见 setDefinitions。
class FunctionManager : public QObject
{
    Q_OBJECT

public:
    explicit FunctionManager(ChannelStore *store, QObject *parent = nullptr);
    ~FunctionManager() override;

    // 加一个 function：先编译脚本，成功了才建输出通道。失败返回 false，error 里写原因(第几行、什么错)
    bool addFunction(const FunctionDefinition &definition, QString *error = nullptr);
    // 改一个 function：先在一边编译新的，成功了才替换(位置不变，输出通道尽量沿用)；失败时原来的照旧
    bool updateFunction(int functionIndex, const FunctionDefinition &definition, QString *error = nullptr);
    bool removeFunction(int functionIndex, QString *error = nullptr);
    // 出错暂停后重新运行(用原来的代码重新编译，ctx.state 从头开始)
    bool restartFunction(int functionIndex, QString *error = nullptr);

    // 数据中心刚整个 reset 过(换了数据源)：输出通道已经没了，只把记录清掉，时间从 0 重新算
    void clear();
    // 换一整套定义(读布局、回放文件)：先删掉现在的输出通道，再按新的建，放回保存时的位置。
    // legacyVirtualChannels 是老版本保存的虚拟通道，转成一路输出的 function 一起恢复
    void setDefinitions(const QJsonArray &functions, const QJsonArray &legacyVirtualChannels = {});

    QJsonArray functions() const;
    FunctionDefinition definition(int functionIndex) const;
    int functionForOutputChannel(int storeIndex) const;
    int functionCount() const { return int(m_functions.size()); }
    QString functionError(int functionIndex) const;  // 空 = 正常运行

    // function 里 ctx.var("名字") 读自动化的变量：主窗口接上(引擎不认识自动化)
    void setVariableReader(const FunctionContext::VariableReader &reader) { m_variableReader = reader; }

    // 与设备到达时间相同的单调时钟(秒)。回放时传录制时间；测试可传确定的时间
    void processFramesAt(const QList<QList<float>> &frames, double seconds, qint64 firstFrame = -1);
    // 没有设备数据时补帧到这个时间(定时器每 20 ms 调一次；测试直接调)
    void advanceIdleTo(double seconds);
    // 负数切回实时；非负数为当前回放段的录制时间，禁止用墙上时间补帧
    void setInputTimestamp(double seconds) { m_inputTimestamp = seconds; }
    double currentTime() const;

    // 没有设备数据时每次补帧最多花多少毫秒，超时剩下的帧跳过(脚本慢时不让界面卡死)。
    // 程序里一直是默认值；单元测试一次补上万帧还要求一帧不差，放宽(见 tests/scripttimeout.h)
    static constexpr int kDefaultIdleBudgetMs = 10;
    static int idleBudgetMs();
    static void setIdleBudgetMs(int ms);

public slots:
    void processFrames(const QList<QList<float>> &frames);

signals:
    // 一批帧及对应的 function 输出都已写好；通道发送可逐帧读取完整值。
    void framesReady(qint64 firstFrame, int count);
    void definitionsChanged();  // 用户新增、修改或删除 function
    // function 出错暂停了(error 非空)，或者恢复正常(error 空)
    void functionStateChanged(int functionIndex, const QString &error);
    // setDefinitions 前后各发一次：中间先删光输出、再按保存的位置放回，
    // 控件记着的通道编号不用跟着这些删 / 插挪(放回去还是原来的编号)
    void definitionsReplacing();
    void definitionsReplaced();

private:
    struct Runtime;

    bool compile(const FunctionDefinition &definition, Runtime &runtime, QString *error);
    void removeOutputs(Runtime &runtime);
    // 输出追加到最后。runtime 必须已经在 m_functions 里
    void appendOutputs(Runtime &runtime);
    int idleSampleRate() const;
    void resetIdle();
    void reportBusyTime();  // 每个 function 这一批花的时间交给 PerfMonitor(卡顿提示用)
    void onIdle();
    // 跑一次 function，成功时把每个输出的值交给 write(输出在数据中心的编号, 值)
    void run(int functionIndex, qint64 frame, double time, double rate, const QHash<QString, int> *columns,
             const QList<float> *row,
             const std::function<void(int, float)> &write);

    ChannelStore *m_store;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    std::vector<std::unique_ptr<Runtime>> m_functions;
    FunctionContext::VariableReader m_variableReader;
    QTimer m_idleTimer;
    QElapsedTimer m_clock;
    double m_lastActualTime = -1.0;
    double m_lastIdleTime = 0.0;
    double m_idleRemainder = 0.0;
    double m_inputTimestamp = -1.0;
    // 很老的布局没存输出位置、又还没连设备：先临时放着，第一次收到设备数据时挪到设备通道后面
    bool m_legacyPending = false;
    bool m_relocating = false;  // 老布局的输出正在挪到设备通道后面(发过 definitionsReplacing，还没发 Replaced)
};
