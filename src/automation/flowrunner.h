#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "automation/flow.h"

class QTimer;
class CommandStore;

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

    // 换一组流程。正在运行的话先停掉
    void setFlows(const QList<Flow> &flows);
    // 发送步骤引用指令台的指令时，从这里查
    void setCommandStore(const CommandStore *commands) { m_commands = commands; }

    bool isRunning() const { return !m_stack.isEmpty(); }
    // 开始运行。已经在运行、或者没有这个流程，返回 false。
    // delayMs > 0：先等这么久再执行第一步(规则的"触发后延时"，让设备把正在打印的东西打完)。
    // 等的这段时间已经算"运行中"：可以停止，别的规则也不会再启动流程
    bool start(const QString &flowId, int delayMs = 0);
    // 停止：取消正在进行的等待，整个流程按"取消"结束
    void stop();

    // 设备发来的每一行都交给它
    void feedLine(const QString &line);

    // 「传输文件」步骤发出 transferRequested 后，主窗口传完了用这个告诉它结果，流程接着往下走。
    // 没在等传输时调用不起作用(比如流程已经停了)
    void transferFinished(bool success, const QString &message);

    // 当前在哪：「设备升级 › Flash 升级 › 等待握手」
    QString currentPath() const;

    static QString resultText(Result result);  // "成功"、"失败"……

signals:
    void sendRequested(const QByteArray &data, const QString &shown);
    // 要传文件区里的文件 file(fileBy：按名字 / 标签 / 都找)。
    // ownOptions 为 false 用文件区里设好的传输方式，否则用 options(TransferOptions 的 JSON)。
    // fileBy 放在最后：只接前三个参数的槽照样能连(Qt 允许槽比信号少几个参数)
    // 执行引擎不碰串口和文件，真正传由主窗口做，传完调 transferFinished
    void transferRequested(const QString &file, bool ownOptions, const QJsonObject &options, FileStore::Match fileBy);
    void logMessage(const QString &text);
    // 要放提示音：sound 是内置的名字或者导入的文件名，durationMs 为 0 放一遍。引擎不等它放完，接着往下走
    void soundRequested(const QString &sound, int durationMs);
    void stepChanged(const QString &path);
    void runningChanged(bool running);
    void finished(Automation::FlowRunner::Result result, const QString &message);

private:
    // 正在执行的一串步骤：流程的 steps，或者 if 的某个分支
    struct Block
    {
        const std::vector<Step> *steps = nullptr;
        size_t index = 0;  // 下一步执行第几个
    };
    // 调用栈的一层：一个流程。if 分支在同一层里再压一个 Block
    struct Frame
    {
        const Flow *flow = nullptr;
        const Step *callStep = nullptr;  // 调用它的那个 call 步骤(最外层是空的)
        QList<Block> blocks;
    };
    enum class Waiting { None, Line, Delay, Transfer };

    void advance();
    void execute(const Step &step);
    void startWaitAttempt();
    void onTimer();
    void finishFrame(Result result, const QString &message);
    QString stepLabel(const Step &step) const;

    QHash<QString, Flow> m_flows;
    const CommandStore *m_commands = nullptr;

    QList<Frame> m_stack;
    Waiting m_waiting = Waiting::None;
    const Step *m_waitStep = nullptr;  // 正在等的那个 wait 步骤
    const Step *m_currentStep = nullptr;
    int m_attempt = 0;                 // 这是第几次等
    QByteArray m_lastSent;             // 最近发送的内容，重试时重发用
    QString m_lastSentShown;
    QString m_lastLine;                // 最近等到的那一行，if 拿它判断
    QTimer *m_timer;

    // 执行步骤的过程中(比如发送时)要是又收到了行，先排队，进入等待以后再看。
    // 防止"回复来得太快，还没开始等就错过了"
    bool m_advancing = false;
    QStringList m_pendingLines;
};

} // namespace Automation
