#include "data/remotefileops.h"

#include "comm/remotefs.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"

#include <QFileInfo>

RemoteFileOps::RemoteFileOps(FileStore *files, RemoteConnectionStore *connections, QObject *parent)
    : QObject(parent)
    , m_files(files)
    , m_connections(connections)
{
}

RemoteFs *RemoteFileOps::open(const QString &connectionId, QString *error)
{
    if (m_factory)
        return m_factory(connectionId, this);
    const auto connection = m_connections ? m_connections->find(connectionId) : std::nullopt;
    if (!connection) {
        *error = tr("所属的在线位置连接已删除");
        return nullptr;
    }
    RemoteFs *fs = RemoteFs::create(*connection, m_connections->password(connection->id), this);
    if (!fs) {
        *error = tr("暂不支持此类型的在线位置连接");
        return nullptr;
    }
    connect(fs, &RemoteFs::credentialsChanged, m_connections,
            [store = m_connections, cid = connection->id](const QString &secret) { store->updatePassword(cid, secret); });
    return fs;
}

void RemoteFileOps::finish(const QString &fileId)
{
    if (RemoteFs *fs = m_jobs.take(fileId))
        fs->deleteLater();
    emit busyChanged(fileId);
}

void RemoteFileOps::upload(const QString &fileId, Done done)
{
    const int index = m_files ? m_files->indexOf(fileId) : -1;
    if (index < 0) {
        done(tr("文件区中没有此文件"));
        return;
    }
    if (busy(fileId)) {
        done(tr("此文件正在上传或下载"));
        return;
    }
    const FileEntry entry = m_files->at(index);
    const RemoteRef ref = RemoteRef::parse(entry.remote);
    if (!ref.isValid()) {
        done(tr("「%1」不是在线文件").arg(entry.name));
        return;
    }
    const QFileInfo source(entry.path);
    if (!source.isFile()) {
        done(tr("「%1」在本机没有副本").arg(entry.name));
        return;
    }
    QString error;
    RemoteFs *fs = open(ref.connectionId, &error);
    if (!fs) {
        done(error);
        return;
    }
    const qint64 uploadedAt = source.lastModified().toMSecsSinceEpoch();
    m_jobs.insert(fileId, fs);
    emit busyChanged(fileId);
    connect(fs, &RemoteFs::uploaded, this, [this, fileId, entry, uploadedAt, done](const QString &, const QString &error) {
        const int at = m_files->indexOf(fileId);
        if (error.isEmpty() && at >= 0 && m_files->at(at).path == entry.path && m_files->at(at).remote == entry.remote) {
            FileEntry saved = m_files->at(at);
            saved.remoteGone = false;
            // 上传过程中又保存了文件时，用上传开始的时间作基准，保留新的本机修改。
            saved.savedAt = uploadedAt;
            m_files->update(at, saved);
        }
        finish(fileId);
        done(error);
    });
    fs->upload(entry.path, ref.path);
}

void RemoteFileOps::download(const QString &fileId, Done done)
{
    const int index = m_files ? m_files->indexOf(fileId) : -1;
    if (index < 0) {
        done(tr("文件区中没有此文件"));
        return;
    }
    if (busy(fileId)) {
        done(tr("此文件正在上传或下载"));
        return;
    }
    const FileEntry entry = m_files->at(index);
    const RemoteRef ref = RemoteRef::parse(entry.remote);
    if (!ref.isValid()) {
        done(tr("「%1」不是在线文件").arg(entry.name));
        return;
    }
    QString error;
    RemoteFs *fs = open(ref.connectionId, &error);
    if (!fs) {
        done(error);
        return;
    }
    m_jobs.insert(fileId, fs);
    emit busyChanged(fileId);
    m_files->setProgress(fileId, {});
    connect(fs, &RemoteFs::downloadProgress, this, [this, fileId](const QString &, qint64 received, qint64 total) {
        FileStore::Progress progress = m_files->progress(fileId);
        progress.received = received;
        progress.total = total;
        m_files->setProgress(fileId, progress);
    });
    connect(fs, &RemoteFs::downloaded, this, [this, fileId, done](const QString &, const QString &localFile, const QString &error) {
        finish(fileId);
        m_files->clearProgress(fileId);
        const int at = m_files->indexOf(fileId);
        if (error.isEmpty() && at >= 0) {
            FileEntry saved = m_files->at(at);
            saved.path = localFile;
            saved.markSaved();
            saved.remoteGone = false;
            m_files->update(at, saved);
            m_files->setSyncState(fileId, FileEntry::SyncState::Idle);
        }
        done(error);
    });
    fs->download(ref.path, RemoteConnectionStore::cachePath(ref));
}

void RemoteFileOps::uploadFile(const QString &localFile, const QString &remoteDir, Done done)
{
    const RemoteRef dir = RemoteRef::parse(remoteDir);
    if (!dir.isValid()) {
        done(tr("目标不是在线文件夹"));
        return;
    }
    if (!QFileInfo(localFile).isFile()) {
        done(tr("电脑上找不到文件「%1」").arg(localFile));
        return;
    }
    if (busy(localFile)) {
        done(tr("此文件正在上传"));
        return;
    }
    QString error;
    RemoteFs *fs = open(dir.connectionId, &error);
    if (!fs) {
        done(error);
        return;
    }
    m_jobs.insert(localFile, fs);
    connect(fs, &RemoteFs::uploaded, this, [this, localFile, done](const QString &, const QString &error) {
        finish(localFile);
        done(error);
    });
    QString target = dir.path;
    if (!target.endsWith(QLatin1Char('/')))
        target += QLatin1Char('/');
    fs->upload(localFile, target + QFileInfo(localFile).fileName());
}

void RemoteFileOps::change(const QString &refText, const std::function<void(RemoteFs *, const QString &)> &start, Done done)
{
    const RemoteRef ref = RemoteRef::parse(refText);
    if (!ref.isValid()) {
        done(tr("目标不在在线文件夹中"));
        return;
    }
    if (busy(refText)) {
        done(tr("正在处理此在线位置，请稍后再试"));
        return;
    }
    QString error;
    RemoteFs *fs = open(ref.connectionId, &error);
    if (!fs) {
        done(error);
        return;
    }
    m_jobs.insert(refText, fs);
    connect(fs, &RemoteFs::changed, this, [this, refText, done](const QString &, const QString &error) {
        finish(refText);
        done(error);
    });
    start(fs, ref.path);
}

void RemoteFileOps::makeDir(const QString &ref, Done done)
{
    change(ref, [](RemoteFs *fs, const QString &path) { fs->makeDir(path); }, std::move(done));
}

void RemoteFileOps::removeRemote(const QString &ref, bool isDir, Done done)
{
    change(ref, [isDir](RemoteFs *fs, const QString &path) { fs->remove(path, isDir); }, std::move(done));
}

void RemoteFileOps::renameRemote(const QString &ref, const QString &newPath, bool isDir, Done done)
{
    change(ref, [newPath, isDir](RemoteFs *fs, const QString &path) { fs->rename(path, newPath, isDir); }, std::move(done));
}

void RemoteFileOps::cancelAll()
{
    const QStringList ids = m_jobs.keys();
    for (const QString &id : ids) {
        if (RemoteFs *fs = m_jobs.value(id))
            fs->cancel();
        finish(id);
    }
}
