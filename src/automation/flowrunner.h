#pragma once

#include <functional>

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QDateTime>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <atomic>
#include <memory>
#include <vector>

#include "automation/bytepattern.h"
#include "automation/flow.h"
#include "automation/variables.h"

class QJSEngine;
class ScriptWatchdog;

namespace Automation {
// 算式里的 ch("温度")：读通道最新的有效值(读不到是 NaN)。QJSEngine 只能调 QObject 的 Q_INVOKABLE，所以包一层
class CalcChannels : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    ChannelReader reader;
    Q_INVOKABLE double value(const QString &name) const;
};
} // namespace Automation

class QTimer;
class QThreadPool;
class QProcess;
class QNetworkAccessManager;
class QNetworkReply;
class CommandStore;
class FileStore;
class RemoteFileOps;
class FileAreaOps;
class RemoteFolderSync;

namespace Automation {

// 流程执行引擎：按配置一步一步执行流程。
//
// 它是一个状态机，跟单片机里非阻塞的写法一样：
//   - 能马上做完的步骤(发送、判断、写日志、调用子流程)一口气往下执行
//   - 碰到"等待"或"延时"就记下在等什么、开一个定时器，然后返回，界面照常响应
//   - 设备来了一行(feedLine)或者定时器到了，再从停下的地方接着往下走
//
// 子流程像函数调用：压一层栈执行，返回 成功 / 失败 / 超时 / 取消，再回到调用它的地方。
//
// "不把旧数据当成回复"：只有正在等待时进来的行才拿去匹配。延时期间、上一步之前收到的行都不看。
// 整个程序是单线程的，"发送"和紧接着的"等待"之间不会插进别的行
class FlowRunner : public QObject
{
    Q_OBJECT

public:
    enum class Result { Success, Failed, Timeout, Cancelled };
    Q_ENUM(Result)  // 让 Qt 认识这个枚举：能放进信号、能打印成名字

    explicit FlowRunner(QObject *parent = nullptr);
    ~FlowRunner() override;

    // 换一组流程。正在运行的话先停掉
    void setFlows(const QList<Flow> &flows);
    // 发送步骤引用指令台的指令时，从这里查
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }
    // 全局变量(配置里的 "variables")。set、saveAs 改的变量每次开始运行时从这里取初值，没有初值就是空的；
    // if / repeat 的 variable 也可以判断全局变量
    void setVariables(const Variables &variables) { m_globals = variables; }
    // 保留的变量：set / saveAs 改了它时同时改掉初值(m_globals)，下次运行接着用；发 keptVariableChanged 让主窗口写回配置
    void setKeptVariables(const QSet<QString> &names) { m_kept = names; }
    void setSharedValue(const QString &name, const QString &value);
    // 「记录到表格」写的 CSV 不是完整路径时放在这个文件夹(主窗口设成日志文件夹里的「测试记录」)
    void setRecordFolder(const QString &folder) { m_recordFolder = folder; }
    // 「计算校验」步骤按名字 / 标签找文件区里的文件时从这里查(只读路径，文件内容在后台线程读)
    // 「文件操作」步骤改文件区里文件的标签、循环遍历文件区的文件夹也从这里查
    void setFileStore(FileStore *files) { m_files = files; }
    // 在线文件的下载、在线文件夹的刷新(#13)。不设就不自动下载 / 刷新(本机没有副本的在线文件按失败处理)
    void setRemoteOps(RemoteFileOps *ops) { m_ops = ops; }
    // 遍历文件夹一次最多取多少个文件(选错成整个硬盘也不至于卡住)
    static constexpr int kMaxForEachFiles = 10000;
    // 运行中变量现在的值(界面显示、测试用)
    const Variables &variables() const { return m_vars; }

    // 一口气执行这么多步还没碰到等待 / 延时，就当成死循环停掉(比如 goto 跳回去、中间没有等待)，免得界面卡死
    static constexpr int kMaxStepsWithoutWait = 10000;

    bool isRunning() const { return !m_stack.isEmpty(); }
    // 开始运行。已经在运行、或者没有这个流程，返回 false。
    // delayMs > 0：先等这么久再执行第一步(规则的"触发后延时"，让设备把正在打印的东西打完)。
    // 等的这段时间已经算"运行中"：可以停止，别的规则也不会再启动流程
    // trigger：规则启动时触发的那一行和取到的值，流程里是 ${TRIGGER_LINE}、${TRIGGER_VALUE}
    // fromStep：从流程的第几步(最外层，从 0 数)开始，前面的跳过。失败后「从失败的那一步重跑」用
    bool start(const QString &flowId, int delayMs = 0, const QString &triggerLine = QString(),
               const QString &triggerValue = QString(), int fromStep = 0);
    // 停止：取消正在进行的等待，整个流程按"取消"结束。
    // 流程设了收尾步骤时先执行收尾(从最里层的子流程往外，各层的收尾依次执行)再结束；
    // 收尾执行中再调一次 stop() 就立即结束，不再等收尾
    void stop();
    bool isCleaningUp() const;  // 正在执行收尾步骤

    // 设备发来的每一行都交给它
    void feedLine(const QString &line);
    // 设备发来的原始字节也交给它：等待步骤按字节等(bytes)时拿它匹配，别的时候不看
    void feedBytes(const QByteArray &data);
    // 通道数值条件(取值方式是 channel)：等待步骤每来一帧判断一次(主窗口在一批帧写好后调)；
    // 判断、循环结束条件直接读通道最新的有效值
    void setChannelReader(const ChannelReader &reader) { m_channelReader = reader; }
    void feedFrames(qint64 firstFrame, int count);

    // 「传输文件」步骤发出 transferRequested 后，主窗口传完了用这个告诉它结果，流程接着往下走。
    // 没在等传输时调用不起作用(比如流程已经停了)
    void transferFinished(bool success, const QString &message);

    // 「提示」步骤要等用户时(notifyRequested 的 wait 为 true)，用户点了按钮用这个告诉它：
    // proceed 为 true 接着往下走，false 停止流程(按"取消"结束)
    void notifyAnswered(bool proceed);

    // 当前在哪：「设备升级 › Flash 升级 › 等待握手」
    QString currentPath() const;
    // 正在跑的最外层流程的编号(调用子流程时也是最外层那个)；没在运行是空的
    QString currentFlowId() const;

    static QString resultText(Result result);  // "成功"、"失败"……

    // 运行监视：现在在等什么、等了多久 / 最多等多久、第几次、这次运行一共多久。
    // 「等「OK」· 已等 1.2 s / 5 s · 第 2/3 次 · 共 12.3 s」；没在运行是空的
    QString monitorText() const;
    struct TaskProgress
    {
        QString activity;
        int fileNumber = 0;
        int fileCount = 0;
        qint64 remainingMs = -1;
    };
    TaskProgress taskProgress() const;
    // 上一次运行失败 / 超时停在最外层的第几步(从 0 数)，跟它是哪个流程；成功、取消、还没跑过是 -1
    int lastFailedStep() const { return m_failedStep; }
    QString lastFailedFlow() const { return m_failedFlow; }

signals:
    // 同线程直接连接：主窗口填写执行结果，失败时流程立即停止。
    void channelSendRequested(const QString &action, const QString &profile, bool *ok, QString *error);
    void sendRequested(const QByteArray &data, const QString &shown);
    void keptVariableChanged(const QString &name, const QString &value);
    // 要传文件区里的文件 file(fileBy：按名字 / 标签 / 都找)。
    // ownOptions 为 false(老流程没设)用老版本在文件上设的传输方式，否则用 options(TransferOptions 的 JSON)。
    // fileBy 放在最后：只接前三个参数的槽照样能连(Qt 允许槽比信号少几个参数)
    // 执行引擎不碰串口和文件，真正传由主窗口做，传完调 transferFinished
    void transferRequested(const QString &file, bool ownOptions, const QJsonObject &options, FileStore::Match fileBy);
    // level：命令行里这一行的颜色。空 = 默认；"success" 绿、"error" 红、"warning" 橙
    // (日志步骤自己选的；流程成功 / 失败那一行自动标绿 / 红)
    void logMessage(const QString &text, const QString &level = QString());
    // 要放提示音：sound 是内置的名字或者导入的文件名，durationMs 为 0 放一遍。引擎不等它放完，接着往下走
    void soundRequested(const QString &sound, int durationMs);
    // 要弹出提示。wait 为 true：流程停在这里等用户点按钮，界面要调 notifyAnswered；false：只是提示，流程接着走
    void notifyRequested(const QString &message, bool wait);
    void stepChanged(const QString &path);
    void runningChanged(bool running);
    void finished(Automation::FlowRunner::Result result, const QString &message);
    // 流程往在线文件夹里上传、复制了文件：文件区重新读这个文件夹，新文件显示出来
    void onlineFolderChanged(const QString &folder);

private:
    // 正在执行的一串步骤：流程的 steps，或者 if 的某个分支
    // 遍历文件夹时的一个文件
    struct FolderItem
    {
        QString key;   // 文件区的文件编号；电脑上的文件是完整路径
        QString name;
        QString path;
        qint64 size = -1;  // 本机没有时 -1
        QDateTime modified;  // 本机没有时无效
    };
    struct Block
    {
        const std::vector<Step> *steps = nullptr;
        size_t index = 0;  // 下一步执行第几个
        const Step *repeat = nullptr;  // 这一串是某个 repeat 的循环体：走完了要判断再来一遍还是结束
        int iteration = 1;             // repeat：现在是第几遍
        std::shared_ptr<const QList<FolderItem>> items = {};  // 遍历文件夹：开始循环时列出的文件
    };
    // 调用栈的一层：一个流程。if 分支在同一层里再压一个 Block
    struct SavedVar
    {
        QString name;
        bool existed = false;
        QString value;
    };
    struct Frame
    {
        const Flow *flow = nullptr;
        const Step *callStep = nullptr;  // 调用它的那个 call 步骤(最外层是空的)
        QList<Block> blocks;
        QList<SavedVar> savedVars;       // 本层参数 / 局部变量覆盖的外层变量快照，返回时恢复
        QSet<QString> scopedNames;       // 本层声明的参数与局部变量名（不穿透修改全局共享变量）
        // 收尾：开始执行收尾步骤后 inCleanup 为 true，收尾结束时按进入收尾时的结果结束这一层
        bool inCleanup = false;
        bool cleanupStarted = false;
        Result cleanupResult = Result::Failed;
        QString cleanupMessage;
    };
    // External：等程序跑完 / HTTP 回来；Checksum：等后台线程算完文件的校验
    enum class Waiting { None, Line, Delay, Transfer, User, External, Checksum, Prepare, Modbus };

    void enterScope(Frame &frame, const Flow &flow, const QHash<QString, QString> &args);
    bool isScoped(const QString &name) const;
    Extract resolvedExtract(const Extract &extract) const;  // 提取方式里的 ${变量} 换成值
    void advance();
    void execute(const Step &step);
    void startWaitAttempt();
    void onTimer();
    void finishFrame(Result result, const QString &message, const QString &returnValue = QString());
    void abort(const QString &message);  // 整个运行按失败结束，不管有没有 call 的 onFail continue(各层的收尾照常执行)
    void hardStop();                     // 立即结束，不执行收尾(换流程时、收尾中再次停止)
    bool cleanupPending() const;         // 栈里还有没执行过的收尾
    void beginCleanup(Frame &frame, Result result, const QString &message);
    bool jumpTo(const QString &target);  // goto：在当前流程里从里往外找这个 id 的步骤，找到就从那一步接着执行
    QString expand(const QString &text) const;  // 把 ${名字} 换成运行中变量现在的值
    // if / until / while / wait 的判断：取值再比。step.variable 不空就判断那个变量，否则判断 line
    // 取值方式是 channel 时不看 line，读通道 frame 那一帧的值(负数 = 最新)
    // line 为 nullptr：来的是一帧数据、没有新的一行，看设备一行的条件算不满足，这一帧没有有效值的通道条件也不满足
    Evaluation check(const Check &check, const QString *line, qint64 frame = -1) const;
    // 组合条件(全部满足 / 任一满足)。满足时 matchedIndex 是第一个满足的条件在 step.checks() 里的序号(等待存值用)
    bool checkAll(const Step &step, const QString *line, qint64 frame = -1, int *matchedIndex = nullptr) const;
    // 等待按行等到了：存进 saveAs 的值(第 index 个条件取到的那部分)
    QString waitValue(const Step &step, const QString &line, int index) const;
    // 统一判断入口：若 step.expression 非空则按 JS 布尔表达式求值，否则走 check()；返回 false 表示表达式出错
    bool evaluateCondition(const Step &step, const QString &line, bool *matched, QString *error, qint64 frame = -1);
    // 等待步骤收到一行时的判断：跟 evaluateCondition 一样，另外给出第一个满足的条件的序号
    bool evaluateWait(const Step &step, const QString &line, bool *matched, int *index, QString *error);
    // 等待步骤等到了：shown 写进日志，value 是取到的值(存进 saveAs 的变量)
    void waitMatched(const QString &shown, const QString &value);
    bool tryConsumeBytes(const QByteArray &data);
    QString stepLabel(const Step &step) const;
    void assign(const QString &name, const QString &value);  // 改运行中的变量(保留的变量顺带记成下次的初值)

    QHash<QString, Flow> m_flows;
    const CommandStore *m_commands = nullptr;
    ChannelReader m_channelReader;
    // 「设变量」的算式与表达式条件用的 JS 引擎(用到时才建)，放在看门狗下面跑，写了死循环也能打断
    std::unique_ptr<QJSEngine> m_calcEngine;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    CalcChannels *m_calcChannels = nullptr;  // 归 m_calcEngine 管(父对象)
    // 算一个算式：成功返回 true，result 是结果写成的文字；失败 error 里写原因
    bool calculate(const QString &expression, QString *result, QString *error);
    bool evaluateBoolExpression(const QString &expression, const QString &line, bool *matched, QString *error);
    void ensureCalcEngine();
    // 「运行脚本」：跑代码，vars 改了的写回变量，log 写进日志；return false 或出错返回 false、error 写原因
    bool runScript(const Step &step, QString *error);

    QList<Frame> m_stack;
    Waiting m_waiting = Waiting::None;
    const Step *m_waitStep = nullptr;  // 正在等的那个 wait 步骤
    const Step *m_currentStep = nullptr;
    int m_attempt = 0;                 // 这是第几次等
    QByteArray m_lastSent;             // 最近发送的内容，重试时重发用
    QString m_lastSentShown;
    QString m_lastLine;                // 最近等到的那一行，if 拿它判断
    QTimer *m_timer;
    QElapsedTimer m_runClock;   // 这次运行开始到现在
    QElapsedTimer m_waitClock;  // 这一次等待(等回复、延时、传输、等用户)开始到现在
    int m_waitLimitMs = 0;      // 这一次最多等多久(0 = 不限，比如等用户点)
    bool m_aborting = false;       // abort 引起的逐层结束：忽略 call 的 onFail continue
    bool m_stepExecuted = false;   // 这次运行执行过步骤(还在「触发后延时」里停止时不执行收尾)
    int m_failedStep = -1;
    QString m_failedFlow;
    void noteFailure(const Frame &outermost);  // 记下失败停在最外层的第几步

    QSet<QString> m_kept;         // 保留的变量名
    Variables m_globals;          // 配置里的全局变量
    QStringList m_runtimeNames;   // set、saveAs 会改的变量名(setFlows 时从流程里收集)
    Variables m_vars;             // 这次运行中变量的值，每次 start 重新从 m_globals 取

    // 执行步骤的过程中(比如发送时)要是又收到了行，先排队，进入等待以后再看。
    // 防止"回复来得太快，还没开始等就错过了"
    bool m_advancing = false;
    QStringList m_pendingLines;
    QString m_recordFolder;
    // 运行程序、HTTP 请求：正在等的那一步，和那个程序 / 请求(同时只有一个)
    const Step *m_externalStep = nullptr;
    QProcess *m_process = nullptr;
    QNetworkAccessManager *m_network = nullptr;  // 用到时才建
    QNetworkReply *m_reply = nullptr;
    void startExternal(const Step &step);
    // 程序跑完 / 请求回来 / 超时：结果存进变量，失败按 onFail 处理，然后接着往下
    void externalFinished(bool ok, int code, const QString &output, const QString &error);
    void cancelExternal();  // 不等了(停止、超时)：断开信号再停掉，免得结束信号再进来
    // 计算校验：文件放到后台线程算(同时只有一个)。停止时置取消标志、换代号，之后回来的结果不认
    FileStore *m_files = nullptr;
    // 遍历文件夹：列出匹配的文件；出错返回 false
    bool listFolder(const Step &step, QList<FolderItem> *items, QString *error) const;
    void assignFolderItem(const Step &step, const FolderItem &item, int index);
    // 文件操作(flowrunner_files.cpp)：同步做完 / 异步开始了返回 true，失败 error 写原因。
    // 异步的(改真实文件名、复制进关联目录、上传)由 waitFileOp 等它做完再往下
    bool runFileStep(const Step &step, QString *error);
    bool runTagStep(const Step &step, int index, QString *error);
    bool importFile(const Step &step, const QString &key, const QString &to, QString *error);
    bool uploadFile(const Step &step, const QString &key, const QString &to, QString *error);
    bool importLoose(const QString &path, const QString &folder, QString *error);
    int findFileForStep(const Step &step, const QString &key, QString *error);
    QString localPathOf(const QString &path) const;
    void waitFileOp(const Step &step, const std::function<void(const std::function<void(const QString &)> &)> &start,
                    const std::function<void()> &onSuccess);
    FileAreaOps *areaOps();
    FileAreaOps *m_areaOps = nullptr;
    // 按步骤的查找范围找文件区里的文件(#13)。找不到返回 -1，error 写原因
    int resolveFile(const Step &step, QString *error) const;
    // 使用文件前的准备(#13)：刷新在线 / 关联本机目录的文件夹、下载没有本机副本的在线文件。
    // 要等(异步)时返回 true，准备好后重新执行这一步；不用等返回 false，当场接着执行
    RemoteFileOps *m_ops = nullptr;
    const Step *m_preparedStep = nullptr;
    quint64 m_prepareGeneration = 0;
    QPointer<RemoteFolderSync> m_prepareSync;
    QString m_prepareActivity;
    bool prepareFiles(const Step &step);
    void refreshNextFolder(const Step &step, QStringList queue, int visited);
    bool startDownload(const Step &step);
    void preparationDone(const Step &step, const QString &error);
    void failFileStep(const Step &step, const QString &error);
    void cancelPreparation();
    QThreadPool *m_checksumPool = nullptr;  // 用到时才建；析构时等它结束
    std::shared_ptr<std::atomic_bool> m_checksumCancel;
    quint64 m_checksumGeneration = 0;
    Checksum::CrcSpec m_checksumSpec;  // 正在算的校验用的算法(模型写变量时运行时才确定)
    void startChecksum(const Step &step);
    // Modbus 读写(flowrunner_modbus.cpp)：发命令后等 Modbus 连接回的 MODBUS OK / READ / RAW / FAIL 一行。
    // modbusResult：是这一步的结果就处理掉(存值或失败)并返回 true；不是 Modbus 结果的行返回 false
    void startModbus(const Step &step);
    bool modbusResult(const QString &line);
    void modbusTimedOut();
    void checksumFinished(const Step &step, bool ok, quint64 value, qint64 bytes, const QString &what,
                          const QString &error);
    void cancelChecksum();
    QByteArray m_pendingBytes;
    // 按字节等：这次等待开始以后收到、还没对上的字节，和解析好的写法
    QByteArray m_byteBuffer;
    BytePattern m_bytePattern;
};

} // namespace Automation
