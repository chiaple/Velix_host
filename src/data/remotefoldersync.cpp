#include "data/remotefoldersync.h"

#include <QFileInfo>
#include <QPointer>
#include <QSet>

#include "data/filestore.h"
#include "data/remoteconnections.h"

RemoteFolderSync::RemoteFolderSync(RemoteFs *fs, const QString &rootPath, QObject *parent)
    : QObject(parent), m_fs(fs), m_root(rootPath)
{
    if (m_root.size() > 1 && m_root.endsWith(QLatin1Char('/')))
        m_root.chop(1);
    connect(m_fs, &RemoteFs::listed, this, &RemoteFolderSync::onListed);
}

void RemoteFolderSync::start()
{
    m_files.clear();
    m_folders = 0;
    m_pending = {m_root};
    m_running = true;
    listNext();
}

void RemoteFolderSync::cancel()
{
    m_running = false;
    m_pending.clear();
    m_current.clear();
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
            if (depthBelow(m_root, item.path) <= kMaxDepth)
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

int RemoteFolderSync::apply(FileStore *store, const QString &folder, const QString &connectionId,
                            const QString &rootPath, const QList<RemoteItem> &files)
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
    for (const RemoteItem &item : files) {
        if (item.isDir || !item.path.startsWith(prefix))
            continue;
        const RemoteRef ref{connectionId, item.path};
        const QString remote = ref.toString();
        if (remote.isEmpty() || existing.contains(remote))
            continue;
        existing.insert(remote);
        // 在线的子文件夹 → 文件区的子文件夹：/Data/视频/2024/a.mp4 放进「<folder>/2024」
        QStringList parts = item.path.mid(prefix.size()).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        parts.removeLast();
        QString target = folder;
        for (const QString &part : std::as_const(parts))
            target = target.isEmpty() ? part : target + QLatin1Char('/') + part;
        FileEntry entry;
        entry.path = RemoteConnectionStore::cachePath(ref);  // 以后「从在线位置更新」下载到这里
        entry.name = QFileInfo(item.name).completeBaseName();
        if (entry.name.isEmpty())
            entry.name = item.name;
        entry.remote = remote;
        entry.folder = target;
        added.append(entry);
    }
    store->addMany(added);
    return int(added.size());
}

RemoteFolderSync *RemoteFolderSync::create(RemoteConnectionStore *connections, const RemoteRef &ref, FileStore *store,
                                           const QString &folder, QObject *parent, QString *error)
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
    const QString connectionId = connection->id;
    const QString root = ref.path;
    QPointer<FileStore> target(store);
    connect(sync, &RemoteFolderSync::finished, sync,
            [sync, fs, target, folder, connectionId, root](const QList<RemoteItem> &files, const QString &error,
                                                          bool truncated) {
                const int added = target ? apply(target, folder, connectionId, root, files) : 0;
                emit sync->done(added, error, truncated);
                fs->deleteLater();
            });
    return sync;
}
