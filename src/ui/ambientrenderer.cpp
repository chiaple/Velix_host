#include "ui/ambientrenderer.h"
#if !defined(Q_OS_WASM)
#include <QFutureWatcher>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#endif
AmbientRenderer::AmbientRenderer(QObject *parent) : QObject(parent)
{
#if !defined(Q_OS_WASM)
    m_watcher = new QFutureWatcher<QImage>(this);
    connect(m_watcher, &QFutureWatcher<QImage>::finished, this, [this] { finish(m_watcher->result()); });
#endif
}
void AmbientRenderer::invalidate()
{
    ++m_generation;
    m_pending.reset();
}
void AmbientRenderer::request(Theme::AmbientRequest request)
{
    Job job{std::move(request), m_generation};
    if (m_running) m_pending = std::move(job);
    else { m_pending.reset(); start(std::move(job)); }
}
void AmbientRenderer::start(Job job)
{
    m_running = true;
    m_runningGeneration = job.generation;
#if !defined(Q_OS_WASM)
    static QThreadPool pool;
    static const bool configured = [] { pool.setMaxThreadCount(1); pool.setThreadPriority(QThread::LowPriority); return true; }();
    Q_UNUSED(configured);
    // 仅捕获数值和颜色快照；后台不访问窗口、QPixmap 或全局主题设置。
    m_watcher->setFuture(QtConcurrent::run(&pool, [request = std::move(job.request)] { return Theme::renderAmbientFrame(request); }));
#else
    finish(Theme::renderAmbientFrame(job.request));
#endif
}
void AmbientRenderer::finish(QImage image)
{
    m_running = false;
    if (m_runningGeneration == m_generation) emit frameReady(std::move(image));
    if (!m_running && m_pending) {
        Job next = std::move(*m_pending); m_pending.reset(); start(std::move(next));
    }
}
