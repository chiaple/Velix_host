#include "data/filestore.h"

#include <QDateTime>
#include <QDirIterator>
#include <QHash>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <array>

QString FileEntry::fileName() const
{
    return QFileInfo(path).fileName();
}

void FileEntry::markSaved()
{
    const QFileInfo info(path);
    savedAt = info.isFile() ? info.lastModified().toMSecsSinceEpoch() : 0;
}

bool FileEntry::localCopyModified() const
{
    const QFileInfo info(path);
    return savedAt > 0 && info.isFile() && info.lastModified().toMSecsSinceEpoch() != savedAt;
}

bool FileEntry::read(QByteArray *data, QString *error) const
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QFileInfo::exists(path) ? QObject::tr("无法读取文件 %1：%2").arg(path, file.errorString())
                                             : QObject::tr("文件不存在：%1").arg(path);
        return false;
    }
    *data = file.readAll();
    return true;
}

namespace {

// 查表法：先把 0~255 每个字节的结果算好放进表里，之后每个字节查一次表。
// static 局部变量只在第一次调用时初始化，跟单片机里放在 Flash 里的常量表一个意思
quint32 crc32Update(quint32 crc, QByteArrayView data)
{
    static const std::array<quint32, 256> table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int bit = 0; bit < 8; ++bit)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    for (char byte : data)
        crc = table[(crc ^ quint8(byte)) & 0xFF] ^ (crc >> 8);
    return crc;
}

}  // namespace

quint32 FileEntry::crc32(QByteArrayView data)
{
    return crc32Update(0xFFFFFFFFu, data) ^ 0xFFFFFFFFu;
}

bool FileEntry::crc32OfFile(const QString &path, quint32 *crc, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    quint32 state = 0xFFFFFFFFu;
    QByteArray chunk(1 << 20, Qt::Uninitialized);
    for (;;) {
        const qint64 n = file.read(chunk.data(), chunk.size());
        if (n < 0) {
            if (error)
                *error = file.errorString();
            return false;
        }
        if (n == 0)
            break;
        state = crc32Update(state, QByteArrayView(chunk.constData(), n));
    }
    *crc = state ^ 0xFFFFFFFFu;
    return true;
}

FileStore::FileStore(QObject *parent)
    : QObject(parent)
{
}

int FileStore::indexOf(const QString &id) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_files.at(i).id == id)
            return i;
    }
    return -1;
}

QString FileStore::matchKey(Match match)
{
    switch (match) {
    case Match::Name: return QStringLiteral("name");
    case Match::Tag: return QStringLiteral("tag");
    case Match::Any: break;
    }
    return QString();
}

bool FileStore::matchFromKey(const QString &key, Match *match)
{
    for (const Match candidate : {Match::Any, Match::Name, Match::Tag}) {
        if (key == matchKey(candidate)) {
            *match = candidate;
            return true;
        }
    }
    return false;
}

int FileStore::find(const QString &key, Match match, QString *error) const
{
    if (const int index = indexOf(key); index >= 0)  // C++17：if 里先声明变量，只在 if 里能用
        return index;

    // 按名字找，没有再按标签找(只按其中一种时跳过另一种)。同一种找到不止一个就报错，免得传错固件
    for (const bool byTag : {false, true}) {
        if ((byTag && match == Match::Name) || (!byTag && match == Match::Tag))
            continue;
        QList<int> matches;
        for (int i = 0; i < count(); ++i) {
            const FileEntry &file = m_files.at(i);
            if (byTag ? file.tags.contains(key) : file.name == key)
                matches.append(i);
        }
        if (matches.size() == 1)
            return matches.first();
        if (matches.size() > 1) {
            QStringList names;
            for (int i : std::as_const(matches))
                names.append(QObject::tr("「%1」").arg(m_files.at(i).name));
            if (error)
                *error = byTag ? QObject::tr("文件区中有 %1 个文件带有标签「%2」：%3，无法确定要传输的文件")
                                     .arg(matches.size()).arg(key, names.join(QStringLiteral("、")))
                               : QObject::tr("文件区中有 %1 个文件名为「%2」，无法确定要传输的文件").arg(matches.size()).arg(key);
            return -1;
        }
    }
    if (error) {
        const QString what = match == Match::Name  ? QObject::tr("名字")
                             : match == Match::Tag ? QObject::tr("标签")
                                                   : QObject::tr("名字或标签");
        *error = QObject::tr("文件区里没有%1是「%2」的文件").arg(what, key);
    }
    return -1;
}

bool FileStore::isWildcard(const QString &key)
{
    return key.isEmpty() || key.contains(QLatin1Char('*')) || key.contains(QLatin1Char('?'));
}

bool FileStore::inScope(const FileEntry &file, const Scope &scope) const
{
    if (!scope.scoped || file.folder == scope.folder)
        return true;
    if (!scope.subfolders)
        return false;
    return scope.folder.isEmpty() || file.folder.startsWith(scope.folder + QLatin1Char('/'));
}

int FileStore::find(const QString &key, Match match, const Scope &scope, QString *error) const
{
    const bool wildcard = isWildcard(key);
    if (scope.caseSensitive && !scope.scoped && !scope.newest && !wildcard)
        return find(key, match, error);
    if (!wildcard) {
        if (const int index = indexOf(key); index >= 0 && inScope(m_files.at(index), scope))
            return index;
    }
    const QRegularExpression re(wildcard ? QRegularExpression::wildcardToRegularExpression(key.isEmpty() ? QStringLiteral("*") : key)
                                         : QString(),
                                QRegularExpression::CaseInsensitiveOption);
    const auto cs = scope.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const auto same = [&](const QString &text) { return wildcard ? re.match(text).hasMatch() : text.compare(key, cs) == 0; };
    const QString where = !scope.scoped           ? QObject::tr("文件区")
                          : scope.folder.isEmpty() ? QObject::tr("「未分类」")
                                                   : QObject::tr("文件夹「%1」").arg(scope.folder);
    // 忽略大小写时，名字和标签可能分别指向不同文件。一起查，同一文件只计一次。
    const bool combined = !scope.caseSensitive && match == Match::Any;
    for (const bool byTag : {false, true}) {
        if ((byTag && (combined || match == Match::Name)) || (!byTag && match == Match::Tag))
            continue;
        QList<int> matches;
        for (int i = 0; i < count(); ++i) {
            const FileEntry &file = m_files.at(i);
            if (!inScope(file, scope))
                continue;
            const bool nameHit = !byTag && (same(file.name) || (wildcard && !file.fileName().isEmpty() && same(file.fileName())));
            if (nameHit || ((byTag || combined) && std::any_of(file.tags.cbegin(), file.tags.cend(), same)))
                matches.append(i);
        }
        if (matches.size() == 1)
            return matches.first();
        if (matches.size() > 1) {
            if (!scope.caseSensitive) {
                if (error)
                    *error = QObject::tr("%1中忽略大小写后有 %2 个文件匹配「%3」，无法确定要使用的文件")
                                 .arg(where).arg(matches.size()).arg(key);
                return -1;
            }
            if (scope.newest) {
                int best = -1;
                QDateTime bestTime;
                for (int i : std::as_const(matches)) {
                    const QFileInfo info(m_files.at(i).path);
                    const QDateTime t = !m_files.at(i).path.isEmpty() && info.isFile() ? info.lastModified() : QDateTime();
                    if (best < 0 || (t.isValid() && (!bestTime.isValid() || t > bestTime))) {
                        best = i;
                        bestTime = t;
                    }
                }
                return best;
            }
            QStringList names;
            for (int i : std::as_const(matches))
                names.append(QObject::tr("「%1」").arg(m_files.at(i).name));
            if (error)
                *error = QObject::tr("%1中有 %2 个文件匹配「%3」：%4，无法确定要使用的文件(可改用「取最新」)")
                             .arg(where).arg(matches.size()).arg(key, names.mid(0, 5).join(QStringLiteral("、")));
            return -1;
        }
    }
    if (error)
        *error = QObject::tr("%1中没有匹配「%2」的文件").arg(where, key.isEmpty() ? QStringLiteral("*") : key);
    return -1;
}

QStringList FileStore::allTags() const
{
    QStringList tags;
    for (const FileEntry &file : m_files) {
        for (const QString &tag : file.tags) {
            if (!tags.contains(tag))
                tags.append(tag);
        }
    }
    return tags;
}

int FileStore::tagOwner(const QString &tag, const QString &exceptId) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_files.at(i).id != exceptId && m_files.at(i).tags.contains(tag))
            return i;
    }
    return -1;
}

QStringList FileStore::folders() const
{
    // 按树的顺序排：一个文件夹后面紧跟着它的子文件夹(深度优先)，同一层按 m_folders 里的先后(用户拖出来的顺序)
    QStringList ordered;
    std::function<void(const QString &)> visit = [&](const QString &parent) {
        for (const QString &folder : m_folders) {
            if (folderParent(folder) == parent && !ordered.contains(folder)) {
                ordered.append(folder);
                visit(folder);
            }
        }
    };
    visit(QString());
    const bool unfiled = std::any_of(m_files.cbegin(), m_files.cend(), [](const FileEntry &f) { return f.folder.isEmpty(); });
    if (unfiled)
        ordered.append(QString());
    return ordered;
}

QString FileStore::folderName(const QString &path)
{
    return path.section(QLatin1Char('/'), -1);
}

QString FileStore::folderParent(const QString &path)
{
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? QString() : path.left(slash);
}

int FileStore::folderDepth(const QString &path)
{
    return path.isEmpty() ? 0 : int(path.count(QLatin1Char('/')));
}

namespace {

QString joinFolder(const QString &parent, const QString &name)
{
    return parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
}

// path 是不是 folder 自己或者它里面的(子文件夹、子文件夹的子文件夹……)
bool inside(const QString &path, const QString &folder)
{
    return path == folder || path.startsWith(folder + QLatin1Char('/'));
}

// 把 path 里开头的 from 换成 to：主控/Flash/旧 → 产线/Flash/旧
QString rebase(const QString &path, const QString &from, const QString &to)
{
    if (path == from)
        return to;
    const QString rest = path.mid(from.size() + 1);
    return to.isEmpty() ? rest : to + QLatin1Char('/') + rest;
}

} // namespace

void FileStore::rememberFolder(const QString &folder)
{
    if (folder.isEmpty())
        return;
    rememberFolder(folderParent(folder));  // 先记上一层：「主控/Flash」要先有「主控」
    if (!m_folders.contains(folder))
        m_folders.append(folder);
}

QString FileStore::addFolder(const QString &name, const QString &parent)
{
    const QString n = name.trimmed();
    if (n.isEmpty() || n.contains(QLatin1Char('/')))
        return QString();
    const QString path = joinFolder(parent, n);
    if (m_folders.contains(path))
        return QString();
    rememberFolder(path);
    notifyListingChanged();
    return path;
}

bool FileStore::renameFolder(const QString &path, const QString &newName)
{
    const QString n = newName.trimmed();
    if (path.isEmpty() || n.isEmpty() || n.contains(QLatin1Char('/')))
        return false;
    if (isSourceFolder(path) && !isSourceRoot(path))
        return false;  // 子文件夹的名字就是电脑上的目录名 / 在线位置的文件夹名(用 renameFolderWithSource)
    const QString target = joinFolder(folderParent(path), n);
    if (target == path)
        return true;
    if (!renameFolderOnly(path, target))
        return false;
    notifyListingChanged();
    return true;
}

bool FileStore::renameFolderOnly(const QString &path, const QString &target)
{
    if (m_folders.contains(target))
        return false;
    // 位置不变，只换名字；里面的子文件夹、文件跟着换
    for (QString &folder : m_folders) {
        if (inside(folder, path))
            folder = rebase(folder, path, target);
    }
    for (FileEntry &file : m_files) {
        if (inside(file.folder, path))
            file.folder = rebase(file.folder, path, target);
    }
    rebaseFolderRemote(path, target);
    return true;
}

int FileStore::indexOfLocalPath(const QString &path) const
{
    if (path.isEmpty())
        return -1;
    const QString wanted = QFileInfo(path).absoluteFilePath();
    for (int i = 0; i < m_files.size(); ++i)
        if (!m_files.at(i).path.isEmpty() && QFileInfo(m_files.at(i).path).absoluteFilePath() == wanted)
            return i;
    return -1;
}

QString FileStore::onlineFolderRef(const QString &folder) const
{
    QStringList tail;
    for (QString f = folder; !f.isEmpty(); f = folderParent(f)) {
        const QString remote = m_folderRemote.value(f);
        if (!remote.isEmpty()) {
            QString ref = remote;
            while (ref.endsWith(QLatin1Char('/')) && !ref.endsWith(QLatin1String(":/")))
                ref.chop(1);
            for (auto it = tail.crbegin(); it != tail.crend(); ++it)
                ref += (ref.endsWith(QLatin1Char('/')) ? QString() : QStringLiteral("/")) + *it;
            return ref;
        }
        tail.append(folderName(f));
    }
    return {};
}

bool FileStore::renameFolderWithSource(const QString &path, const QString &newName)
{
    const QString n = newName.trimmed();
    if (path.isEmpty() || n.isEmpty() || n.contains(QLatin1Char('/')) || !m_folders.contains(path))
        return false;
    const QString target = joinFolder(folderParent(path), n);
    if (target == path)
        return true;
    if (m_folders.contains(target))
        return false;
    // 换掉前缀：old 本身或 old/… 开头的
    const auto swap = [](QString &value, const QString &from, const QString &to) {
        if (from.isEmpty() || from == to)
            return;
        if (value == from)
            value = to;
        else if (value.startsWith(from + QLatin1Char('/')))
            value = to + value.mid(from.size());
    };
    const QString oldDir = m_folderLocal.value(path);
    const QString newDir = oldDir.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(oldDir).dir().filePath(n));
    const QString oldRef = onlineFolderRef(path);
    QString newRef;
    if (!oldRef.isEmpty()) {
        const int slash = oldRef.lastIndexOf(QLatin1Char('/'));
        newRef = oldRef.left(slash + 1) + n;
    }
    const QString prefix = path + QLatin1Char('/');
    for (auto it = m_folderLocal.begin(); it != m_folderLocal.end(); ++it)
        if (it.key() == path || it.key().startsWith(prefix))
            swap(it.value(), oldDir, newDir);
    for (auto it = m_folderRemote.begin(); it != m_folderRemote.end(); ++it)
        if (it.key() == path || it.key().startsWith(prefix))
            swap(it.value(), oldRef, newRef);
    for (FileEntry &file : m_files) {
        if (file.folder != path && !file.folder.startsWith(prefix))
            continue;
        if (!file.remote.isEmpty())
            swap(file.remote, oldRef, newRef);
        else
            swap(file.path, oldDir, newDir);
    }
    renameFolderOnly(path, target);
    notifyListingChanged();
    return true;
}

void FileStore::removeFolder(const QString &path)
{
    if (path.isEmpty() || !m_folders.contains(path))
        return;
    // 文件夹拆掉，里面的东西往上挪一层：子文件夹变成上一层的子文件夹，文件放进上一层
    const QString parent = folderParent(path);
    const qsizetype at = m_folders.indexOf(path);
    m_folders.removeAt(at);
    QStringList moved;
    for (qsizetype i = 0; i < m_folders.size();) {
        if (inside(m_folders.at(i), path)) {
            moved.append(rebase(m_folders.at(i), path, parent));
            m_folders.removeAt(i);
        } else {
            ++i;
        }
    }
    // 挪上来的子文件夹放在原来那个文件夹的位置；上一层已经有同名的就合并
    qsizetype insertAt = std::min(at, m_folders.size());
    for (const QString &folder : std::as_const(moved)) {
        if (!m_folders.contains(folder))
            m_folders.insert(insertAt++, folder);
    }
    for (FileEntry &file : m_files) {
        if (inside(file.folder, path))
            file.folder = file.folder == path ? parent : rebase(file.folder, path, parent);
    }
    m_folderRemote.remove(path);  // 关联的是这个文件夹本身；里面的子文件夹挪上去，关联跟着走
    m_folderLocal.remove(path);
    rebaseFolderRemote(path, parent);
    notifyListingChanged();
}

bool FileStore::moveFolder(const QString &path, const QString &newParent, const QString &anchor, bool after)
{
    if (path.isEmpty() || !m_folders.contains(path))
        return false;
    if (inside(newParent, path))
        return false;  // 不能挪进自己或者自己的子文件夹里
    if (isSourceFolder(newParent) || (isSourceFolder(path) && !isSourceRoot(path)))
        return false;  // 关联 / 在线文件夹的子文件夹跟着真实位置走；别的文件夹也不能挪进去
    if (!anchor.isEmpty() && inside(anchor, path))
        return anchor == path;  // 放在自己前后 = 没动
    const QString target = joinFolder(newParent, folderName(path));
    if (target != path && m_folders.contains(target))
        return false;  // 那一层已经有同名的

    // 先把这个文件夹连同里面的子文件夹整块拿出来、换好名字
    QStringList block;
    for (qsizetype i = 0; i < m_folders.size();) {
        if (inside(m_folders.at(i), path)) {
            block.append(rebase(m_folders.at(i), path, target));
            m_folders.removeAt(i);
        } else {
            ++i;
        }
    }
    // 放回去：anchor 前面 / 后面(后面要跳过 anchor 自己的子文件夹)，没有 anchor 就放最后
    qsizetype insertAt = m_folders.size();
    if (!anchor.isEmpty() && m_folders.contains(anchor)) {
        insertAt = m_folders.indexOf(anchor);
        if (after) {
            ++insertAt;
            while (insertAt < m_folders.size() && inside(m_folders.at(insertAt), anchor))
                ++insertAt;
        }
    }
    for (const QString &folder : std::as_const(block))
        m_folders.insert(insertAt++, folder);
    rememberFolder(newParent);
    for (FileEntry &file : m_files) {
        if (inside(file.folder, path))
            file.folder = rebase(file.folder, path, target);
    }
    rebaseFolderRemote(path, target);
    notifyListingChanged();
    return true;
}

void FileStore::setProgress(const QString &fileId, const Progress &progress)
{
    m_progress.insert(fileId, progress);
    emit progressChanged(fileId);
}

void FileStore::clearProgress(const QString &fileId)
{
    if (m_progress.remove(fileId))
        emit progressChanged(fileId);
}

QString FileStore::progressText(const QString &fileId) const
{
    const auto it = m_progress.constFind(fileId);
    if (it == m_progress.cend() || it->received <= 0)
        return tr("正在连接…");
    const QLocale locale;
    QStringList parts;
    if (it->total > 0) {
        parts << QStringLiteral("%1%").arg(int(it->received * 100 / it->total))
              << QStringLiteral("%1 / %2").arg(locale.formattedDataSize(it->received, 1),
                                               locale.formattedDataSize(it->total, 1));
    } else {
        parts << locale.formattedDataSize(it->received, 1);
    }
    if (it->speed > 0)
        parts << QStringLiteral("%1/s").arg(locale.formattedDataSize(qint64(it->speed), 1));
    return parts.join(QStringLiteral(" · "));
}

bool FileStore::isOnlineFolder(const QString &folder) const
{
    for (QString f = folder; !f.isEmpty(); f = folderParent(f))
        if (m_folderRemote.contains(f))
            return true;
    return false;
}

// 在线文件到了在线文件夹外面(老版本删在线文件夹时挪到「未分类」的、拖出来的)：
// 已保存到本机的变成普通本机文件，没保存的本机什么都没有，返回 false 表示不要了
static bool settleOutsideOnline(FileEntry &file)
{
    if (file.remote.isEmpty())
        return true;
    if (!QFileInfo(file.path).isFile())
        return false;
    file.remote.clear();
    file.remoteGone = false;
    file.savedAt = 0;
    return true;
}

void FileStore::setFolderRemote(const QString &folder, const QString &remote)
{
    if (folder.isEmpty() || m_folderRemote.value(folder) == remote)
        return;
    if (remote.isEmpty())
        m_folderRemote.remove(folder);
    else
        m_folderRemote.insert(folder, remote);
    notifyListingChanged();
}

void FileStore::rebaseFolderRemote(const QString &from, const QString &to)
{
    // 在线文件夹、关联本机目录的映射都跟着文件夹路径走
    for (QHash<QString, QString> *map : {&m_folderRemote, &m_folderLocal}) {
        QHash<QString, QString> next;
        for (auto it = map->cbegin(); it != map->cend(); ++it) {
            const QString key = inside(it.key(), from) ? rebase(it.key(), from, to) : it.key();
            if (!key.isEmpty())
                next.insert(key, it.value());
        }
        *map = next;
    }
}

bool FileStore::isLinkedFolder(const QString &folder) const
{
    return !linkedRoot(folder).isEmpty();
}

QString FileStore::linkedRoot(const QString &folder) const
{
    QString root;
    for (QString f = folder; !f.isEmpty(); f = folderParent(f))
        if (m_folderLocal.contains(f))
            root = f;
    return root;
}

void FileStore::setFolderLocalPath(const QString &folder, const QString &dir)
{
    if (folder.isEmpty() || m_folderLocal.value(folder) == dir)
        return;
    if (dir.isEmpty())
        m_folderLocal.remove(folder);
    else
        m_folderLocal.insert(folder, QDir::cleanPath(dir));
    notifyListingChanged();
}

bool FileStore::isIgnoredLocalFile(const QString &fileName)
{
    static const QStringList names{QStringLiteral("Thumbs.db"), QStringLiteral("desktop.ini")};
    static const QStringList suffixes{QStringLiteral(".part"), QStringLiteral(".tmp"), QStringLiteral(".crdownload"),
                                      QStringLiteral(".swp")};
    if (fileName.startsWith(QLatin1Char('.')) || fileName.startsWith(QLatin1String("~$")))
        return true;
    if (names.contains(fileName, Qt::CaseInsensitive))
        return true;
    for (const QString &suffix : suffixes)
        if (fileName.endsWith(suffix, Qt::CaseInsensitive))
            return true;
    return false;
}

FileStore::LocalSyncResult FileStore::syncLinkedFolder(const QString &folder)
{
    LocalSyncResult result;
    const QString root = linkedRoot(folder);
    if (root.isEmpty()) {
        result.error = tr("「%1」不是关联本机目录的文件夹").arg(folder);
        return result;
    }
    const QString rootDir = m_folderLocal.value(root);
    if (!QFileInfo(rootDir).isDir()) {
        result.error = tr("电脑上找不到目录「%1」").arg(QDir::toNativeSeparators(rootDir));
        return result;
    }
    // 从关联的最上层整个扫一遍(本机目录很快)：目录 → 文件区文件夹
    QHash<QString, QString> dirToFolder{{QDir::cleanPath(rootDir), root}};
    QHash<QString, QString> wantedFiles;  // 本机路径 → 文件区文件夹
    QHash<QString, FileStat> stats;       // 本机路径 → 这次扫到的大小、修改时间
    QStringList order{QDir::cleanPath(rootDir)};
    bool changedAny = false;
    for (int i = 0; i < order.size() && wantedFiles.size() < 50000; ++i) {
        const QString dir = order.at(i);
        const QString area = dirToFolder.value(dir);
        QDir d(dir);
        const QFileInfoList entries = d.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
                                                      QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &info : entries) {
            if (isIgnoredLocalFile(info.fileName()))
                continue;
            if (info.isDir() && !info.isSymLink()) {
                QString sub = area + QLatin1Char('/') + info.fileName();
                if (!m_folders.contains(sub)) {
                    rememberFolder(sub);
                    changedAny = true;
                }
                if (m_folderLocal.value(sub) != QDir::cleanPath(info.filePath())) {
                    m_folderLocal.insert(sub, QDir::cleanPath(info.filePath()));
                    changedAny = true;
                }
                dirToFolder.insert(QDir::cleanPath(info.filePath()), sub);
                order.append(QDir::cleanPath(info.filePath()));
            } else if (info.isFile()) {
                wantedFiles.insert(QDir::cleanPath(info.filePath()), area);
                const QDateTime born = info.birthTime();
                stats.insert(QDir::cleanPath(info.filePath()), {info.size(), info.lastModified().toMSecsSinceEpoch(),
                                                                born.isValid() ? born.toMSecsSinceEpoch() : 0});
            }
        }
    }
    // 已有条目：还在的留着(文件夹跟着磁盘走)，没了的先记下来，看是不是改了名
    const QString rootPrefix = root + QLatin1Char('/');
    QSet<QString> have;
    QList<int> goneEntries;
    for (int i = 0; i < int(m_files.size()); ++i) {
        FileEntry &file = m_files[i];
        if (file.folder != root && !file.folder.startsWith(rootPrefix))
            continue;
        if (!file.remote.isEmpty())
            continue;
        const QString path = QDir::cleanPath(file.path);
        const auto it = wantedFiles.constFind(path);
        if (it == wantedFiles.cend()) {
            goneEntries.append(i);
            continue;
        }
        have.insert(path);
        if (file.folder != it.value()) {
            file.folder = it.value();
            changedAny = true;
        }
    }
    QStringList newPaths;
    for (auto it = wantedFiles.cbegin(); it != wantedFiles.cend(); ++it)
        if (!have.contains(it.key()))
            newPaths.append(it.key());
    std::sort(newPaths.begin(), newPaths.end(),
              [](const QString &a, const QString &b) { return naturalCompare(a, b) < 0; });
    // 改名(含移到另一个子目录)：上次同步记下的大小、修改时间跟某个新文件一样(改名不改这两样)，且只有它一个
    const auto renamedTo = [&](const FileEntry &file) -> QString {
        const FileStat known = m_stats.value(QDir::cleanPath(file.path));
        QStringList candidates;
        for (const QString &p : std::as_const(newPaths))
            if (known.sameAs(stats.value(p)))
                candidates.append(p);
        return candidates.size() == 1 ? candidates.first() : QString();
    };
    QList<int> removeIndexes;
    for (int g : std::as_const(goneEntries)) {
        FileEntry &file = m_files[g];
        const QString target = renamedTo(file);
        if (target.isEmpty()) {
            removeIndexes.append(g);
            continue;
        }
        file.name = QFileInfo(target).fileName();  // 关联目录里显示的就是文件名
        file.path = target;
        file.folder = wantedFiles.value(target);
        newPaths.removeAll(target);
        ++result.renamed;
        changedAny = true;
    }
    std::sort(removeIndexes.begin(), removeIndexes.end(), std::greater<int>());
    for (int g : std::as_const(removeIndexes)) {
        m_files.removeAt(g);
        ++result.removed;
        changedAny = true;
    }
    for (const QString &path : std::as_const(newPaths)) {
        FileEntry file;
        file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        file.name = QFileInfo(path).fileName();
        file.path = path;
        file.folder = wantedFiles.value(path);
        m_files.append(file);
        ++result.added;
        changedAny = true;
    }
    // 这次的大小、修改时间记下来，下次认改名用(先去掉这个关联目录的旧记录)
    const QString dirPrefix = QDir::cleanPath(rootDir) + QLatin1Char('/');
    for (auto it = m_stats.begin(); it != m_stats.end();)
        it = it.key().startsWith(dirPrefix) ? m_stats.erase(it) : std::next(it);
    m_stats.insert(stats);
    // 磁盘上没了的子目录：文件夹去掉(里面的条目上面已经移除)
    QStringList gone;
    QSet<QString> present;
    for (const QString &f : std::as_const(dirToFolder))
        present.insert(f);
    for (const QString &f : std::as_const(m_folders)) {
        if (f.startsWith(rootPrefix) && !present.contains(f))
            gone.append(f);
    }
    for (const QString &f : std::as_const(gone)) {
        m_folders.removeAll(f);
        m_folderLocal.remove(f);
        changedAny = true;
    }
    if (changedAny)
        notifyListingChanged();
    return result;
}

void FileStore::unlinkFolder(const QString &folder)
{
    if (folder.isEmpty() || !m_folders.contains(folder))
        return;
    const QString prefix = folder + QLatin1Char('/');
    for (int i = int(m_files.size()) - 1; i >= 0; --i) {
        if (m_files.at(i).folder == folder || m_files.at(i).folder.startsWith(prefix))
            m_files.removeAt(i);
    }
    for (int i = int(m_folders.size()) - 1; i >= 0; --i) {
        if (m_folders.at(i) == folder || m_folders.at(i).startsWith(prefix)) {
            m_folderLocal.remove(m_folders.at(i));
            m_folders.removeAt(i);
        }
    }
    notifyListingChanged();
}

int FileStore::naturalCompare(const QString &a, const QString &b)
{
    qsizetype i = 0, j = 0;
    int caseOrder = 0;
    while (i < a.size() && j < b.size()) {
        if (a.at(i).isDigit() && b.at(j).isDigit()) {
            qsizetype ei = i, ej = j;
            while (ei < a.size() && a.at(ei).isDigit())
                ++ei;
            while (ej < b.size() && b.at(ej).isDigit())
                ++ej;
            // 去掉前导 0 后先比位数，再逐位比，不怕数字长到溢出
            QStringView x = QStringView(a).mid(i, ei - i), y = QStringView(b).mid(j, ej - j);
            while (x.size() > 1 && x.front() == QLatin1Char('0'))
                x = x.mid(1);
            while (y.size() > 1 && y.front() == QLatin1Char('0'))
                y = y.mid(1);
            if (x.size() != y.size())
                return x.size() < y.size() ? -1 : 1;
            if (const int c = x.compare(y))
                return c;
            i = ei;
            j = ej;
            continue;
        }
        // 其余逐个字符比：不分大小写；汉字等按本地习惯(中文系统上按拼音)
        const QChar x = a.at(i), y = b.at(j);
        if (x != y) {
            const QChar fx = x.toCaseFolded(), fy = y.toCaseFolded();
            if (fx != fy) {
                if (x.unicode() < 0x80 && y.unicode() < 0x80)
                    return fx.unicode() < fy.unicode() ? -1 : 1;
                const int c = QString::localeAwareCompare(QString(fx), QString(fy));
                if (c != 0)
                    return c;
                return fx.unicode() < fy.unicode() ? -1 : 1;
            }
            if (caseOrder == 0)
                caseOrder = x.unicode() < y.unicode() ? -1 : 1;  // 只差大小写：都比完了再用它分先后
        }
        ++i;
        ++j;
    }
    const qsizetype restA = a.size() - i, restB = b.size() - j;  // 前面都一样：短的在前
    if (restA != restB)
        return restA < restB ? -1 : 1;
    return caseOrder;
}

void FileStore::setFavorite(const QString &fileId, bool favorite)
{
    const int index = indexOf(fileId);
    if (index < 0 || m_files.at(index).favorite == favorite)
        return;
    m_files[index].favorite = favorite;
    emit favoriteChanged(fileId, favorite);
}

bool FileStore::isSourceRoot(const QString &folder) const
{
    if (folder.isEmpty())
        return false;
    if (linkedRoot(folder) == folder)
        return true;
    return m_folderRemote.contains(folder) && !isOnlineFolder(folderParent(folder));
}

bool FileStore::canMoveTo(const FileEntry &file, const QString &folder) const
{
    if (file.folder == folder)
        return true;
    // 关联 / 在线文件夹里的文件是真实文件，只能用重命名、删除改；导入的文件不能挪进关联 / 在线文件夹
    // (在线文件夹里老版本留下的本机文件可以挪出来)
    if (!file.remote.isEmpty() || isLinkedFolder(file.folder))
        return false;
    return !isSourceFolder(folder);
}

void FileStore::moveToFolder(const QString &fileId, const QString &folder)
{
    const int index = indexOf(fileId);
    if (index < 0 || m_files.at(index).folder == folder)
        return;
    if (!canMoveTo(m_files.at(index), folder.trimmed()))
        return;
    m_files[index].folder = folder.trimmed();
    rememberFolder(m_files[index].folder);
    notifyListingChanged();
}

bool FileStore::matches(const FileEntry &file, const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty())
        return true;
    const auto has = [&](const QString &s) { return s.contains(t, Qt::CaseInsensitive); };
    return has(file.name) || has(file.folder) || has(file.fileName())
           || std::any_of(file.tags.cbegin(), file.tags.cend(), has);
}

QStringList FileStore::parseTags(const QString &text)
{
    static const QRegularExpression separators(QStringLiteral("[,，\\s]+"));
    QStringList tags;
    for (const QString &part : text.split(separators, Qt::SkipEmptyParts)) {
        if (!tags.contains(part))
            tags.append(part);
    }
    return tags;
}

QString FileStore::add(FileEntry file)
{
    if (file.id.isEmpty() || indexOf(file.id) >= 0)
        file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    rememberFolder(file.folder);
    m_files.append(file);
    notifyListingChanged();
    return file.id;
}

void FileStore::addMany(QList<FileEntry> files)
{
    if (files.isEmpty())
        return;
    for (FileEntry &file : files) {
        if (file.id.isEmpty() || indexOf(file.id) >= 0)
            file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        rememberFolder(file.folder);
        m_files.append(file);
    }
    notifyListingChanged();
}

void FileStore::update(int index, const FileEntry &file)
{
    if (index < 0 || index >= count())
        return;
    const QString id = m_files.at(index).id;
    FileEntry settled = file;
    if (!canMoveTo(m_files.at(index), settled.folder))
        settled.folder = m_files.at(index).folder;  // 三种文件不混：挪不过去就留在原处
    if (!isOnlineFolder(settled.folder) && !settleOutsideOnline(settled))
        settled.folder = m_files.at(index).folder;
    const FileEntry &previous = m_files.at(index);
    settled.syncState = settled.remote == previous.remote && settled.path == previous.path && settled.savedAt > 0
                            ? previous.syncState : FileEntry::SyncState::Idle;
    m_files[index] = settled;
    m_files[index].id = id;
    rememberFolder(settled.folder);
    notifyListingChanged();
}

int FileStore::rebaseRemoteCachePaths(const QString &oldCacheRoot, const QString &newCacheRoot)
{
    const QString oldRoot = QDir::cleanPath(QFileInfo(oldCacheRoot).absoluteFilePath());
    const QString newRoot = QDir::cleanPath(QFileInfo(newCacheRoot).absoluteFilePath());
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    if (oldRoot.isEmpty() || newRoot.isEmpty() || oldRoot.compare(newRoot, cs) == 0)
        return 0;
    const QString oldPrefix = oldRoot.endsWith(QLatin1Char('/')) ? oldRoot : oldRoot + QLatin1Char('/');
    const QDir newDir(newRoot);
    int updated = 0;
    for (FileEntry &entry : m_files) {
        if (entry.remote.isEmpty() || entry.path.isEmpty())
            continue;
        const QString clean = QDir::cleanPath(QFileInfo(entry.path).absoluteFilePath());
        if (!clean.startsWith(oldPrefix, cs))
            continue;
        const QString nextPath = newDir.filePath(clean.mid(oldPrefix.size()));
        // 仅当旧文件已搬走、新文件已到位，或原本就是未下载的在线占位路径时切到新路径；
        // 若某单个文件迁移失败仍留在旧路径，不破坏它的本地引用
        if (QFileInfo::exists(clean) && !QFileInfo::exists(nextPath))
            continue;
        entry.path = nextPath;
        ++updated;
    }
    if (updated > 0)
        notifyListingChanged();
    return updated;
}

void FileStore::notifyListingChanged()
{
    emit listingChanged();
    emit changed();
}

void FileStore::setTags(int index, const QStringList &tags)
{
    if (index < 0 || index >= count() || m_files.at(index).tags == tags)
        return;
    FileEntry &file = m_files[index];
    file.tags = tags;
    const QString id = file.id;
    emit tagsChanged(id, tags);
    emit changed();
}

void FileStore::setSyncState(const QString &fileId, FileEntry::SyncState state)
{
    const int index = indexOf(fileId);
    if (index < 0 || m_files.at(index).syncState == state)
        return;
    m_files[index].syncState = state;
    emit syncStateChanged(fileId, state);
}

void FileStore::remove(int index)
{
    if (index < 0 || index >= count())
        return;
    m_files.removeAt(index);
    notifyListingChanged();
}

void FileStore::removeFiles(const QStringList &ids)
{
    const auto removed = m_files.removeIf([&ids](const FileEntry &file) { return ids.contains(file.id); });
    if (removed > 0)
        notifyListingChanged();
}

void FileStore::clear()
{
    m_files.clear();
    m_folders.clear();
    m_folderRemote.clear();
    m_folderLocal.clear();
    notifyListingChanged();
}

// 每个存成 {"id": "...", "name": "固件", "path": "E:/fw/app.bin", "tags": ["0x1234"], "transfer": {"protocol": "ymodem", ...}}
// 没有标签就不写 "tags"，以前的布局文件照样能读
//
// 文件夹也放在这个数组里(在最前面)：{"type": "folder", "name": "主控 Flash"}。
// 不另开一项，是因为方案、导出文件里都只带这一个数组，空文件夹也要跟着走
QJsonArray FileStore::toJson() const
{
    QJsonArray array;
    for (const QString &folder : folders()) {
        if (folder.isEmpty())
            continue;
        QJsonObject json{{"type", "folder"}, {"name", folder}};
        if (m_folderRemote.contains(folder))
            json.insert("remote", m_folderRemote.value(folder));  // 在线文件夹
        if (m_folderLocal.contains(folder))
            json.insert("local", m_folderLocal.value(folder));  // 关联本机目录
        array.append(json);
    }
    for (const FileEntry &file : m_files) {
        QJsonObject json{{"id", file.id}, {"name", file.name}, {"path", file.path}};
        if (!file.remote.isEmpty())
            json.insert("remote", file.remote);
        if (file.favorite)
            json.insert("favorite", true);
        if (file.savedAt > 0)
            json.insert("savedAt", double(file.savedAt));
        if (file.remoteGone)
            json.insert("remoteGone", true);
        if (file.hasLegacyOptions)  // 老版本设的传输方式原样留着(老流程还要用)
            json.insert("transfer", file.legacyOptions.toJson());
        if (!file.tags.isEmpty())
            json.insert("tags", QJsonArray::fromStringList(file.tags));
        if (!file.folder.isEmpty())
            json.insert("folder", file.folder);
        array.append(json);
    }
    return array;
}

void FileStore::loadJson(const QJsonArray &array)
{
    m_files.clear();
    m_folders.clear();
    m_folderRemote.clear();
    m_folderLocal.clear();
    for (const QJsonValue &value : array) {
        const QJsonObject json = value.toObject();
        if (json.value("type").toString() == QLatin1String("folder")) {
            const QString name = json.value("name").toString().trimmed();
            rememberFolder(name);
            if (!name.isEmpty() && !json.value("remote").toString().isEmpty())
                m_folderRemote.insert(name, json.value("remote").toString());
            if (!name.isEmpty() && !json.value("local").toString().isEmpty())
                m_folderLocal.insert(name, json.value("local").toString());
            continue;
        }
        FileEntry file;
        file.id = json.value("id").toString();
        file.name = json.value("name").toString();
        file.path = json.value("path").toString();
        file.remote = json.value("remote").toString();
        file.favorite = json.value("favorite").toBool();
        file.savedAt = qint64(json.value("savedAt").toDouble());
        file.remoteGone = json.value("remoteGone").toBool();
        file.folder = json.value("folder").toString().trimmed();
        for (const QJsonValue &tag : json.value("tags").toArray()) {
            const QString text = tag.toString().trimmed();
            if (!text.isEmpty() && !file.tags.contains(text))
                file.tags.append(text);
        }
        // 老版本在文件上设的传输方式：写坏了就用默认的，文件本身留着
        if (json.contains("transfer")) {
            file.hasLegacyOptions = true;
            TransferOptions::fromJson(json.value("transfer").toObject(), file.legacyOptions, nullptr);
        }
        if (file.id.isEmpty() || indexOf(file.id) >= 0)
            file.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        rememberFolder(file.folder);
        m_files.append(file);
    }
    // 在线文件夹外面的在线文件(老版本删在线文件夹时挪到外面的)：保存了的变本机文件，没保存的去掉
    for (int i = int(m_files.size()) - 1; i >= 0; --i)
        if (!isOnlineFolder(m_files.at(i).folder) && !settleOutsideOnline(m_files[i]))
            m_files.removeAt(i);
    notifyListingChanged();
}

QJsonArray FileStore::mergeJson(const QList<QJsonArray> &arrays)
{
    QJsonArray merged;
    QSet<QString> ids;
    QSet<QString> namePaths;
    QSet<QString> folders;
    QSet<QString> tags;
    for (const QJsonArray &array : arrays) {
        for (const QJsonValue &value : array) {
            QJsonObject json = value.toObject();
            if (json.value("type").toString() == QLatin1String("folder")) {
                const QString name = json.value("name").toString();
                if (!folders.contains(name)) {
                    folders.insert(name);
                    merged.append(json);
                }
                continue;
            }
            const QString id = json.value("id").toString();
            const QString namePath = json.value("name").toString() + QLatin1Char('\n') + json.value("path").toString();
            if ((!id.isEmpty() && ids.contains(id)) || namePaths.contains(namePath))
                continue;
            ids.insert(id);
            namePaths.insert(namePath);
            QJsonArray kept;
            for (const QJsonValue &tag : json.value("tags").toArray()) {
                const QString text = tag.toString().trimmed();
                if (text.isEmpty() || tags.contains(text))
                    continue;
                tags.insert(text);
                kept.append(text);
            }
            if (kept.isEmpty())
                json.remove("tags");
            else
                json.insert("tags", kept);
            merged.append(json);
        }
    }
    return merged;
}

namespace {

// 路径拆成一层一层(Windows 的 \ 也认)，比较时不分大小写
QStringList pathParts(const QString &path)
{
    QString normal = path;
    normal.replace(QLatin1Char('\\'), QLatin1Char('/'));
    return normal.toLower().split(QLatin1Char('/'), Qt::SkipEmptyParts);
}

// 两个路径从文件名往上数，有几层文件夹名一样(文件名本身不算)
int sameTail(const QStringList &a, const QStringList &b)
{
    int same = 0;
    for (qsizetype i = 2; i <= qMin(a.size(), b.size()); ++i) {
        if (a.at(a.size() - i) != b.at(b.size() - i))
            break;
        ++same;
    }
    return same;
}

} // namespace

int FileStore::missingCount() const
{
    int missing = 0;
    for (const FileEntry &file : m_files)
        missing += QFileInfo::exists(file.path) || !file.remote.isEmpty() ? 0 : 1;  // 在线文件可以重新下载
    return missing;
}

FileStore::Relink FileStore::findMissingIn(const QString &folder, int maxFiles) const
{
    Relink result;
    // 要找的文件名(小写) → 文件区里哪几个文件要它
    QHash<QString, QList<int>> wanted;
    for (int i = 0; i < m_files.size(); ++i) {
        if (QFileInfo::exists(m_files.at(i).path) || !m_files.at(i).remote.isEmpty())
            continue;  // 在线文件没下载不算丢了
        const QStringList parts = pathParts(m_files.at(i).path);
        if (parts.isEmpty())
            result.notFound.append(i);
        else
            wanted[parts.last()].append(i);
    }
    if (wanted.isEmpty())
        return result;

    // 不加 QDir::Hidden：系统认为隐藏的不列出来。点开头的文件夹(.git、.cache)再自己跳过一遍：
    // Windows 不按名字算隐藏(看文件属性)，macOS 上也不一定跳过
    QHash<QString, QStringList> candidates;
    const QDir root(folder);
    QDirIterator it(folder, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    int scanned = 0;
    while (it.hasNext()) {
        const QString path = it.next();
        const QStringList relative = root.relativeFilePath(path).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (std::any_of(relative.cbegin(), relative.cend(), [](const QString &part) { return part.startsWith(QLatin1Char('.')); }))
            continue;
        if (++scanned > maxFiles) {
            result.stopped = true;
            break;
        }
        const QString name = it.fileName().toLower();
        if (wanted.contains(name))
            candidates[name].append(path);
    }

    for (auto entry = wanted.cbegin(); entry != wanted.cend(); ++entry) {
        const QStringList paths = candidates.value(entry.key());
        for (int index : entry.value()) {
            if (paths.isEmpty()) {
                result.notFound.append(index);
                continue;
            }
            const QStringList old = pathParts(m_files.at(index).path);
            int best = -1;
            QString bestPath;
            bool tie = false;
            for (const QString &path : paths) {
                const int score = sameTail(old, pathParts(path));
                if (score > best) {
                    best = score;
                    bestPath = path;
                    tie = false;
                } else if (score == best) {
                    tie = true;
                }
            }
            if (tie)
                result.ambiguous.append(index);
            else
                result.found.append({index, bestPath});
        }
    }
    std::sort(result.found.begin(), result.found.end());
    std::sort(result.ambiguous.begin(), result.ambiguous.end());
    std::sort(result.notFound.begin(), result.notFound.end());
    return result;
}
