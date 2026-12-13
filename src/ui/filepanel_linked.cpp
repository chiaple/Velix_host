// 文件区：关联本机目录的文件夹(#14)。文件夹镜像电脑上的一个真实目录，增量同步、断开关联
#include "ui/filepanel.h"

#include "data/filestore.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileSystemWatcher>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>
#include <QUrl>

QString FilePanel::placeTarget(const QString &folder) const
{
    // 关联新目录、添加在线文件夹不嵌进关联 / 在线文件夹里：加在最上层那个旁边
    QString f = folder;
    while (!f.isEmpty() && m_store->isSourceFolder(f))
        f = FileStore::folderParent(f);
    return f;
}

void FilePanel::linkLocalFolder(const QString &parent)
{
    QSettings settings;
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择要关联的文件夹"),
                                                          settings.value("files/lastDir").toString());
    if (dir.isEmpty())
        return;
    settings.setValue("files/lastDir", dir);
    const QString folder = linkDirectory(dir, parent);
    if (!folder.isEmpty())
        openFolder(folder);
}

QString FilePanel::linkDirectory(const QString &dir, const QString &parent)
{
    const QString target = placeTarget(parent);
    const QString clean = QDir::cleanPath(QFileInfo(dir).absoluteFilePath());
    for (const QString &f : m_store->folders()) {
        if (m_store->folderLocalPath(f) == clean) {
            showMessage(tr("目录「%1」已关联到文件夹「%2」").arg(QDir::toNativeSeparators(clean), f), true);
            return QString();
        }
    }
    // 跟已关联的目录重叠(在它里面或包含它)：同一个文件会出现两次，在一处删除另一处也没了
    for (const QString &f : m_store->folders()) {
        if (m_store->linkedRoot(f) != f)
            continue;
        const QString other = m_store->folderLocalPath(f);
        if ((clean + QLatin1Char('/')).startsWith(other + QLatin1Char('/'))
            || (other + QLatin1Char('/')).startsWith(clean + QLatin1Char('/'))) {
            showMessage(tr("目录「%1」与已关联的「%2」重叠，不能再关联").arg(QDir::toNativeSeparators(clean),
                                                                            QDir::toNativeSeparators(other)),
                        true);
            return QString();
        }
    }
    QString base = QDir(clean).dirName();
    if (base.isEmpty())
        base = QDir::toNativeSeparators(clean).remove(QLatin1Char(':')).remove(QLatin1Char('\\')).remove(QLatin1Char('/'));
    if (base.isEmpty())
        base = tr("文件夹");
    base.replace(QLatin1Char('/'), QLatin1Char('_'));
    QString folder = m_store->addFolder(base, target);
    for (int n = 2; folder.isEmpty() && n < 1000; ++n)
        folder = m_store->addFolder(QStringLiteral("%1 (%2)").arg(base).arg(n), target);
    if (folder.isEmpty())
        return QString();
    m_store->setFolderLocalPath(folder, clean);
    const FileStore::LocalSyncResult result = m_store->syncLinkedFolder(folder);
    updateLinkedWatches();
    refresh();
    if (!result.error.isEmpty())
        showMessage(result.error, true);
    else
        showMessage(tr("已关联「%1」，添加了 %n 个文件", nullptr, result.added).arg(QDir::toNativeSeparators(clean)));
    return folder;
}

void FilePanel::refreshLinkedFolder(const QString &folder, bool manual)
{
    const QString root = m_store->linkedRoot(folder);
    if (root.isEmpty())
        return;
    const FileStore::LocalSyncResult result = m_store->syncLinkedFolder(root);
    if (!result.error.isEmpty()) {
        if (manual)
            QMessageBox::warning(this, tr("刷新失败"), result.error);
        else
            showMessage(result.error, true);
    } else if (manual || result.added > 0 || result.removed > 0) {
        showMessage(tr("「%1」已刷新：新增 %2 个，移除 %3 个").arg(FileStore::folderName(root)).arg(result.added).arg(result.removed));
    }
}

void FilePanel::refreshAllLinkedFolders()
{
    QStringList roots;
    for (const QString &f : m_store->folders())
        if (!m_store->folderLocalPath(f).isEmpty() && m_store->linkedRoot(f) == f)
            roots.append(f);
    for (const QString &root : std::as_const(roots))
        refreshLinkedFolder(root, false);
}

void FilePanel::unlinkLocalFolder(const QString &folder)
{
    const QString root = m_store->linkedRoot(folder);
    if (root.isEmpty())
        return;
    const QString prefix = root + QLatin1Char('/');
    int count = 0;
    for (int i = 0; i < m_store->count(); ++i)
        count += m_store->at(i).folder == root || m_store->at(i).folder.startsWith(prefix) ? 1 : 0;
    const QString text = tr("断开文件夹「%1」与本机目录的关联？\n文件夹及其中 %n 个文件将从文件区移除，电脑上的文件不受影响。",
                            nullptr, count)
                             .arg(FileStore::folderName(root));
    if (QMessageBox::question(this, tr("断开关联"), text) != QMessageBox::Yes)
        return;
    m_store->unlinkFolder(root);
    remapFolderViews(root);
}

void FilePanel::openLinkedDirectory(const QString &folder)
{
    const QString dir = m_store->folderLocalPath(folder);
    if (!dir.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void FilePanel::updateLinkedWatches()
{
    // 监视所有关联目录(连同子目录)：文件增删、改名时目录会变。最多 2000 个，再多靠流程运行前和手动刷新
    QStringList wanted;
    for (const QString &f : m_store->folders()) {
        const QString dir = m_store->folderLocalPath(f);
        if (!dir.isEmpty() && wanted.size() < 2000)
            wanted.append(dir);
    }
    const QStringList watched = m_dirWatcher->directories();
    QStringList stale;
    for (const QString &dir : watched)
        if (!wanted.contains(QDir::cleanPath(dir)))
            stale.append(dir);
    if (!stale.isEmpty())
        m_dirWatcher->removePaths(stale);
    QStringList fresh;
    for (const QString &dir : std::as_const(wanted))
        if (!watched.contains(dir) && QFileInfo(dir).isDir())
            fresh.append(dir);
    if (!fresh.isEmpty())
        m_dirWatcher->addPaths(fresh);
}
