// 流程「文件操作」步骤(#13 阶段 4、5)：标签、移动、改名、收藏、移除、导入、上传、同步。
// 文件区里有三种文件(见 FileAreaOps)：关联本机文件夹、在线文件夹里的是真实文件，导入的零散文件只是记录。
// 只改记录的操作(标签、收藏)三种都能做；移动、移除只对导入的文件；改名对真实文件是改真实文件名；
// 导入到关联 / 在线文件夹是复制进目录 / 上传，三种文件不混放。
#include "automation/flowrunner.h"

#include <QDir>
#include <QFileInfo>

#include "data/fileareaops.h"
#include "data/filestore.h"
#include "data/remotefileops.h"

namespace Automation {

namespace {

bool isAction(const Step &step, const char *name)
{
    return step.fileAction == QLatin1String(name);
}

}  // namespace

FileAreaOps *FlowRunner::areaOps()
{
    if (!m_areaOps) {
        m_areaOps = new FileAreaOps(m_files, m_ops, this);
        connect(m_areaOps, &FileAreaOps::onlineFolderChanged, this, &FlowRunner::onlineFolderChanged);
    }
    return m_areaOps;
}

// 电脑上的路径：相对路径按测试记录文件夹(记录到表格、日志都写在那里)
QString FlowRunner::localPathOf(const QString &path) const
{
    if (path.isEmpty() || QFileInfo(path).isAbsolute())
        return QDir::cleanPath(path);
    return QDir::cleanPath(QDir(m_recordFolder.isEmpty() ? QDir::currentPath() : m_recordFolder).filePath(path));
}

// 按步骤找文件区里的文件；也认电脑上的路径(遍历电脑上文件夹时 ${F} 是路径)。
// 不在文件区、写了 importTo 时先导入到那个普通文件夹
int FlowRunner::findFileForStep(const Step &step, const QString &key, QString *error)
{
    QString findError;
    int index = resolveFile(step, &findError);
    if (index < 0 && !step.fileScoped && QFileInfo(key).isAbsolute())
        index = m_files->indexOfLocalPath(key);
    if (index >= 0)
        return index;
    if (!QFileInfo(key).isAbsolute()) {
        *error = tr("文件操作失败：%1").arg(findError);
        return -1;
    }
    if (!step.hasFileImportTo) {
        *error = tr("「%1」不在文件区中，请先将其添加到文件区，或设置「不在文件区时先导入到」")
                     .arg(QDir::toNativeSeparators(key));
        return -1;
    }
    const QString folder = expand(step.fileImportTo).trimmed();
    if (!importLoose(key, folder, error))
        return -1;
    return m_files->indexOfLocalPath(key);
}

// 电脑上的文件登记进普通文件夹(只记路径，不碰原文件)。已登记过同一路径的不重复
bool FlowRunner::importLoose(const QString &path, const QString &folder, QString *error)
{
    if (!QFileInfo(path).isFile()) {
        *error = tr("电脑上找不到文件「%1」").arg(QDir::toNativeSeparators(path));
        return false;
    }
    if (!folder.isEmpty() && !m_files->folders().contains(folder)) {
        *error = tr("文件区中没有文件夹「%1」").arg(folder);
        return false;
    }
    if (m_files->isSourceFolder(folder)) {
        *error = tr("「%1」是关联文件夹或在线文件夹，只能用「导入」复制或上传进去").arg(folder);
        return false;
    }
    if (m_files->indexOfLocalPath(path) >= 0)
        return true;
    FileEntry entry;
    entry.name = QFileInfo(path).fileName();
    entry.path = path;
    entry.folder = folder;
    m_files->add(entry);
    emit logMessage(tr("已将「%1」导入到文件区%2")
                        .arg(QDir::toNativeSeparators(path),
                             folder.isEmpty() ? QString() : tr("文件夹「%1」").arg(folder)));
    return true;
}

// 异步的文件操作(改真实文件名、复制进关联目录、上传)：等它做完再往下；停止流程时换代号，回来的结果不认
void FlowRunner::waitFileOp(const Step &step, const std::function<void(const std::function<void(const QString &)> &)> &start,
                            const std::function<void()> &onSuccess)
{
    m_waiting = Waiting::Prepare;
    m_prepareActivity = tr("处理文件");
    m_waitClock.start();
    m_waitLimitMs = 0;
    const quint64 generation = ++m_prepareGeneration;
    start([this, &step, generation, onSuccess](const QString &error) {
        if (generation != m_prepareGeneration || m_waiting != Waiting::Prepare)
            return;
        m_waiting = Waiting::None;
        if (!error.isEmpty())
            failFileStep(step, error);
        else if (onSuccess)
            onSuccess();
        advance();
    });
}

bool FlowRunner::runFileStep(const Step &step, QString *error)
{
    const QString key = expand(step.file).trimmed();
    if (!m_files) {
        *error = tr("文件区不可用，无法处理「%1」").arg(key);
        return false;
    }
    const QString to = expand(step.fileTo).trimmed();

    if (isAction(step, "sync")) {  // 刷新已在 prepareFiles 里做完
        emit logMessage(tr("已同步文件夹「%1」").arg(to));
        return true;
    }
    if (isAction(step, "import"))
        return importFile(step, key, to, error);
    if (isAction(step, "upload"))
        return uploadFile(step, key, to, error);

    const int index = findFileForStep(step, key, error);
    if (index < 0)
        return false;
    FileEntry entry = m_files->at(index);
    const bool real = m_files->isSourceFolder(entry.folder) || !entry.remote.isEmpty();
    if (!step.saveAs.isEmpty())
        assign(step.saveAs, entry.id);

    if (isAction(step, "favorite") || isAction(step, "unfavorite")) {
        const bool favorite = isAction(step, "favorite");
        m_files->setFavorite(entry.id, favorite);
        emit logMessage(favorite ? tr("已收藏文件「%1」").arg(entry.name) : tr("已取消收藏文件「%1」").arg(entry.name));
        return true;
    }
    if (isAction(step, "move")) {
        if (!to.isEmpty() && !m_files->folders().contains(to)) {
            *error = tr("文件区中没有文件夹「%1」").arg(to);
            return false;
        }
        if (real) {
            *error = tr("「%1」在关联文件夹或在线文件夹中，是真实文件，不能在文件区中移动").arg(entry.name);
            return false;
        }
        if (!m_files->canMoveTo(entry, to)) {
            *error = tr("「%1」是关联文件夹或在线文件夹，导入的文件不能移入").arg(to);
            return false;
        }
        if (entry.folder == to) {
            emit logMessage(tr("文件「%1」已在文件夹「%2」中").arg(entry.name, to));
            return true;
        }
        entry.folder = to;
        m_files->update(index, entry);
        emit logMessage(tr("文件「%1」已移到%2").arg(entry.name, to.isEmpty() ? tr("顶层") : tr("文件夹「%1」").arg(to)));
        return true;
    }
    if (isAction(step, "remove")) {
        if (real) {
            *error = tr("「%1」在关联文件夹或在线文件夹中，移除会删除真实文件，流程中不执行此操作").arg(entry.name);
            return false;
        }
        m_files->removeFiles({entry.id});
        emit logMessage(tr("已从文件区移除「%1」(电脑上的文件未删除)").arg(entry.name));
        return true;
    }
    if (isAction(step, "rename")) {
        if (to.contains(QLatin1Char('/')) || to.contains(QLatin1Char('\\'))) {
            *error = tr("新名称「%1」不能包含 / 或 \\").arg(to);
            return false;
        }
        if (!real) {  // 导入的文件：只改文件区里显示的名字
            const QString old = entry.name;
            entry.name = to;
            m_files->update(index, entry);
            emit logMessage(tr("文件「%1」已改名为「%2」").arg(old, to));
            return true;
        }
        // 真实文件：改电脑上 / 在线位置的文件名。没写扩展名时保留原来的
        QString fileName = to;
        const QString oldSuffix = QFileInfo(entry.path.isEmpty() ? entry.name : entry.path).suffix();
        if (QFileInfo(fileName).suffix().isEmpty() && !oldSuffix.isEmpty())
            fileName += QLatin1Char('.') + oldSuffix;
        const QString id = entry.id;
        const QString old = entry.name;
        waitFileOp(step, [this, id, fileName](const std::function<void(const QString &)> &done) {
            areaOps()->renameFile(id, fileName, done);
        }, [this, old, fileName] { emit logMessage(tr("文件「%1」已改名为「%2」").arg(old, fileName)); });
        return true;
    }
    return runTagStep(step, index, error);
}

// 导入：电脑上的文件放进文件区文件夹。普通文件夹只登记；关联文件夹复制进目录；在线文件夹上传
bool FlowRunner::importFile(const Step &step, const QString &key, const QString &to, QString *error)
{
    const QString path = localPathOf(key);
    if (!to.isEmpty() && !m_files->folders().contains(to)) {
        *error = tr("文件区中没有文件夹「%1」").arg(to);
        return false;
    }
    if (!m_files->isSourceFolder(to)) {
        if (!importLoose(path, to, error))
            return false;
        if (!step.saveAs.isEmpty())
            assign(step.saveAs, m_files->at(m_files->indexOfLocalPath(path)).id);
        return true;
    }
    if (!QFileInfo::exists(path)) {
        *error = tr("电脑上找不到文件「%1」").arg(QDir::toNativeSeparators(path));
        return false;
    }
    if (m_files->isOnlineFolder(to) && !m_ops) {
        *error = tr("在线位置不可用，无法上传到「%1」").arg(to);
        return false;
    }
    const QString name = QFileInfo(path).fileName();
    waitFileOp(step, [this, path, to, name](const std::function<void(const QString &)> &done) {
        areaOps()->addPaths({path}, to, [done, to, name](const QString &error, const QStringList &skipped) {
            done(error.isEmpty() && !skipped.isEmpty() ? tr("文件夹「%1」中已有同名文件「%2」，未导入").arg(to, name) : error);
        });
    }, [this, &step, to, name] {
        emit logMessage(m_files->isOnlineFolder(to) ? tr("已将「%1」上传到在线文件夹「%2」").arg(name, to)
                                                    : tr("已将「%1」复制到关联文件夹「%2」").arg(name, to));
        if (!step.saveAs.isEmpty()) {  // 在线文件要等重新读取后才有编号，先存名字
            QString id = name;
            for (int i = 0; i < m_files->count(); ++i)
                if (m_files->at(i).folder == to && QFileInfo(m_files->at(i).path).fileName() == name)
                    id = m_files->at(i).id;
            assign(step.saveAs, id);
        }
    });
    return true;
}

// 上传：文件区的文件或电脑上的文件(测试记录、日志)传到在线文件夹，同名覆盖，传完重新读那个文件夹
bool FlowRunner::uploadFile(const Step &step, const QString &key, const QString &to, QString *error)
{
    if (!m_files->isOnlineFolder(to)) {
        *error = tr("「%1」不是在线文件夹").arg(to);
        return false;
    }
    if (!m_ops) {
        *error = tr("在线位置不可用，无法上传到「%1」").arg(to);
        return false;
    }
    QString local = localPathOf(key);
    if (!QFileInfo(local).isFile()) {
        QString findError;
        const int index = resolveFile(step, &findError);
        if (index < 0) {
            *error = tr("找不到要上传的文件「%1」(电脑上和文件区中都没有)").arg(key);
            return false;
        }
        local = m_files->at(index).path;
        if (!QFileInfo(local).isFile()) {
            *error = tr("「%1」没有本机副本，无法上传").arg(m_files->at(index).name);
            return false;
        }
    }
    const QString remoteDir = m_files->onlineFolderRef(to);
    const QString name = QFileInfo(local).fileName();
    waitFileOp(step, [this, local, remoteDir](const std::function<void(const QString &)> &done) {
        m_ops->uploadFile(local, remoteDir, done);
    }, [this, name, to] {
        emit logMessage(tr("已将「%1」上传到在线文件夹「%2」").arg(name, to));
        emit onlineFolderChanged(to);  // 文件区面板重新读这个在线文件夹
    });
    return true;
}

// 标签：先按 set 覆盖(或 remove / removePrefix 移除)，再添加；同一标签只能在一个文件上，冲突按 onConflict 处理
bool FlowRunner::runTagStep(const Step &step, int index, QString *error)
{
    FileEntry entry = m_files->at(index);
    const QStringList before = entry.tags;
    QStringList tags;
    QStringList removeList;
    for (const QString &tag : step.tagsRemove)
        removeList.append(expand(tag).trimmed());
    const QString prefix = expand(step.tagRemovePrefix).trimmed();
    const bool overwrite = !step.tagsSet.isEmpty() || (step.tagsAdd.isEmpty() && step.tagsRemove.isEmpty() && prefix.isEmpty());
    if (!overwrite) {
        for (const QString &tag : std::as_const(entry.tags)) {
            if (removeList.contains(tag))
                continue;
            if (!prefix.isEmpty() && tag.startsWith(prefix, Qt::CaseInsensitive))
                continue;
            tags.append(tag);
        }
    }
    QStringList wanted;
    for (const QString &raw : step.tagsSet + step.tagsAdd)
        wanted.append(expand(raw).trimmed());
    // 先把要加的标签都查一遍冲突，报错时文件区一点不改
    QStringList adding;
    QList<int> owners;
    for (const QString &tag : std::as_const(wanted)) {
        if (tag.isEmpty() || tags.contains(tag) || adding.contains(tag))
            continue;
        const int owner = m_files->tagOwner(tag, entry.id);
        if (owner >= 0) {
            if (step.tagConflict == Step::TagConflict::Fail) {
                *error = tr("标签「%1」已在文件「%2」上(同一标签只能标在一个文件上)").arg(tag, m_files->at(owner).name);
                return false;
            }
            if (step.tagConflict == Step::TagConflict::Skip) {
                emit logMessage(tr("标签「%1」已在文件「%2」上，跳过").arg(tag, m_files->at(owner).name),
                                QStringLiteral("warning"));
                continue;
            }
            if (step.tagConflict == Step::TagConflict::Suffix) {
                QString unique;
                for (int n = 2;; ++n) {
                    const QString candidate = QStringLiteral("%1-%2").arg(tag).arg(n);
                    if (!tags.contains(candidate) && !adding.contains(candidate)
                        && m_files->tagOwner(candidate, entry.id) < 0) {
                        unique = candidate;
                        break;
                    }
                }
                adding.append(unique);
                owners.append(-1);
                continue;
            }
        }
        adding.append(tag);
        owners.append(owner);
    }
    for (int i = 0; i < adding.size(); ++i) {
        if (owners.at(i) < 0)
            continue;
        FileEntry other = m_files->at(owners.at(i));
        other.tags.removeAll(adding.at(i));
        m_files->update(owners.at(i), other);
        emit logMessage(tr("标签「%1」从文件「%2」转移过来").arg(adding.at(i), other.name));
    }
    tags.append(adding);
    if (tags == before) {
        emit logMessage(tr("文件「%1」的标签无需改动(%2)").arg(entry.name, tags.join(QStringLiteral(", "))));
        return true;
    }
    entry.tags = tags;
    m_files->update(index, entry);
    emit logMessage(tr("文件「%1」的标签：%2").arg(entry.name, tags.isEmpty() ? tr("(无)") : tags.join(QStringLiteral(", "))));
    return true;
}

}  // namespace Automation
