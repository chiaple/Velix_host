// 文件区：关联文件夹、在线文件夹里的新建、添加、删除、重命名落到真实文件上(具体做法在 FileAreaOps)。
// 导入的零散文件仍然只改文件区
#include "ui/filepanel.h"

#include "data/fileareaops.h"
#include "data/filestore.h"

#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

namespace {

QString trashName()
{
#ifdef Q_OS_MACOS
    return QObject::tr("废纸篓");
#else
    return QObject::tr("回收站");
#endif
}

}  // namespace

bool FilePanel::isSourceFolder(const QString &folder) const
{
    return m_areaOps->folderKind(folder) != FileAreaOps::Kind::Loose;
}

bool FilePanel::addToSource(const QStringList &paths, const QString &folder)
{
    if (!isSourceFolder(folder))
        return false;
    if (paths.isEmpty())
        return true;
    const bool online = m_areaOps->folderKind(folder) == FileAreaOps::Kind::Online;
    QPointer<FilePanel> self = this;
    m_areaOps->addPaths(paths, folder, [self, online, count = int(paths.size())](const QString &error, const QStringList &skipped) {
        if (!self)
            return;
        if (!error.isEmpty()) {
            QMessageBox::warning(self, online ? tr("上传失败") : tr("添加失败"), error);
            return;
        }
        if (!skipped.isEmpty()) {
            QMessageBox::information(self, online ? tr("上传") : tr("添加"),
                                     tr("以下项目已存在同名文件或文件夹，已跳过：\n%1").arg(skipped.join(QLatin1Char('\n'))));
            return;
        }
        self->showMessage(online ? tr("已上传 %n 项", nullptr, count) : tr("已复制 %n 项到电脑上的目录", nullptr, count));
    });
    return true;
}

bool FilePanel::newSourceFolder(const QString &parent)
{
    if (!isSourceFolder(parent))
        return false;
    const bool online = m_areaOps->folderKind(parent) == FileAreaOps::Kind::Online;
    bool ok = false;
    const QString prompt = online ? tr("在在线位置的「%1」中新建文件夹，名称：").arg(FileStore::folderName(parent))
                                  : tr("在电脑上的「%1」目录中新建文件夹，名称：").arg(FileStore::folderName(parent));
    const QString name = QInputDialog::getText(this, tr("新建文件夹"), prompt, QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return true;
    QPointer<FilePanel> self = this;
    m_areaOps->makeFolder(parent, name, [self](const QString &error) {
        if (self && !error.isEmpty())
            QMessageBox::warning(self, tr("未新建"), error);
    });
    return true;
}

bool FilePanel::renameSourceFolder(const QString &folder)
{
    if (!isSourceFolder(folder) || m_areaOps->isSourceRoot(folder))
        return false;
    const bool online = m_areaOps->folderKind(folder) == FileAreaOps::Kind::Online;
    bool ok = false;
    const QString oldName = FileStore::folderName(folder);
    const QString name = QInputDialog::getText(this, tr("重命名文件夹"),
                                               online ? tr("在线位置中的文件夹将一并重命名。新名称：")
                                                      : tr("电脑上的目录将一并重命名。新名称："),
                                               QLineEdit::Normal, oldName, &ok)
                             .trimmed();
    if (!ok || name.isEmpty() || name == oldName)
        return true;
    QPointer<FilePanel> self = this;
    const QString parent = FileStore::folderParent(folder);
    const QString renamed = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
    cancelRemoteSyncs(folder);
    m_areaOps->renameFolder(folder, name, [self, folder, renamed](const QString &error) {
        if (!self)
            return;
        if (!error.isEmpty()) {
            QMessageBox::warning(self, tr("未重命名"), error);
            return;
        }
        self->followFolderRename(folder, renamed);
    });
    return true;
}

bool FilePanel::removeSourceFolder(const QString &folder)
{
    if (!isSourceFolder(folder) || m_areaOps->isSourceRoot(folder))
        return false;
    const bool online = m_areaOps->folderKind(folder) == FileAreaOps::Kind::Online;
    const QString text =
        online ? tr("从在线位置删除文件夹「%1」及其中的全部内容？\n此操作将直接删除在线位置中的文件，无法撤销。")
                     .arg(FileStore::folderName(folder))
               : tr("删除文件夹「%1」？\n电脑上的这个目录(连同其中的文件)将移到%2。").arg(FileStore::folderName(folder), trashName());
    QMessageBox box(QMessageBox::Question, tr("删除文件夹"), text, QMessageBox::Cancel, this);
    QPushButton *confirm = box.addButton(tr("删除"), QMessageBox::AcceptRole);
    confirm->setProperty("role", "danger");
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != confirm)
        return true;
    cancelRemoteSyncs(folder);
    QPointer<FilePanel> self = this;
    m_areaOps->removeFolder(folder, [self, folder](const QString &error) {
        if (!self)
            return;
        if (!error.isEmpty()) {
            QMessageBox::warning(self, tr("未删除"), error);
            return;
        }
        self->remapFolderViews(folder);
        if (self->m_folder == folder || self->m_folder.startsWith(folder + QLatin1Char('/'))) {
            self->m_folder = FileStore::folderParent(folder);
            self->refresh();
        }
    });
    return true;
}

void FilePanel::renameSourceFile(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    const bool online = m_areaOps->fileKind(id) == FileAreaOps::Kind::Online;
    const QString oldName = online ? entry.remote.section(QLatin1Char('/'), -1) : QFileInfo(entry.path).fileName();
    QInputDialog dialog(this);
    dialog.setWindowTitle(tr("重命名"));
    dialog.setLabelText(online ? tr("在线位置中的文件将一并重命名。新文件名：") : tr("电脑上的文件将一并重命名。新文件名："));
    dialog.setTextValue(oldName);
    // 先选中扩展名前面的部分，跟系统文件管理器一样
    if (auto *edit = dialog.findChild<QLineEdit *>()) {
        const int dot = oldName.lastIndexOf(QLatin1Char('.'));
        QMetaObject::invokeMethod(edit, [edit, dot, size = int(oldName.size())] {
            edit->setSelection(0, dot > 0 ? dot : size);
        }, Qt::QueuedConnection);
    }
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString name = dialog.textValue().trimmed();
    if (name.isEmpty() || name == oldName)
        return;
    QPointer<FilePanel> self = this;
    m_areaOps->renameFile(id, name, [self](const QString &error) {
        if (self && !error.isEmpty())
            QMessageBox::warning(self, tr("未重命名"), error);
    });
}

void FilePanel::deleteFiles(const QStringList &ids, const QStringList &folders)
{
    // 这里的目录只能是同一真实目录下的子目录。连接根目录在文件区中只断开。
    QList<QPair<QString, QString>> sources;
    for (const auto &folder : folders) {
        if (!isSourceFolder(folder) || m_store->isSourceRoot(folder))
            return;
        const auto ref = m_store->isOnlineFolder(folder) ? m_store->onlineFolderRef(folder)
                                                         : m_store->folderLocalPath(folder);
        if (ref.isEmpty())
            return;
        sources.append(qMakePair(folder, ref));
    }
    int online = 0;
    int linked = 0;
    int loose = 0;
    QString single;
    for (const QString &id : ids) {
        const int index = m_store->indexOf(id);
        if (index < 0)
            continue;
        single = m_store->at(index).name;
        switch (m_areaOps->fileKind(id)) {
        case FileAreaOps::Kind::Online:
            ++online;
            break;
        case FileAreaOps::Kind::Linked:
            ++linked;
            break;
        case FileAreaOps::Kind::Loose:
            ++loose;
            break;
        }
    }
    const int total = online + linked + loose + int(folders.size());
    if (total == 0)
        return;
    QStringList lines;
    if (!folders.isEmpty()) {
        lines.append(tr("删除选中的 %1 个文件夹和 %2 个文件？包含所有子目录和文件。")
                         .arg(folders.size()).arg(ids.size()));
        lines.append(m_store->isOnlineFolder(folders.first())
                         ? tr("将直接删除在线位置中的内容，此操作无法撤销。")
                         : tr("电脑上的目录和文件将移到%1。").arg(trashName()));
    } else if (total == 1) {
        lines.append(online ? tr("从在线位置删除「%1」？此操作无法撤销。").arg(single)
                     : linked ? tr("删除「%1」？电脑上的文件将移到%2。").arg(single, trashName())
                              : tr("从文件区移除「%1」？电脑上的文件不会删除。").arg(single));
    } else {
        lines.append(tr("删除选中的 %n 个文件？", nullptr, total));
        if (online)
            lines.append(tr("%n 个在线文件将从在线位置删除，无法撤销。", nullptr, online));
        if (linked)
            lines.append(tr("%n 个关联文件夹中的文件将移到%1。", nullptr, linked).arg(trashName()));
        if (loose)
            lines.append(tr("%n 个导入的文件只从文件区移除，电脑上的文件不会删除。", nullptr, loose));
    }
    const bool real = !folders.isEmpty() || online + linked > 0;
    QMessageBox box(QMessageBox::Question, real ? tr("删除文件") : tr("移除文件"), lines.join(QLatin1Char('\n')),
                    QMessageBox::Cancel, this);
    QPushButton *confirm = box.addButton(real ? tr("删除") : tr("移除"), QMessageBox::AcceptRole);
    if (real)
        confirm->setProperty("role", "danger");
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != confirm)
        return;
    if (loose == total) {
        m_store->removeFiles(ids);
        return;
    }
    removeSourceItems(sources, ids);
}

void FilePanel::removeSourceItems(QList<QPair<QString, QString>> folders, const QStringList &ids)
{
    QPointer<FilePanel> self = this;
    if (!folders.isEmpty()) {
        const auto current = folders.takeFirst();
        const auto folder = current.first;
        // 在线删除要等待回调。期间若连接或目录被替换，不要继续删除新位置。
        const auto ref = m_store->isOnlineFolder(folder) ? m_store->onlineFolderRef(folder)
                                                         : m_store->folderLocalPath(folder);
        if (ref != current.second || !m_store->folders().contains(folder) || m_store->isSourceRoot(folder)) {
            showMessage(tr("文件夹已变更，已停止删除"), true);
            return;
        }
        cancelRemoteSyncs(folder);
        m_areaOps->removeFolder(folder, [self, folder, folders, ids](const QString &error) {
            if (!self)
                return;
            if (!error.isEmpty()) {
                QMessageBox::warning(self, tr("未全部删除"), error);
                return;
            }
            self->remapFolderViews(folder);
            QTimer::singleShot(0, self, [self, folders, ids] { self->removeSourceItems(folders, ids); });
        });
        return;
    }
    if (ids.isEmpty())
        return;
    m_areaOps->removeFiles(ids, [self](const QString &error) {
        if (self && !error.isEmpty())
            QMessageBox::warning(self, tr("未全部删除"), error);
    });
}

void FilePanel::uploadLooseFile(const QString &id)
{
    QPointer<FilePanel> self = this;
    m_areaOps->uploadLoose(id, [self](const QString &error) {
        if (!self)
            return;
        if (!error.isEmpty())
            QMessageBox::warning(self, tr("上传失败"), error);
        else
            self->showMessage(tr("已上传到在线位置"));
    });
}
