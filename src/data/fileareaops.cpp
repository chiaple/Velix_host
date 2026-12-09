#include "data/fileareaops.h"

#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "data/remotefileops.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QSet>

#include <algorithm>
#include <memory>

namespace {

QString joinRef(const QString &ref, const QString &name)
{
    return ref.endsWith(QLatin1Char('/')) ? ref + name : ref + QLatin1Char('/') + name;
}

QString refParent(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QStringLiteral("/") : path.left(slash);
}

bool validName(const QString &name)
{
    return !name.isEmpty() && !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\'))
           && name != QLatin1String(".") && name != QLatin1String("..");
}

// 本机副本还在软件的缓存里(下载下来的)：返回缓存位置，否则空
QString cachedCopy(const FileEntry &entry)
{
    const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
    if (cache.isEmpty() || !QFileInfo(entry.path).isFile()
        || QFileInfo(entry.path).absoluteFilePath() != QFileInfo(cache).absoluteFilePath())
        return {};
    return cache;
}

// 在线文件改名 / 换了位置之后，软件缓存里的本机副本跟着挪，条目的 path 指过去
void followCache(FileEntry &entry, const QString &oldCache)
{
    if (oldCache.isEmpty())
        return;
    const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
    if (cache.isEmpty() || cache == oldCache)
        return;
    QDir().mkpath(QFileInfo(cache).absolutePath());
    QFile::remove(cache);
    if (QFile::rename(oldCache, cache))
        entry.path = cache;
}

bool copyTree(const QString &from, const QString &to, QString *error)
{
    if (QFileInfo(from).isDir()) {
        if (!QDir().mkpath(to)) {
            *error = QObject::tr("无法新建文件夹「%1」").arg(QDir::toNativeSeparators(to));
            return false;
        }
        const QFileInfoList entries = QDir(from).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QFileInfo &info : entries) {
            if (info.isSymLink() || FileStore::isIgnoredLocalFile(info.fileName()))
                continue;
            if (!copyTree(info.filePath(), QDir(to).filePath(info.fileName()), error))
                return false;
        }
        return true;
    }
    if (!QFile::copy(from, to)) {
        *error = QObject::tr("无法复制「%1」").arg(QFileInfo(from).fileName());
        return false;
    }
    return true;
}

std::function<bool(const QString &)> g_trash;

}  // namespace

void FileAreaOps::setTrashForTesting(std::function<bool(const QString &)> trash)
{
    g_trash = std::move(trash);
}

FileAreaOps::FileAreaOps(FileStore *files, RemoteFileOps *remote, QObject *parent)
    : QObject(parent)
    , m_files(files)
    , m_remote(remote)
{
}

FileAreaOps::Kind FileAreaOps::folderKind(const QString &folder) const
{
    if (folder.isEmpty())
        return Kind::Loose;
    if (m_files->isLinkedFolder(folder))
        return Kind::Linked;
    if (m_files->isOnlineFolder(folder))
        return Kind::Online;
    return Kind::Loose;
}

FileAreaOps::Kind FileAreaOps::fileKind(const QString &fileId) const
{
    const int index = m_files->indexOf(fileId);
    if (index < 0)
        return Kind::Loose;
    const FileEntry &entry = m_files->at(index);
    if (RemoteRef::parse(entry.remote).isValid())
        return Kind::Online;
    if (m_files->isLinkedFolder(entry.folder))
        return Kind::Linked;
    return Kind::Loose;
}

bool FileAreaOps::isSourceRoot(const QString &folder) const
{
    if (folder.isEmpty())
        return false;
    if (m_files->linkedRoot(folder) == folder)
        return true;
    return !m_files->folderRemote(folder).isEmpty() && !m_files->isOnlineFolder(FileStore::folderParent(folder));
}

QString FileAreaOps::localDirOf(const QString &folder) const
{
    // 关联目录的子文件夹同步时各自记下了目录；新建还没同步的按上一层接上名字
    QStringList tail;
    for (QString f = folder; !f.isEmpty(); f = FileStore::folderParent(f)) {
        const QString dir = m_files->folderLocalPath(f);
        if (!dir.isEmpty()) {
            QString result = dir;
            for (auto it = tail.crbegin(); it != tail.crend(); ++it)
                result = QDir(result).filePath(*it);
            return QDir::cleanPath(result);
        }
        tail.append(FileStore::folderName(f));
    }
    return {};
}

bool FileAreaOps::moveToTrash(const QString &path, QString *error)
{
    if (!QFileInfo::exists(path) && !QFileInfo(path).isSymLink())
        return true;
    if (g_trash ? g_trash(path) : QFile::moveToTrash(path))
        return true;
#ifdef Q_OS_MACOS
    *error = tr("无法将「%1」移到废纸篓").arg(QFileInfo(path).fileName());
#else
    *error = tr("无法将「%1」移到回收站").arg(QFileInfo(path).fileName());
#endif
    return false;
}

void FileAreaOps::dropEntries(const QStringList &ids)
{
    QStringList caches;
    for (const QString &id : ids) {
        const int index = m_files->indexOf(id);
        if (index >= 0)
            if (const QString cache = cachedCopy(m_files->at(index)); !cache.isEmpty())
                caches.append(cache);
    }
    m_files->removeFiles(ids);
    for (const QString &cache : std::as_const(caches)) {
        bool stillUsed = false;
        for (int i = 0; i < m_files->count() && !stillUsed; ++i)
            stillUsed = QFileInfo(m_files->at(i).path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
        if (!stillUsed)
            QFile::remove(cache);
    }
}

// ───────────────────────── 新建 ─────────────────────────

void FileAreaOps::makeFolder(const QString &parent, const QString &nameArg, Done done)
{
    const QString name = nameArg.trimmed();
    if (!validName(name)) {
        done(tr("文件夹名称不能为空，也不能包含 / 或 \\"));
        return;
    }
    const QString target = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
    if (m_files->folders().contains(target)) {
        done(tr("此处已有文件夹「%1」").arg(name));
        return;
    }
    switch (folderKind(parent)) {
    case Kind::Linked: {
        const QString dir = QDir(localDirOf(parent)).filePath(name);
        if (QFileInfo::exists(dir)) {
            done(tr("电脑上已有「%1」").arg(QDir::toNativeSeparators(dir)));
            return;
        }
        if (!QDir().mkdir(dir)) {
            done(tr("无法在电脑上新建文件夹「%1」").arg(QDir::toNativeSeparators(dir)));
            return;
        }
        const FileStore::LocalSyncResult result = m_files->syncLinkedFolder(m_files->linkedRoot(parent));
        done(result.error);
        return;
    }
    case Kind::Online: {
        const QString ref = joinRef(m_files->onlineFolderRef(parent), name);
        QPointer<FileStore> files = m_files;
        m_remote->makeDir(ref, [files, parent, name, ref, done](const QString &error) {
            if (error.isEmpty() && files) {
                const QString sub = files->addFolder(name, parent);
                files->setFolderRemote(sub.isEmpty() ? (parent.isEmpty() ? name : parent + QLatin1Char('/') + name) : sub,
                                       ref);
            }
            done(error);
        });
        return;
    }
    case Kind::Loose:
        done(m_files->addFolder(name, parent).isEmpty() ? tr("此处已有文件夹「%1」").arg(name) : QString());
        return;
    }
}

// ───────────────────────── 重命名 ─────────────────────────

void FileAreaOps::renameFile(const QString &fileId, const QString &newNameArg, Done done)
{
    const int index = m_files->indexOf(fileId);
    if (index < 0) {
        done(tr("文件区中没有此文件"));
        return;
    }
    const QString newName = newNameArg.trimmed();
    if (!validName(newName)) {
        done(tr("文件名不能为空，也不能包含 / 或 \\"));
        return;
    }
    const FileEntry entry = m_files->at(index);
    // 显示名跟着文件名的(没单独改过)一起换
    const auto renamed = [](FileEntry e, const QString &oldFileName, const QString &newFileName) {
        if (e.name == oldFileName || e.name == QFileInfo(oldFileName).completeBaseName())
            e.name = e.name == oldFileName ? newFileName : QFileInfo(newFileName).completeBaseName();
        return e;
    };
    switch (fileKind(fileId)) {
    case Kind::Online: {
        const RemoteRef ref = RemoteRef::parse(entry.remote);
        const QString oldFileName = ref.path.section(QLatin1Char('/'), -1);
        if (oldFileName == newName) {
            done(QString());
            return;
        }
        const QString newPath = joinRef(refParent(ref.path), newName);
        QPointer<FileStore> files = m_files;
        m_remote->renameRemote(entry.remote, newPath, false, [files, fileId, ref, newPath, oldFileName, newName, renamed,
                                                               done](const QString &error) {
            const int at = files ? files->indexOf(fileId) : -1;
            if (error.isEmpty() && at >= 0) {
                FileEntry e = files->at(at);
                const QString oldCache = cachedCopy(e);
                e = renamed(e, oldFileName, newName);
                e.remote = RemoteRef{ref.connectionId, newPath}.toString();
                followCache(e, oldCache);
                files->update(at, e);
            }
            done(error);
        });
        return;
    }
    case Kind::Linked: {
        const QFileInfo info(entry.path);
        if (info.fileName() == newName) {
            done(QString());
            return;
        }
        const QString target = info.dir().filePath(newName);
        if (QFileInfo::exists(target) && target.compare(entry.path, Qt::CaseInsensitive) != 0) {
            done(tr("电脑上已有「%1」").arg(newName));
            return;
        }
        if (!QFile::rename(entry.path, target)) {
            done(tr("无法重命名「%1」(文件不存在、没有写入权限或正在使用)").arg(info.fileName()));
            return;
        }
        FileEntry e = renamed(entry, info.fileName(), newName);
        e.path = QDir::cleanPath(target);
        m_files->update(index, e);
        done(QString());
        return;
    }
    case Kind::Loose:
        done(tr("导入的文件只能在文件区中修改名称"));
        return;
    }
}

void FileAreaOps::renameFolder(const QString &folder, const QString &newNameArg, Done done)
{
    const QString newName = newNameArg.trimmed();
    if (!validName(newName)) {
        done(tr("文件夹名称不能为空，也不能包含 / 或 \\"));
        return;
    }
    if (newName == FileStore::folderName(folder)) {
        done(QString());
        return;
    }
    const QString parent = FileStore::folderParent(folder);
    if (m_files->folders().contains(parent.isEmpty() ? newName : parent + QLatin1Char('/') + newName)) {
        done(tr("此处已有文件夹「%1」").arg(newName));
        return;
    }
    const Kind kind = isSourceRoot(folder) ? Kind::Loose : folderKind(folder);
    switch (kind) {
    case Kind::Linked: {
        const QString dir = localDirOf(folder);
        const QString target = QDir::cleanPath(QFileInfo(dir).dir().filePath(newName));
        if (QFileInfo::exists(target) && target.compare(dir, Qt::CaseInsensitive) != 0) {
            done(tr("电脑上已有「%1」").arg(QDir::toNativeSeparators(target)));
            return;
        }
        if (!QDir().rename(dir, target)) {
            done(tr("无法重命名文件夹「%1」(没有写入权限或其中的文件正在使用)").arg(FileStore::folderName(folder)));
            return;
        }
        m_files->renameFolderWithSource(folder, newName);
        m_files->syncLinkedFolder(m_files->linkedRoot(parent.isEmpty() ? newName : parent + QLatin1Char('/') + newName));
        done(QString());
        return;
    }
    case Kind::Online: {
        const QString ref = m_files->onlineFolderRef(folder);
        const RemoteRef parsed = RemoteRef::parse(ref);
        const QString newPath = joinRef(refParent(parsed.path), newName);
        QPointer<FileStore> files = m_files;
        m_remote->renameRemote(ref, newPath, true, [files, folder, newName, done](const QString &error) {
            if (error.isEmpty() && files) {
                // 记下改名前在缓存里的本机副本，改完挪到新位置
                QHash<QString, QString> caches;
                const QString prefix = folder + QLatin1Char('/');
                for (int i = 0; i < files->count(); ++i) {
                    const FileEntry &e = files->at(i);
                    if (e.folder == folder || e.folder.startsWith(prefix))
                        if (const QString cache = cachedCopy(e); !cache.isEmpty())
                            caches.insert(e.id, cache);
                }
                files->renameFolderWithSource(folder, newName);
                for (auto it = caches.cbegin(); it != caches.cend(); ++it) {
                    const int at = files->indexOf(it.key());
                    if (at < 0)
                        continue;
                    FileEntry e = files->at(at);
                    followCache(e, it.value());
                    files->update(at, e);
                }
            }
            done(error);
        });
        return;
    }
    case Kind::Loose:
        done(m_files->renameFolder(folder, newName) ? QString() : tr("此处已有文件夹「%1」").arg(newName));
        return;
    }
}

// ───────────────────────── 删除 ─────────────────────────

void FileAreaOps::removeFiles(const QStringList &ids, Done done)
{
    // 一个个来：在线的要等在线位置回话
    auto queue = std::make_shared<QStringList>(ids);
    auto next = std::make_shared<std::function<void()>>();
    QPointer<FileAreaOps> self = this;
    *next = [self, queue, next, done] {
        if (!self)
            return;
        if (queue->isEmpty()) {
            const Done finished = done;
            auto keep = std::move(*next);  // 断开自己引用自己
            finished(QString());
            return;
        }
        const QString id = queue->takeFirst();
        const int index = self->m_files->indexOf(id);
        if (index < 0) {
            (*next)();
            return;
        }
        const FileEntry entry = self->m_files->at(index);
        switch (self->fileKind(id)) {
        case Kind::Online:
            self->m_remote->removeRemote(entry.remote, false, [self, id, next, done](const QString &error) {
                if (!self)
                    return;
                if (!error.isEmpty()) {
                    *next = nullptr;
                    done(error);
                    return;
                }
                self->dropEntries({id});
                (*next)();
            });
            return;
        case Kind::Linked: {
            QString error;
            if (!moveToTrash(entry.path, &error)) {
                *next = nullptr;
                done(error);
                return;
            }
            self->m_files->removeFiles({id});
            (*next)();
            return;
        }
        case Kind::Loose:
            self->m_files->removeFiles({id});
            (*next)();
            return;
        }
    };
    (*next)();
}

void FileAreaOps::removeFolder(const QString &folder, Done done)
{
    if (isSourceRoot(folder)) {
        done(tr("关联或连接的最上层文件夹请用「断开」"));
        return;
    }
    switch (folderKind(folder)) {
    case Kind::Linked: {
        QString error;
        if (!moveToTrash(localDirOf(folder), &error)) {
            done(error);
            return;
        }
        const FileStore::LocalSyncResult result = m_files->syncLinkedFolder(m_files->linkedRoot(folder));
        done(result.error);
        return;
    }
    case Kind::Online: {
        QPointer<FileAreaOps> self = this;
        m_remote->removeRemote(m_files->onlineFolderRef(folder), true, [self, folder, done](const QString &error) {
            if (error.isEmpty() && self) {
                FileStore *files = self->m_files;
                const QString prefix = folder + QLatin1Char('/');
                QStringList ids;
                for (int i = 0; i < files->count(); ++i) {
                    const FileEntry &e = files->at(i);
                    if ((e.folder == folder || e.folder.startsWith(prefix)) && !e.remote.isEmpty())
                        ids.append(e.id);
                }
                self->dropEntries(ids);
                QStringList nested;
                for (const QString &f : files->folders())
                    if (f == folder || f.startsWith(prefix))
                        nested.append(f);
                std::sort(nested.begin(), nested.end(), [](const QString &a, const QString &b) {
                    return FileStore::folderDepth(a) > FileStore::folderDepth(b);
                });
                for (const QString &f : std::as_const(nested)) {
                    files->setFolderRemote(f, QString());
                    files->removeFolder(f);
                }
            }
            done(error);
        });
        return;
    }
    case Kind::Loose:
        done(tr("「%1」不是关联文件夹或在线文件夹").arg(folder));
        return;
    }
}

// ───────────────────────── 添加 ─────────────────────────

void FileAreaOps::addPaths(const QStringList &paths, const QString &folder, AddDone done)
{
    switch (folderKind(folder)) {
    case Kind::Linked:
        addLinked(paths, folder, std::move(done));
        return;
    case Kind::Online:
        addOnline(paths, folder, std::move(done));
        return;
    case Kind::Loose:
        done(tr("「%1」不是关联文件夹或在线文件夹").arg(folder), {});
        return;
    }
}

void FileAreaOps::addLinked(const QStringList &paths, const QString &folder, AddDone done)
{
    const QString dir = localDirOf(folder);
    QStringList skipped;
    QString error;
    int copied = 0;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        const QString target = QDir(dir).filePath(info.fileName());
        if (QFileInfo::exists(target)) {
            skipped.append(info.fileName());
            continue;
        }
        // 往自己里面复制(把关联目录拖进它自己的子文件夹)会没完没了
        if (info.isDir() && (QDir::cleanPath(target) + QLatin1Char('/')).startsWith(QDir::cleanPath(info.absoluteFilePath()) + QLatin1Char('/'))) {
            error = tr("不能把文件夹复制到它自己里面");
            break;
        }
        emit progress(tr("正在复制 %1/%2：%3").arg(copied + skipped.size() + 1).arg(paths.size()).arg(info.fileName()));
        if (!copyTree(info.absoluteFilePath(), target, &error))
            break;
        ++copied;
    }
    emit progress(QString());
    const FileStore::LocalSyncResult result = m_files->syncLinkedFolder(m_files->linkedRoot(folder));
    done(error.isEmpty() ? result.error : error, skipped);
}

void FileAreaOps::addOnline(const QStringList &paths, const QString &folder, AddDone done)
{
    const QString base = m_files->onlineFolderRef(folder);
    // 已经在那里的(文件区里这一层的在线文件、子文件夹)跳过，不覆盖
    QSet<QString> taken;
    for (int i = 0; i < m_files->count(); ++i) {
        const FileEntry &e = m_files->at(i);
        if (e.folder == folder && !e.remote.isEmpty())
            taken.insert(RemoteRef::parse(e.remote).path.section(QLatin1Char('/'), -1).toLower());
    }
    for (const QString &f : m_files->folders())
        if (!f.isEmpty() && FileStore::folderParent(f) == folder)
            taken.insert(FileStore::folderName(f).toLower());

    // 展开成一串任务：先建文件夹，再传里面的文件
    struct Task
    {
        bool mkdir = false;
        QString local;   // 上传的本机文件
        QString target;  // 在线文件夹(上传进去) / 要建的在线文件夹
    };
    auto tasks = std::make_shared<QList<Task>>();
    QStringList skipped;
    int fileCount = 0;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        if (taken.contains(info.fileName().toLower())) {
            skipped.append(info.fileName());
            continue;
        }
        if (info.isDir()) {
            const QString dirRef = joinRef(base, info.fileName());
            tasks->append({true, QString(), dirRef});
            QHash<QString, QString> refOf{{QDir::cleanPath(info.absoluteFilePath()), dirRef}};
            QDirIterator it(info.absoluteFilePath(), QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                            QDirIterator::Subdirectories);
            QStringList found;
            while (it.hasNext())
                found.append(QDir::cleanPath(it.next()));
            std::sort(found.begin(), found.end(), [](const QString &a, const QString &b) { return FileStore::naturalCompare(a, b) < 0; });
            for (const QString &p : std::as_const(found)) {
                const QFileInfo child(p);
                const QString parentRef = refOf.value(QDir::cleanPath(child.absolutePath()));
                if (parentRef.isEmpty() || child.isSymLink() || FileStore::isIgnoredLocalFile(child.fileName()))
                    continue;  // 跳过的文件夹里的东西也跳过
                if (child.isDir()) {
                    const QString ref = joinRef(parentRef, child.fileName());
                    refOf.insert(p, ref);
                    tasks->append({true, QString(), ref});
                } else {
                    tasks->append({false, p, parentRef});
                    ++fileCount;
                }
            }
        } else if (info.isFile()) {
            tasks->append({false, info.absoluteFilePath(), base});
            ++fileCount;
        }
    }
    // 先把所有文件夹排在前面(子文件夹总在上一层后面)，文件再一个个传
    std::stable_sort(tasks->begin(), tasks->end(), [](const Task &a, const Task &b) { return a.mkdir && !b.mkdir; });
    auto sent = std::make_shared<int>(0);
    auto next = std::make_shared<std::function<void()>>();
    QPointer<FileAreaOps> self = this;
    *next = [self, tasks, next, sent, fileCount, folder, skipped, done] {
        if (!self)
            return;
        if (tasks->isEmpty()) {
            const AddDone finished = done;
            const QStringList skippedNames = skipped;
            const QString target = folder;
            auto keep = std::move(*next);  // 断开自己引用自己
            emit self->progress(QString());
            emit self->onlineFolderChanged(target);
            finished(QString(), skippedNames);
            return;
        }
        const Task task = tasks->takeFirst();
        const auto after = [self, next, folder, skipped, done](const QString &error) {
            if (!self)
                return;
            if (!error.isEmpty()) {
                *next = nullptr;
                emit self->progress(QString());
                emit self->onlineFolderChanged(folder);
                done(error, skipped);
                return;
            }
            (*next)();
        };
        if (task.mkdir) {
            self->m_remote->makeDir(task.target, after);
        } else {
            ++*sent;
            emit self->progress(tr("正在上传 %1/%2：%3").arg(*sent).arg(fileCount).arg(QFileInfo(task.local).fileName()));
            self->m_remote->uploadFile(task.local, task.target, after);
        }
    };
    (*next)();
}

void FileAreaOps::uploadLoose(const QString &fileId, Done done)
{
    const int index = m_files->indexOf(fileId);
    if (index < 0 || fileKind(fileId) != Kind::Loose || folderKind(m_files->at(index).folder) != Kind::Online) {
        done(tr("只有在线文件夹中的本机文件可以上传"));
        return;
    }
    const FileEntry entry = m_files->at(index);
    QPointer<FileAreaOps> self = this;
    m_remote->uploadFile(entry.path, m_files->onlineFolderRef(entry.folder), [self, fileId, folder = entry.folder,
                                                                               done](const QString &error) {
        if (error.isEmpty() && self) {
            self->m_files->removeFiles({fileId});  // 重新读在线文件夹时换成在线文件
            emit self->onlineFolderChanged(folder);
        }
        done(error);
    });
}
