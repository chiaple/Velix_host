#include "data/commandloop.h"

#include <QTimer>

#include "data/commandstore.h"

CommandLoop::CommandLoop(CommandStore *store, QObject *parent)
    : QObject(parent)
    , m_store(store)
{
    connect(m_store, &CommandStore::changed, this, &CommandLoop::storeChanged);
}

void CommandLoop::start(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0 || isRunning(id))
        return;

    auto *timer = new QTimer(this);
    // PreciseTimer：尽量准时。默认的 CoarseTimer 允许差 5%，间隔 1 秒时可能差 50 ms
    timer->setTimerType(Qt::PreciseTimer);
    timer->setInterval(qMax(Command::kMinIntervalMs, m_store->at(index).intervalMs));
    // lambda 里抓的是 id 的一份拷贝，定时器每次到点都知道是哪条指令
    connect(timer, &QTimer::timeout, this, [this, id] { emit triggered(id); });
    m_timers.insert(id, timer);
    timer->start();
    emit runningChanged();
    emit triggered(id);  // 开始时马上发一次，不用先等一个间隔
}

void CommandLoop::stop(const QString &id)
{
    QTimer *timer = m_timers.take(id);  // take：从表里拿出来并删掉这一项
    if (!timer)
        return;
    timer->stop();
    // deleteLater：可能正是这个定时器的 timeout 里(发送失败)调的 stop，等这次处理完再删
    timer->deleteLater();
    emit runningChanged();
}

void CommandLoop::stopAll()
{
    if (m_timers.isEmpty())
        return;
    const QList<QString> ids = m_timers.keys();
    for (const QString &id : ids) {
        QTimer *timer = m_timers.take(id);
        timer->stop();
        timer->deleteLater();
    }
    emit runningChanged();
}

void CommandLoop::storeChanged()
{
    // 先把要停的记下来再停：一边遍历 QHash 一边删里面的项会出错
    QList<QString> removed;
    for (auto it = m_timers.cbegin(); it != m_timers.cend(); ++it) {
        const int index = m_store->indexOf(it.key());
        if (index < 0) {
            removed.append(it.key());
            continue;
        }
        const int interval = qMax(Command::kMinIntervalMs, m_store->at(index).intervalMs);
        if (it.value()->interval() != interval)
            it.value()->setInterval(interval);  // 正在跑的定时器改间隔，下一次就按新的
    }
    for (const QString &id : std::as_const(removed))
        stop(id);
}
