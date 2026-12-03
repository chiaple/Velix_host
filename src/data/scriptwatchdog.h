#pragma once

#include <QDeadlineTimer>
#include <QJSValue>
#include <QMutex>
#include <QString>
#include <QThread>
#include <QWaitCondition>

#include <atomic>

#include <functional>

class QJSEngine;

// 用户写的 JavaScript(function)的超时保护。
// 类似单片机的看门狗：独立线程计时，主线程即使困在 JS 死循环里也能被打断。
// 只有 setInterrupted 可跨线程调用；引擎、脚本和通道数据仍只在原线程访问。
class ScriptWatchdog : private QThread
{
public:
    ~ScriptWatchdog() override;

    // 在看门狗的保护下执行 operation(里面调用户脚本)。超过 timeoutMs()(默认 100 ms)就打断脚本，error 里写原因，返回 false。
    // limitMs > 0 时用它作这一次的上限(扩展的命令可以比 function 的每帧计算慢得多)
    bool execute(QJSEngine *engine, const std::function<void()> &operation, QString &error, int limitMs = 0);

    // 超时上限，所有看门狗共用。程序里一直是默认的 100 ms；单元测试里放宽一些：
    // 机器忙(十几个测试一起跑)时 JS 引擎第一次加载脚本可能就超过 100 ms，被误当成死循环
    static constexpr int kDefaultTimeoutMs = 100;
    static int timeoutMs();
    static void setTimeoutMs(int ms);

private:
    void run() override;

    QMutex m_mutex;
    QWaitCondition m_changed;
    QDeadlineTimer m_deadline;
    QJSEngine *m_engine = nullptr;
    quint64 m_generation = 0;
    bool m_stopping = false;
    bool m_idle = false;  // 看门狗线程在等下一次调用(没在计时)
};


// 脚本的异常写成给人看的一句话："第 3 行：ReferenceError: x is not defined"
QString scriptErrorText(const QJSValue &value);
