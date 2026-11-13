#pragma once
#include <QObject>
#include <QImage>
#include <optional>
#include "ui/theme.h"
#if !defined(Q_OS_WASM)
template<typename T> class QFutureWatcher;
#endif
// 单个后台任务 + 一份最新请求，不能让过期动画帧积压。
class AmbientRenderer : public QObject
{
    Q_OBJECT
public:
    explicit AmbientRenderer(QObject *parent = nullptr);
    void request(Theme::AmbientRequest request);
    void invalidate();
    bool isBusy() const { return m_running || m_pending.has_value(); }
signals:
    void frameReady(QImage frame);
private:
    struct Job { Theme::AmbientRequest request; quint64 generation; };
    void start(Job job);
    void finish(QImage image);
    quint64 m_generation = 0, m_runningGeneration = 0;
    bool m_running = false;
    std::optional<Job> m_pending;
#if !defined(Q_OS_WASM)
    QFutureWatcher<QImage> *m_watcher;
#endif
};
