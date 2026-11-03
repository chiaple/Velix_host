#pragma once

#include <QDeadlineTimer>
#include <QJSValue>
#include <QMutex>
#include <QString>
#include <QThread>
#include <QWaitCondition>

#include <functional>

class QJSEngine;

// 用户写的 JavaScript(虚拟通道、function)的超时保护，两边共用。
// 类似单片机的看门狗：独立线程计时，主线程即使困在 JS 死循环里也能被打断。
// 只有 setInterrupted 可跨线程调用；引擎、脚本和通道数据仍只在原线程访问。
class ScriptWatchdog : private QThread
{
public:
    ~ScriptWatchdog() override;

    // 在看门狗的保护下执行 operation(里面调用户脚本)。超过 100 ms 就打断脚本，error 里写原因，返回 false
    bool execute(QJSEngine *engine, const std::function<void()> &operation, QString &error);

private:
    void run() override;

    QMutex m_mutex;
    QWaitCondition m_changed;
    QDeadlineTimer m_deadline;
    QJSEngine *m_engine = nullptr;
    quint64 m_generation = 0;
    bool m_stopping = false;
};


// 脚本的异常写成给人看的一句话："第 3 行：ReferenceError: x is not defined"
QString scriptErrorText(const QJSValue &value);
