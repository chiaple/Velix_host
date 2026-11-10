#pragma once

#include <QDateTime>
#include <QFile>
#include <QMutex>
#include <QString>

// 往文本文件里一行行追加日志，自动分文件：
//   - 按天：<目录>/<前缀>_2026-11-10.log，过了零点自动换新文件
//   - 按大小：一个文件超过 maxBytes 就另起 <前缀>_2026-11-10_2.log、_3.log……
// 每行前面加日期时间(到毫秒)。UTF-8，换行统一写 \n。
// 线程安全(运行日志会从别的线程写进来)。不依赖界面，收发记录、运行日志都用它
class LogFile
{
public:
    explicit LogFile(const QString &prefix, qint64 maxBytes = 50LL * 1024 * 1024);
    ~LogFile();

    // 换目录：关掉现在的文件，下次写的时候在新目录里开(目录不存在会建)
    void setDirectory(const QString &directory);
    QString directory() const;
    void setMaxBytes(qint64 maxBytes);

    // 写一行：「2026-11-10 12:00:00.123 <text>」。写不进去返回 false，原因在 lastError()
    bool append(const QString &text, const QDateTime &when = QDateTime::currentDateTime());
    // 把缓冲的内容写到磁盘(收发记录量大，不每行都写盘，由外面定时调)
    void flush();
    void close();

    QString currentPath() const;  // 现在写的是哪个文件(还没写过是空的)
    QString lastError() const;

    // 删掉目录里这个前缀、比 keepDays 天更早的日志文件(按文件名里的日期算)。返回删了几个
    static int removeOlderThan(const QString &directory, const QString &prefix, int keepDays,
                               const QDate &today = QDate::currentDate());

private:
    bool openFor(const QDate &day);  // 打开这一天该写的文件(要锁着 m_mutex 调)
    QString pathFor(const QDate &day, int part) const;

    mutable QMutex m_mutex;
    QString m_prefix;
    QString m_directory;
    qint64 m_maxBytes;
    QFile m_file;
    QDate m_day;
    int m_part = 1;
    QString m_error;
};
