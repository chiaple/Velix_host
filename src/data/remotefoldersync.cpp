#include "data/remotefoldersync.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <QPointer>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>

#include "data/filestore.h"
#include "data/remoteconnections.h"

RemoteFolderSync::RemoteFolderSync(RemoteFs *fs, const QString &rootPath, QObject *parent)
    : QObject(parent), m_fs(fs), m_root(rootPath)
{
    if (m_root.size() > 1 && m_root.endsWith(QLatin1Char('/')))
        m_root.chop(1);
    connect(m_fs, &RemoteFs::listed, this, &RemoteFolderSync::onListed);
    // 列一个文件夹太久没回音：当作连不上，报错结束(不然标题上一直「正在读取…」)
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    m_timeout->setInterval(kListTimeoutMs);
    connect(m_timeout, &QTimer::timeout, this, [this] {
        if (!m_running)
            return;
        const QString path = m_current;
        m_running = false;
        m_pending.clear();
        m_current.clear();
        m_fs->cancel();
        emit finished(m_files, tr("%1：连接超时，在线位置 %2 秒内没有响应(可能已关闭或网络已断开)")
                                   .arg(path).arg(kListTimeoutMs / 1000),
                      false);
    });
}

void RemoteFolderSync::start()
{
    m_files.clear();
    m_folders = 0;
    m_pending = {m_root};
    m_running = true;
    listNext();
}

void RemoteFolderSync::setListTimeout(int ms)
{
    m_timeout->setInterval(ms);
}

void RemoteFolderSync::cancel()
{
    m_timeout->stop();
    m_running = false;
    m_pending.clear();
    m_current.clear();
    if (m_fs)
        m_fs->cancel();
}

bool RemoteFolderSync::isHidden(const QString &name)
{
    return name.startsWith(QLatin1Char('.'));
}

void RemoteFolderSync::listNext()
{
    if (!m_running)
        return;
    if (m_pending.isEmpty()) {
        m_running = false;
        emit finished(m_files, QString(), false);
        return;
    }
    m_current = m_pending.takeFirst();
    m_timeout->start();
    m_fs->list(m_current);
}

// 文件夹深度：rootPath 自己是 0
static int depthBelow(const QString &root, const QString &path)
{
    const QString rest = path.mid(root.size());
    return int(rest.count(QLatin1Char('/')));
}

void RemoteFolderSync::onListed(const QString &path, const QList<RemoteItem> &items, const QString &error)
{
    if (!m_running || path != m_current)
        return;  // 别人(同一个连接上浏览)列的，不是这次要的
    m_timeout->stop();
    m_current.clear();
    if (!error.isEmpty()) {
        m_running = false;
        m_pending.clear();
        emit finished(m_files, tr("%1：%2").arg(path, error), false);
        return;
    }
    ++m_folders;
    for (const RemoteItem &item : items) {
        if (isHidden(item.name))
            continue;
        if (item.isDir) {
            if (!m_recursive)
                m_files.append(item);  // 实时模式：子文件夹也交出去，展开时再读
            else if (depthBelow(m_root, item.path) <= kMaxDepth)
                m_pending.append(item.path);
            continue;
        }
        m_files.append(item);
        if (m_files.size() >= kMaxFiles) {
            m_running = false;
            m_pending.clear();
            emit finished(m_files, QString(), true);
            return;
        }
    }
    emit progress(m_folders, int(m_files.size()));
    listNext();
}

static FileStore::FileStat statOfItem(const RemoteItem &item)
{
    return {item.size, item.modified.isValid() ? item.modified.toMSecsSinceEpoch() : 0, 0};
}

int RemoteFolderSync::apply(FileStore *store, const QString &folder, const QString &connectionId,
                            const QString &rootPath, const QList<RemoteItem> &files, bool *statsChanged)
{
    QString root = rootPath;
    if (root.size() > 1 && root.endsWith(QLatin1Char('/')))
        root.chop(1);
    const QString prefix = root == QLatin1String("/") ? root : root + QLatin1Char('/');
    QSet<QString> existing;
    for (int i = 0; i < store->count(); ++i)
        if (!store->at(i).remote.isEmpty())
            existing.insert(store->at(i).remote);
    QList<FileEntry> added;
    bool metadataChanged = false;
    for (const RemoteItem &item : files) {
        if (item.isDir || !item.path.startsWith(prefix))
            continue;
        const RemoteRef ref{connectionId, item.path};
        const QString remote = ref.toString();
        if (remote.isEmpty())
            continue;
        if (store->rememberStat(remote, statOfItem(item)))
            metadataChanged = true;
        if (existing.contains(remote))
            continue;
        existing.insert(remote);
        // 在线的子文件夹 → 文件区的子文件夹：/Data/视频/2024/a.mp4 放进「<folder>/2024」
        QStringList parts = item.path.mid(prefix.size()).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        parts.removeLast();
        QString target = folder;
        for (const QString &part : std::as_const(parts))
            target = target.isEmpty() ? part : target + QLatin1Char('/') + part;
        FileEntry entry;
        entry.path = RemoteConnectionStore::cachePath(ref);  // 以后「保存到本机」下载到这里
        entry.name = QFileInfo(item.name).completeBaseName();
        if (entry.name.isEmpty())
            entry.name = item.name;
        entry.remote = remote;
        entry.folder = target;
        added.append(entry);
    }
    store->addMany(added);
    if (statsChanged)
        *statsChanged = metadataChanged;
    if (added.isEmpty() && metadataChanged)
        store->notifyListingChanged();
    return int(added.size());
}

// 在线路径的上一层：/a/b/c.mp4 → /a/b，/c.mp4 → /
static QString remoteParent(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : path.left(slash);
}

// 在线位置上改了名的文件：这一层消失的文件区条目，上次读到的大小、修改时间跟某个新出现的在线文件一样且只有它一个，
// 就把原来的记录(编号、标签、收藏)改指新的在线路径，本机副本跟着改名。读完把这次的大小、修改时间记下来
int RemoteFolderSync::followRenames(FileStore *store, const QString &folder, const QString &connectionId,
                                    const QString &root, const QList<RemoteItem> &files)
{
    QSet<QString> onlinePaths;
    for (const RemoteItem &item : files)
        onlinePaths.insert(item.path);
    QSet<QString> known;
    QList<int> gone;
    for (int i = 0; i < store->count(); ++i) {
        const RemoteRef ref = RemoteRef::parse(store->at(i).remote);
        if (!ref.isValid() || ref.connectionId != connectionId)
            continue;
        known.insert(ref.path);
        if (store->at(i).folder == folder && remoteParent(ref.path) == root && !onlinePaths.contains(ref.path)
            && !store->at(i).remoteGone)
            gone.append(i);
    }
    QList<RemoteItem> fresh;
    for (const RemoteItem &item : files)
        if (!item.isDir && !known.contains(item.path))
            fresh.append(item);
    int renamed = 0;
    QSet<QString> taken;
    for (int index : std::as_const(gone)) {
        FileEntry entry = store->at(index);
        const FileStore::FileStat before = store->statOf(entry.remote);
        QList<RemoteItem> candidates;
        for (const RemoteItem &item : std::as_const(fresh))
            if (!taken.contains(item.path) && before.sameAs(statOfItem(item)))
                candidates.append(item);
        if (candidates.size() != 1)
            continue;
        const RemoteItem &item = candidates.first();
        taken.insert(item.path);
        const RemoteRef newRef{connectionId, item.path};
        const QString oldFileName = RemoteRef::parse(entry.remote).path.section(QLatin1Char('/'), -1);
        entry.name = entry.name == oldFileName ? item.name : QFileInfo(item.name).completeBaseName();
        const QString oldCache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
        const QString newCache = RemoteConnectionStore::cachePath(newRef);
        if (QFileInfo(entry.path).absoluteFilePath() == QFileInfo(oldCache).absoluteFilePath()) {
            if (QFile::exists(oldCache)) {
                QDir().mkpath(QFileInfo(newCache).absolutePath());
                QFile::remove(newCache);
                QFile::rename(oldCache, newCache);
            }
            entry.path = newCache;
        }
        entry.remote = newRef.toString();
        store->update(index, entry);
        ++renamed;
    }
    return renamed;
}

RemoteFolderSync::LiveResult RemoteFolderSync::applyLive(FileStore *store, const QString &folder,
                                                         const QString &connectionId, const QString &rootPath,
                                                         const QList<RemoteItem> &items)
{
    LiveResult result;
    // 下面要建文件夹、加文件、删文件好几步，每步都发 changed 文件区就重建好几次：先挡住，最后只发一次
    const QStringList foldersBefore = store->folders();
    const int countBefore = store->count();
    QSignalBlocker blocker(store);
    bool remoteChanged = false;
    QString root = rootPath;
    if (root.size() > 1 && root.endsWith(QLatin1Char('/')))
        root.chop(1);
    QSet<QString> onlineFiles;  // 在线路径
    QSet<QString> onlineDirs;
    QList<RemoteItem> files;
    for (const RemoteItem &item : items) {
        if (isHidden(item.name) || remoteParent(item.path) != root)
            continue;
        if (item.isDir) {
            onlineDirs.insert(item.path);
            // 子文件夹：文件区里建同名的(已有就用它)，关联在线的那个文件夹，展开时再读
            QString sub = store->addFolder(item.name, folder);
            if (sub.isEmpty())
                sub = folder.isEmpty() ? item.name : folder + QLatin1Char('/') + item.name;
            const QString remote = RemoteRef{connectionId, item.path}.toString();
            if (store->folderRemote(sub) != remote) {
                store->setFolderRemote(sub, remote);
                remoteChanged = true;
            }
        } else {
            onlineFiles.insert(item.path);
            files.append(item);
        }
    }
    result.renamed = followRenames(store, folder, connectionId, root, files);
    bool statsChanged = false;
    result.added = apply(store, folder, connectionId, root, files, &statsChanged);
    for (int i = 0; i < store->count(); ++i) {  // 云端又有了(别人重新上传)：不再算「云端已删除」
        FileEntry entry = store->at(i);
        if (entry.remoteGone && onlineFiles.contains(RemoteRef::parse(entry.remote).path)
            && RemoteRef::parse(entry.remote).connectionId == connectionId) {
            entry.remoteGone = false;
            store->update(i, entry);
            remoteChanged = true;
        }
    }

    // 在线已经没有的：这一层的在线文件、关联着这一层子文件夹的文件区文件夹
    auto belongsHere = [&](const QString &remoteText, RemoteRef *out) {
        const RemoteRef ref = RemoteRef::parse(remoteText);
        if (!ref.isValid() || ref.connectionId != connectionId || remoteParent(ref.path) != root)
            return false;
        *out = ref;
        return true;
    };
    QStringList goneIds;
    for (int i = 0; i < store->count(); ++i) {
        const FileEntry &entry = store->at(i);
        RemoteRef ref;
        if (entry.folder == folder && belongsHere(entry.remote, &ref) && !onlineFiles.contains(ref.path))
            goneIds.append(entry.id);
    }
    QStringList goneFolders;
    for (const QString &sub : store->folders()) {
        RemoteRef ref;
        if (!sub.isEmpty() && FileStore::folderParent(sub) == folder && belongsHere(store->folderRemote(sub), &ref)
            && !onlineDirs.contains(ref.path))
            goneFolders.append(sub);
    }
    for (const QString &gone : std::as_const(goneFolders)) {
        // 里面的在线文件一起去掉；用户自己放进去的本机文件留着(删文件夹时挪到上一层)
        for (int i = 0; i < store->count(); ++i) {
            const FileEntry &entry = store->at(i);
            if ((entry.folder == gone || entry.folder.startsWith(gone + QLatin1Char('/'))) && !entry.remote.isEmpty())
                goneIds.append(entry.id);
        }
    }
    // 跟云端走：云端删了的，文件区条目和下载到本机的副本一起删。
    // 只有本机副本下载后被改过的留着(标「云端已删除」)，用户的改动不能悄悄没了
    QStringList removeIds;
    QStringList deleteCaches;
    for (const QString &id : std::as_const(goneIds)) {
        const int index = store->indexOf(id);
        if (index < 0 || removeIds.contains(id))
            continue;
        FileEntry entry = store->at(index);
        if (entry.remoteGone) {
            ++result.kept;  // 上次就留下了，等用户决定
            continue;
        }
        if (entry.localCopyModified()) {
            entry.remoteGone = true;
            store->update(index, entry);
            ++result.kept;
            continue;
        }
        removeIds.append(id);
        // 只删软件下载的(在缓存目录里)；关联的是用户自己的文件不动
        const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
        if (!cache.isEmpty() && QFileInfo(entry.path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath())
            deleteCaches.append(cache);
    }
    result.removed = int(removeIds.size());
    if (!removeIds.isEmpty())
        store->removeFiles(removeIds);
    for (const QString &cache : std::as_const(deleteCaches)) {
        bool stillUsed = false;  // 别的条目(同一个在线文件添加了两次)还指着它就不删
        for (int i = 0; i < store->count() && !stillUsed; ++i)
            stillUsed = QFileInfo(store->at(i).path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
        if (!stillUsed)
            QFile::remove(cache);
    }
    for (const QString &gone : std::as_const(goneFolders)) {
        // 先删最里层的，免得子文件夹被挪到上一层留下来
        QStringList nested;
        for (const QString &f : store->folders())
            if (f == gone || f.startsWith(gone + QLatin1Char('/')))
                nested.append(f);
        std::sort(nested.begin(), nested.end(), [](const QString &a, const QString &b) {
            return FileStore::folderDepth(a) > FileStore::folderDepth(b);
        });
        for (const QString &f : std::as_const(nested)) {
            // 里面还有留下的文件(本机改过的、用户自己放进去的)：文件夹留着、不再关联云端，文件不挪位置
            bool hasFiles = false;
            for (int i = 0; i < store->count() && !hasFiles; ++i)
                hasFiles = store->at(i).folder == f || store->at(i).folder.startsWith(f + QLatin1Char('/'));
            if (hasFiles) {
                store->setFolderRemote(f, QString());
                remoteChanged = true;
            } else {
                store->removeFolder(f);
            }
        }
    }
    blocker.unblock();
    if (result.added || result.removed || result.kept || result.renamed || remoteChanged || statsChanged
        || store->folders() != foldersBefore
        || store->count() != countBefore)
        store->notifyListingChanged();
    return result;
}

RemoteFolderSync *RemoteFolderSync::create(RemoteConnectionStore *connections, const RemoteRef &ref, FileStore *store,
                                           const QString &folder, QObject *parent, QString *error, bool live)
{
    const auto connection = connections->find(ref.connectionId);
    if (!connection) {
        *error = tr("在线文件夹所属的在线位置连接已删除");
        return nullptr;
    }
    RemoteFs *fs = RemoteFs::create(*connection, connections->password(connection->id), parent);
    if (!fs) {
        *error = tr("暂不支持此类型的连接");
        return nullptr;
    }
    connect(fs, &RemoteFs::credentialsChanged, connections,
            [connections, id = connection->id](const QString &secret) { connections->updatePassword(id, secret); });
    auto *sync = new RemoteFolderSync(fs, ref.path, fs);  // 跟着 fs 一起释放
    sync->setRecursive(!live);
    const QString connectionId = connection->id;
    const QString root = ref.path;
    const QString expectedRemote = ref.toString();
    QPointer<FileStore> target(store);
    connect(sync, &RemoteFolderSync::finished, sync,
            [sync, fs, target, folder, connectionId, root, expectedRemote, live](const QList<RemoteItem> &files,
                                                                                const QString &error, bool truncated) {
                int added = 0;
                // 子文件夹本身没有 folderRemote，要用 onlineFolderRef 拼出完整在线路径
                const bool stillBound = target && RemoteRef::parse(target->onlineFolderRef(folder)).toString() == expectedRemote;
                if (stillBound && live && error.isEmpty() && !truncated) {
                    const LiveResult result = applyLive(target, folder, connectionId, root, files);
                    added = result.added;
                    sync->m_removed = result.removed;
                    sync->m_kept = result.kept;
                } else if (stillBound) {
                    // 列失败、没列完时不移除东西(不知道哪些是真没了)，只补上列到的
                    QList<RemoteItem> onlyFiles;
                    for (const RemoteItem &item : files)
                        if (!item.isDir)
                            onlyFiles.append(item);
                    added = apply(target, folder, connectionId, root, onlyFiles);
                }
                emit sync->done(added, error, truncated);
                fs->deleteLater();
            });
    return sync;
}
