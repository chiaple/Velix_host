#include "data/applog.h"

#include <QtGlobal>

#include "data/logfile.h"

namespace AppLog {

namespace {

LogFile &file()
{
    static LogFile instance(QStringLiteral("运行日志"), 20LL * 1024 * 1024);
    return instance;
}

QtMessageHandler g_previous = nullptr;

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
    file().append(QStringLiteral("[%1] %2").arg(QString::fromUtf8(level), message));
    file().flush();  // 运行日志量小：每行都写盘，崩溃前的也留得住
    if (g_previous)
        g_previous(type, context, message);  // 原来的输出(终端、调试器)照旧
}

}  // namespace

int install(const QString &directory, int keepDays)
{
    const int removed = LogFile::removeOlderThan(directory, QStringLiteral("运行日志"), keepDays);
    file().setDirectory(directory);
    static bool installed = false;
    if (!installed) {
        installed = true;
        g_previous = qInstallMessageHandler(handler);
    }
    return removed;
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
