#pragma once

#include <QString>
#include <QObject>
#include <QDateTime>
#include <QList>

// 软件自己的运行日志：程序里所有 qInfo / qWarning / qCritical(包括 Qt 自己报的警告)都写进
// <目录>/运行日志_2026-11-10.log，每行马上写盘(程序崩溃前最后几行也留得住)，原来的输出(终端)照旧。
// 只留最近 keepDays 天。用户那边复现不了的问题，让用户把这个文件发过来看
namespace AppLog {

struct Entry { quint64 sequence; QDateTime time; QString text; };
class Notifier : public QObject
{
    Q_OBJECT
signals:
    void appended(quint64 sequence, const QDateTime &time, const QString &text);
};
Notifier *notifier();
QList<Entry> recentEntries();

// 装上(main 里尽早调)；再调一次就是换目录。返回这次删掉了几个旧文件
int install(const QString &directory, int keepDays);
void setDirectory(const QString &directory);
void close();
QString currentPath();  // 现在写的是哪个文件

}  // namespace AppLog
