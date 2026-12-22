#include "data/userdirectory.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QUuid>

#include "data/filestore.h"

namespace UserDirectory {

namespace {

constexpr char kUserDirKey[] = "storage/userDirectory";

Qt::CaseSensitivity pathCaseSensitivity()
{
#ifdef Q_OS_WIN
    return Qt::CaseInsensitive;
#else
    return Qt::CaseSensitive;
#endif
}

QString normalizePath(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    return QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());
}

bool samePath(const QString &a, const QString &b)
{
    return QDir::cleanPath(a).compare(QDir::cleanPath(b), pathCaseSensitivity()) == 0;
}

bool isSubPath(const QString &parent, const QString &candidate)
{
    const QString p = QDir::cleanPath(parent);
    const QString c = QDir::cleanPath(candidate);
    if (p.isEmpty() || c.isEmpty())
        return false;
    const QString prefix = p.endsWith(QLatin1Char('/')) ? p : p + QLatin1Char('/');
    return c.startsWith(prefix, pathCaseSensitivity());
}

int countFiles(const QString &dirPath)
{
    int total = 0;
    QDirIterator it(dirPath, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++total;
    }
    return total;
}

void moveDirectoryContents(const QString &src, const QString &dst, int *filesMoved, QStringList *errors)
{
    const QString srcAbs = normalizePath(src);
    const QString dstAbs = normalizePath(dst);
    if (srcAbs.isEmpty() || dstAbs.isEmpty() || samePath(srcAbs, dstAbs))
        return;
    if (!QDir(srcAbs).exists())
        return;
    if (isSubPath(srcAbs, dstAbs)) {
        errors->append(QObject::tr("目标目录 %1 位于源目录 %2 内，已跳过迁移").arg(dstAbs, srcAbs));
        return;
    }

    // 目标目录还不存在时优先整目录原子重命名（同盘瞬间完成）
    if (!QFileInfo::exists(dstAbs)) {
        if (QDir().mkpath(QFileInfo(dstAbs).absolutePath()) && QDir().rename(srcAbs, dstAbs)) {
            *filesMoved += countFiles(dstAbs);
            return;
        }
    }

    if (!QDir().mkpath(dstAbs)) {
        errors->append(QObject::tr("无法创建目录 %1").arg(dstAbs));
        return;
    }

    const QDir srcDir(srcAbs);
    const QDir dstDir(dstAbs);
    const QFileInfoList entries = srcDir.entryInfoList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QFileInfo &entry : entries) {
        const QString target = dstDir.filePath(entry.fileName());
        if (entry.isDir() && !entry.isSymLink()) {
            moveDirectoryContents(entry.absoluteFilePath(), target, filesMoved, errors);
            continue;
        }
        // 目标已有同名文件时不覆盖，保留目标目录中的已有内容
        if (QFileInfo::exists(target))
            continue;
        if (QFile::rename(entry.absoluteFilePath(), target)) {
            ++(*filesMoved);
        } else if (QFile::copy(entry.absoluteFilePath(), target)) {
            QFile::remove(entry.absoluteFilePath());
            ++(*filesMoved);
        } else {
            errors->append(QObject::tr("无法迁移 %1").arg(entry.absoluteFilePath()));
        }
    }

    // 源目录已空时清理掉
    if (QDir(srcAbs).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty())
        QDir().rmdir(srcAbs);
}

QString defaultDocumentsLogsDir()
{
    QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (documents.isEmpty())
        documents = QDir::homePath();
    return QDir(documents).filePath(QStringLiteral("Velix/logs"));
}

}  // namespace

QString path()
{
    return normalizePath(QSettings().value(QLatin1String(kUserDirKey)).toString());
}

bool isCustom()
{
    return !path().isEmpty();
}

void setPath(const QString &dir)
{
    const QString normalized = normalizePath(dir);
    if (samePath(normalized, path()))
        return;
    if (normalized.isEmpty())
        QSettings().remove(QLatin1String(kUserDirKey));
    else
        QSettings().setValue(QLatin1String(kUserDirKey), normalized);
    emit notifier()->changed();
}

bool canUseDirectory(const QString &dir, QString *error)
{
    const QString normalized = normalizePath(dir);
    if (normalized.isEmpty())
        return true;
    const QFileInfo info(normalized);
    if (info.exists() && !info.isDir()) {
        if (error)
            *error = QObject::tr("所选路径不是文件夹：%1").arg(QDir::toNativeSeparators(normalized));
        return false;
    }
    if (!QDir().mkpath(normalized)) {
        if (error)
            *error = QObject::tr("无法创建文件夹：%1").arg(QDir::toNativeSeparators(normalized));
        return false;
    }
    const QString probe = QDir(normalized).filePath(
        QStringLiteral(".velix-write-check-%1.tmp").arg(QUuid::createUuid().toString(QUuid::Id128)));
    QFile file(probe);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QObject::tr("文件夹不可写（%1）：%2")
                         .arg(file.errorString(), QDir::toNativeSeparators(normalized));
        return false;
    }
    file.close();
    QFile::remove(probe);
    return true;
}

Paths pathsFor(const QString &baseDir)
{
    const QString normalized = normalizePath(baseDir);
    if (!normalized.isEmpty()) {
        const QDir root(normalized);
        return {
            root.filePath(QStringLiteral("remote-cache")),
            root.filePath(QStringLiteral("thumbnails")),
            root.filePath(QStringLiteral("captures")),
            root.filePath(QStringLiteral("ai/conversations")),
            root.filePath(QStringLiteral("ai/downloads")),
            root.filePath(QStringLiteral("ai/workspace")),
            root.filePath(QStringLiteral("logs")),
            normalized,
        };
    }
    const QDir appData(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    const QDir appLocalData(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    const QDir cache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    return {
        appLocalData.filePath(QStringLiteral("remote-cache")),
        cache.filePath(QStringLiteral("thumbnails")),
        appData.filePath(QStringLiteral("captures")),
        appData.filePath(QStringLiteral("ai/conversations")),
        appData.filePath(QStringLiteral("ai-downloads")),
        appData.filePath(QStringLiteral("ai-workspace")),
        defaultDocumentsLogsDir(),
        QDir::homePath(),
    };
}

Paths currentPaths()
{
    return pathsFor(path());
}

QString remoteCacheDir() { return currentPaths().remoteCache; }
QString thumbnailsDir() { return currentPaths().thumbnails; }
QString capturesDir() { return currentPaths().captures; }
QString aiConversationsDir() { return currentPaths().aiConversations; }
QString aiDownloadsDir() { return currentPaths().aiDownloads; }
QString aiWorkspaceDir() { return currentPaths().aiWorkspace; }
QString defaultLogsDir() { return currentPaths().defaultLogs; }
QString defaultExportsDir() { return currentPaths().defaultExports; }

MigrationResult migrate(const QString &oldBase, const QString &newBase, FileStore *files,
                        bool includeLogs, const std::function<void()> &beforeMoveLogs)
{
    MigrationResult result;
    const Paths from = pathsFor(oldBase);
    const Paths to = pathsFor(newBase);

    moveDirectoryContents(from.remoteCache, to.remoteCache, &result.filesMoved, &result.errors);
    moveDirectoryContents(from.thumbnails, to.thumbnails, &result.filesMoved, &result.errors);
    moveDirectoryContents(from.captures, to.captures, &result.filesMoved, &result.errors);
    moveDirectoryContents(from.aiConversations, to.aiConversations, &result.filesMoved, &result.errors);
    moveDirectoryContents(from.aiDownloads, to.aiDownloads, &result.filesMoved, &result.errors);
    moveDirectoryContents(from.aiWorkspace, to.aiWorkspace, &result.filesMoved, &result.errors);
    if (includeLogs && !samePath(from.defaultLogs, to.defaultLogs)) {
        if (beforeMoveLogs)
            beforeMoveLogs();
        moveDirectoryContents(from.defaultLogs, to.defaultLogs, &result.filesMoved, &result.errors);
    }
    if (files)
        result.remoteEntriesUpdated = files->rebaseRemoteCachePaths(from.remoteCache, to.remoteCache);
    return result;
}

Notifier *notifier()
{
    static Notifier instance;
    return &instance;
}

}  // namespace UserDirectory
