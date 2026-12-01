#include "ui/logsettings.h"

#include <QDir>
#include <QSettings>
#include <QStandardPaths>

namespace LogSettings {

namespace {
const char kFolderKey[] = "logs/folder";
const char kTrafficKey[] = "logs/traffic";
const char kReportsKey[] = "logs/flowReports";

template <typename T>
void store(const char *key, const T &value, const T &current)
{
    if (value == current)
        return;
    QSettings().setValue(QLatin1String(key), value);
    emit notifier()->changed();
}
}  // namespace

QString defaultFolder()
{
    QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (documents.isEmpty())
        documents = QDir::homePath();
    return QDir(documents).filePath(QStringLiteral("Velix/logs"));
}

QString folder()
{
    const QString saved = QSettings().value(QLatin1String(kFolderKey)).toString();
    return saved.isEmpty() ? defaultFolder() : saved;
}

void setFolder(const QString &value)
{
    store(kFolderKey, value == defaultFolder() ? QString() : value,
          QSettings().value(QLatin1String(kFolderKey)).toString());
}

bool saveTraffic()
{
    return QSettings().value(QLatin1String(kTrafficKey), false).toBool();
}

void setSaveTraffic(bool on)
{
    store(kTrafficKey, on, saveTraffic());
}

bool saveFlowReports()
{
    return QSettings().value(QLatin1String(kReportsKey), true).toBool();
}

void setSaveFlowReports(bool on)
{
    store(kReportsKey, on, saveFlowReports());
}

QString trafficFolder()
{
    return QDir(folder()).filePath(QStringLiteral("收发记录"));
}

QString flowReportFolder()
{
    return QDir(folder()).filePath(QStringLiteral("流程报告"));
}

QString appLogFolder()
{
    return QDir(folder()).filePath(QStringLiteral("运行日志"));
}

QString recordFolder()
{
    return QDir(folder()).filePath(QStringLiteral("测试记录"));
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

}  // namespace LogSettings
