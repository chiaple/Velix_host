#pragma once

#include <QObject>
#include <QPointer>
#include <functional>
#include <optional>
#include <utility>
#if !defined(Q_OS_WASM)
#include <QFutureWatcher>
#include <QCoreApplication>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#endif

// 控件只交付不可变快照；工作函数不能捕获窗口、数据中心或其他界面对象。
// 每个控件最多一项在算、一项等待；新请求覆盖等待项。设置变化用 invalidate
// 淘汰旧代结果。析构不等待计算，工作函数仅拥有快照，关闭控件不会卡住界面。
template <typename Result>
class LatestComputation : public QObject
{
public:
    using Work = std::function<Result()>;
    using Apply = std::function<void(Result)>;

    LatestComputation(QObject *parent, Apply apply) : QObject(parent), m_apply(std::move(apply))
    {
#if !defined(Q_OS_WASM)
        m_watcher = new QFutureWatcher<Result>(this);
        connect(m_watcher, &QFutureWatcher<Result>::finished, this, [this] {
            Result result = m_watcher->future().takeResult(); // 移交结果，避免界面线程再拷贝整份频谱。
            const quint64 generation = m_runningGeneration;
            m_running = false;
            QPointer<LatestComputation> guard(this);
            if (generation == m_generation) m_apply(std::move(result));
            if (guard && !m_running && m_pending) {
                Work work = std::move(*m_pending);
                m_pending.reset();
                start(std::move(work));
            }
        });
#endif
    }

    void submit(Work work)
    {
        if (m_running) m_pending = std::move(work);
        else { m_pending.reset(); start(std::move(work)); }
    }
    void invalidate() { ++m_generation; m_pending.reset(); }
    bool isRunning() const { return m_running; }
    bool hasPending() const { return m_pending.has_value(); }

private:
    void start(Work work)
    {
        m_running = true;
        m_runningGeneration = m_generation;
#if !defined(Q_OS_WASM)
        m_watcher->setFuture(QtConcurrent::run(pool(), std::move(work)));
#else
        Result result = work();
        m_running = false;
        m_apply(std::move(result));
#endif
    }
#if !defined(Q_OS_WASM)
    static QThreadPool *pool();
    QFutureWatcher<Result> *m_watcher = nullptr;
#endif
    Apply m_apply;
    std::optional<Work> m_pending;
    quint64 m_generation = 0;
    quint64 m_runningGeneration = 0;
    bool m_running = false;
};

#if !defined(Q_OS_WASM)
// 不同计算类型共享有限的低优先级线程，避免每个控件各开线程挤占界面 CPU。
inline QThreadPool *controlComputationPool()
{
    static QThreadPool pool;
    static const bool configured = [] {
        pool.setMaxThreadCount(2);
        pool.setThreadPriority(QThread::LowPriority);
        // PDF / SVG 导出会使用字体；退出时在 GUI 资源销毁之前完成已提交的后台任务。
        if (auto *app = QCoreApplication::instance())
            QObject::connect(app, &QCoreApplication::aboutToQuit, app, [] { pool.waitForDone(); }, Qt::DirectConnection);
        return true;
    }();
    Q_UNUSED(configured);
    return &pool;
}
template <typename Result>
QThreadPool *LatestComputation<Result>::pool() { return controlComputationPool(); }
#endif
