#include "data/applog.h"

#include <QtGlobal>
#include <QMutex>
#include <QMutexLocker>

#include "data/logfile.h"

namespace AppLog {

namespace {

LogFile &file()
{
    static LogFile instance(QStringLiteral("运行日志"), 20LL * 1024 * 1024);
    return instance;
}

QtMessageHandler g_previous = nullptr;
struct History { QMutex mutex; QList<Entry> entries; quint64 sequence = 0; };
History &historyState() { static auto *state = new History; return *state; }

void handler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    const char *level = "信息";
    switch (type) {
    case QtDebugMsg: level = "调试"; break;
    case QtInfoMsg: level = "信息"; break;
    case QtWarningMsg: level = "警告"; break;
    case QtCriticalMsg: level = "错误"; break;
    case QtFatalMsg: level = "严重"; break;
    }
    const QString text = QStringLiteral("[%1] %2").arg(QString::fromUtf8(level), message);
    const QDateTime time = QDateTime::currentDateTime();
    quint64 id;
    {
        auto &state = historyState();
        QMutexLocker lock(&state.mutex);
        id = ++state.sequence;
        state.entries.append({id, time, text});
        while (state.entries.size() > 400) state.entries.removeFirst();
    }
    file().append(text, time);
    file().flush();  // 运行日志量小：每行都写盘，崩溃前的也留得住
    emit notifier()->appended(id, time, text);
    if (g_previous)
        g_previous(type, context, message);  // 原来的输出(终端、调试器)照旧
}

}  // namespace

int install(const QString &directory, int keepDays)
{
    notifier(); // 在主线程初始化；日志可从任意线程发出。
    const int removed = LogFile::removeOlderThan(directory, QStringLiteral("运行日志"), keepDays);
    file().setDirectory(directory);
    static bool installed = false;
    if (!installed) {
        installed = true;
        g_previous = qInstallMessageHandler(handler);
    }
    return removed;
}

Notifier *notifier()
{
    // 避免退出阶段的日志访问已析构的通知对象。
    static auto *instance = new Notifier;
    return instance;
}
QList<Entry> recentEntries()
{
    auto &state = historyState();
    QMutexLocker lock(&state.mutex);
    return state.entries;
}

void setDirectory(const QString &directory)
{
    file().setDirectory(directory);
}

QString currentPath()
{
    return file().currentPath();
}

}  // namespace AppLog
