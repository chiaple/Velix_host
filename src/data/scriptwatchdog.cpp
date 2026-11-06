#include "data/scriptwatchdog.h"

#include <QJSEngine>
#include <QObject>

ScriptWatchdog::~ScriptWatchdog()
{
    { QMutexLocker lock(&m_mutex); m_stopping = true; m_changed.wakeAll(); }
    wait();
}

bool ScriptWatchdog::execute(QJSEngine *engine, const std::function<void()> &operation, QString &error)
{
#ifdef Q_OS_WASM
    // 单线程网页版没有独立看门狗，不能假装具有超时保护。
    Q_UNUSED(engine);
    Q_UNUSED(operation);
    error = QObject::tr("网页版暂不支持受保护的 function 脚本，请使用桌面版");
    return false;
#else
    {
        QMutexLocker lock(&m_mutex);
        if (!isRunning())
            start();
        engine->setInterrupted(false);
        m_engine = engine;
        m_deadline = QDeadlineTimer(timeoutMs());
        ++m_generation;
        m_changed.wakeAll();
    }
    operation();
    QMutexLocker lock(&m_mutex);
    // 持锁撤销监控后引擎才可以销毁，防止看门狗碰到已经释放的指针。
    m_engine = nullptr;
    ++m_generation;
    m_changed.wakeAll();
    if (engine->isInterrupted())
        error = QObject::tr("脚本执行超过 %1 ms，已暂停；请检查死循环或减少计算量").arg(timeoutMs());
    return error.isEmpty();
#endif
}

namespace {
std::atomic<int> g_timeoutMs{ScriptWatchdog::kDefaultTimeoutMs};
}

int ScriptWatchdog::timeoutMs()
{
    return g_timeoutMs.load();
}

void ScriptWatchdog::setTimeoutMs(int ms)
{
    g_timeoutMs.store(qMax(1, ms));
}

void ScriptWatchdog::run()
{
    QMutexLocker lock(&m_mutex);
    while (!m_stopping) {
        if (!m_engine) {
            m_changed.wait(&m_mutex);
            continue;
        }
        const quint64 generation = m_generation;
        if (!m_changed.wait(&m_mutex, m_deadline) && m_engine && generation == m_generation) {
            m_engine->setInterrupted(true);
            m_engine = nullptr;
        }
    }
}

QString scriptErrorText(const QJSValue &value)
{
    const int line = value.property(QStringLiteral("lineNumber")).toInt();
    QString message = value.toString();
    if (message.isEmpty())
        message = QObject::tr("脚本抛出空异常");
    return line > 0 ? QObject::tr("第 %1 行：%2").arg(line).arg(message) : message;
}
