#include "data/logfile.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

LogFile::LogFile(const QString &prefix, qint64 maxBytes)
    : m_prefix(prefix)
    , m_maxBytes(qMax<qint64>(1024, maxBytes))
{
}

LogFile::~LogFile()
{
    close();
}

void LogFile::setDirectory(const QString &directory)
{
    QMutexLocker lock(&m_mutex);
    if (directory == m_directory)
        return;
    if (m_file.isOpen())
        m_file.close();
    m_directory = directory;
    m_day = QDate();
}

QString LogFile::directory() const
{
    QMutexLocker lock(&m_mutex);
    return m_directory;
}

void LogFile::setMaxBytes(qint64 maxBytes)
{
    QMutexLocker lock(&m_mutex);
    m_maxBytes = qMax<qint64>(1024, maxBytes);
}

QString LogFile::pathFor(const QDate &day, int part) const
{
    const QString base = QStringLiteral("%1_%2").arg(m_prefix, day.toString(QStringLiteral("yyyy-MM-dd")));
    return QDir(m_directory).filePath(part <= 1 ? base + QStringLiteral(".log")
                                                : QStringLiteral("%1_%2.log").arg(base).arg(part));
}

bool LogFile::openFor(const QDate &day)
{
    if (m_file.isOpen() && day == m_day && m_file.size() < m_maxBytes)
        return true;
    if (m_file.isOpen())
        m_file.close();
    if (m_directory.isEmpty()) {
        m_error = QObject::tr("没有设置日志文件夹");
        return false;
    }
    if (!QDir().mkpath(m_directory)) {
        m_error = QObject::tr("建不了文件夹 %1").arg(m_directory);
        return false;
    }
    // 换了一天从第 1 个文件开始；同一天接着往后找第一个没写满的(重启程序后接着写同一个文件)
    if (day != m_day)
        m_part = 1;
    m_day = day;
    while (QFileInfo(pathFor(day, m_part)).size() >= m_maxBytes)
        ++m_part;
    m_file.setFileName(pathFor(day, m_part));
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        m_error = QObject::tr("打不开 %1：%2").arg(m_file.fileName(), m_file.errorString());
        return false;
    }
    m_error.clear();
    return true;
}

bool LogFile::append(const QString &text, const QDateTime &when)
{
    QMutexLocker lock(&m_mutex);
    if (!openFor(when.date()))
        return false;
    // 文字里自带的换行拆成几行写，每行都带时间，文件里一行一条
    QString body = text;
    body.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QString stamp = when.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    QByteArray bytes;
    for (const QString &line : body.split(QLatin1Char('\n')))
        bytes += (stamp + QLatin1Char(' ') + line + QLatin1Char('\n')).toUtf8();
    if (m_file.write(bytes) != bytes.size()) {
        m_error = QObject::tr("写 %1 失败：%2").arg(m_file.fileName(), m_file.errorString());
        return false;
    }
    return true;
}

void LogFile::flush()
{
    QMutexLocker lock(&m_mutex);
    if (m_file.isOpen())
        m_file.flush();
}

void LogFile::close()
{
    QMutexLocker lock(&m_mutex);
    if (m_file.isOpen())
        m_file.close();
    m_day = QDate();
}

QString LogFile::currentPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_file.isOpen() ? m_file.fileName() : QString();
}

QString LogFile::lastError() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

int LogFile::removeOlderThan(const QString &directory, const QString &prefix, int keepDays, const QDate &today)
{
    const QDir dir(directory);
    if (!dir.exists())
        return 0;
    const QRegularExpression name(QStringLiteral("^%1_(\\d{4}-\\d{2}-\\d{2})(_\\d+)?\\.log$")
                                      .arg(QRegularExpression::escape(prefix)));
    const QDate oldest = today.addDays(-qMax(0, keepDays - 1));  // 保留 7 天 = 今天和前 6 天
    int removed = 0;
    for (const QString &file : dir.entryList({prefix + QStringLiteral("_*.log")}, QDir::Files)) {
        const QRegularExpressionMatch match = name.match(file);
        if (!match.hasMatch())
            continue;
        const QDate day = QDate::fromString(match.captured(1), QStringLiteral("yyyy-MM-dd"));
        if (day.isValid() && day < oldest && QFile::remove(dir.filePath(file)))
            ++removed;
    }
    return removed;
}
