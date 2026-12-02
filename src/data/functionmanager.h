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
#include "data/functionscript.h"

class ChannelStore;
class ScriptWatchdog;

// function：一段 JavaScript(function tick(ctx))，执行一次，返回一个数(一路输出)或 {key: 值}(多路输出)，
// 每路输出是 ChannelStore 里的一个通道。
//   - 有设备数据时跟着每一帧算；没有设备数据时每 20 ms 按经过的时间、以 tick.sampleRate(默认 1000 Hz)补帧
//   - 脚本放在看门狗(ScriptWatchdog)下执行，超过 100 ms 就打断，这个 function 暂停并发 functionStateChanged
//   - 「最长延时」(setMaxDelayMs)：0 是当场算(界面等它算完)；大于 0 时放到后台线程算，界面不等，
//     输出晚一点写回去再发 framesReady。后台跟不上、排队超过最长延时的帧不算(输出留空，发 framesSkipped)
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
    // 启用 / 停用：停用的不算(输出通道留着，不再出新值)，脚本和 ctx.state 都留着，再启用接着算
    void setFunctionEnabled(int functionIndex, bool enabled);
    bool functionEnabled(int functionIndex) const;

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

    // function 里 ctx.var("名字") 读自动化的变量：主窗口接上(引擎不认识自动化)。
    // 每批帧取一次快照(后台线程不能直接去读主线程的流程)
    void setVariableSource(const std::function<FunctionVariables()> &source) { m_variableSource = source; }

    // 最长延时(毫秒)：0 = 当场算；大于 0 = 后台线程算，输出最多落后这么久，再晚的帧跳过不算
    static constexpr int kDefaultMaxDelayMs = 200;  // 程序里的默认值(设置里能改)；测试里构造出来是 0
    static constexpr int kMaxDelayLimitMs = 5000;
    int maxDelayMs() const;
    void setMaxDelayMs(int ms);

    // 与设备到达时间相同的单调时钟(秒)。回放时传录制时间；测试可传确定的时间
    void processFramesAt(const QList<QList<float>> &frames, double seconds, qint64 firstFrame = -1);
    // 没有设备数据时补帧到这个时间(定时器每 20 ms 调一次；测试直接调)
    void advanceIdleTo(double seconds);
    // 负数切回实时；非负数为当前回放段的录制时间，禁止用墙上时间补帧
    void setInputTimestamp(double seconds) { m_inputTimestamp = seconds; }
    double currentTime() const;
    // 到这一帧之前，function 的输出都写好了(发过 framesReady)。后台算时比数据中心的帧数少一点
    qint64 readyFrames() const { return m_readyFrames; }
    // 等后台把交过去的都算完、写回数据中心再返回(这期间不跳帧)。导出 CSV、停止录制写 CSV 前调，
    // 最后那一点 function 的输出才不会是空的。当场算时什么都不做
    void finishPending();
    // 不卡住界面地等(主窗口带进度框)：记下现在交过去了多少批，一边处理事件一边等 appliedJobs 追上；
    // 等的时候 setFinishing(true)：排队再久也不跳帧。帧数用来算进度
    quint64 postedJobs() const { return m_postedJobs; }
    quint64 appliedJobs() const { return m_appliedJobs; }
    qint64 postedFrames() const { return m_postedFrames; }
    qint64 appliedFrames() const { return m_appliedFrames; }
    bool computesInBackground() const { return m_worker != nullptr; }
    void setFinishing(bool on);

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
    // 后台交回了一批结果(不管用没用上)：等后台算完的进度框靠它刷新
    void resultApplied();
    // 后台算不过来，跳过了这么多帧没算(输出留空)。firstFrame：第一帧的帧号(没有设备数据时补的帧还没编号，是 -1)；
    // waitedMs：这批在后台排队等了多久；functions：没算的 function 名字。主窗口汇总写进运行日志
    void framesSkipped(qint64 firstFrame, int count, int waitedMs, const QStringList &functions);

private:
    struct Runtime;
    struct Worker;
    struct WorkerState;
    struct Job;
    struct Result;

    // 编译脚本(当场算时在主线程，后台算时在后台线程)，给 runtime 发一个新编号
    bool compileScript(const FunctionDefinition &definition, Runtime &runtime, QString *error);
    void releaseScript(Runtime &runtime);  // 不要这份脚本了(后台的也删掉)
    void startWorker();
    void stopWorker();
    void post(Job job, bool wait = false);
    static Result compute(WorkerState &state, const Job &job);
    void applyResult(const Result &result);
    void refreshVariables();
    void markReady(qint64 firstFrame, int count);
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

    void rebuildColumnsCache(int staticWidth);

    ChannelStore *m_store;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    std::vector<std::unique_ptr<Runtime>> m_functions;
    std::function<FunctionVariables()> m_variableSource;
    FunctionVariables m_variables;  // 这一批帧用的变量快照
    QHash<QString, int> m_columnsCache;  // 通道名/地址 → 帧下标，只在 channelsChanged 或静态列宽变化时重建
    int m_cachedStaticWidth = -1;        // 静态通道接在帧后面的起始偏移(-1 = 无静态通道)
    bool m_columnsDirty = true;
    std::unique_ptr<Worker> m_worker;  // 后台线程(最长延时大于 0 时才有)
    int m_maxDelayMs = 0;
    quint64 m_nextId = 0;
    quint64 m_generation = 0;  // 清数据、整套换定义时加一：后台交回来的旧结果对不上就不用
    int m_inFlight = 0;        // 交给后台还没回来的批数
    qint64 m_readyFrames = 0;  // 见 readyFrames()
    quint64 m_postedJobs = 0;  // 一共交给后台多少批 / 交回来多少批(结果按顺序回来)，等后台算完时看进度
    quint64 m_appliedJobs = 0;
    qint64 m_postedFrames = 0;
    qint64 m_appliedFrames = 0;
    bool m_idleInFlight = false;  // 后台正在补帧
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
