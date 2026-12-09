#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class FileStore;
class RemoteFileOps;

// 文件区里的新建、添加、删除、重命名落到哪儿(界面无关，文件区面板用)。文件区有三种东西：
// - 关联的本机文件夹(#14)：操作电脑上的真实文件。删除移到回收站，添加是复制进目录，新建、重命名直接改目录
// - 在线文件夹(#10)：操作在线位置上的真实文件。添加是上传，删除、重命名、新建都在在线位置上做，成功了文件区再跟着改
// - 导入的零散文件(自己建的文件夹、添加进来的文件)：只改文件区，不碰电脑上的原文件
// 关联的那一层、在线文件夹最上层(连接进来的那个)是「根」：根的重命名只改文件区里的名字，删除是断开(面板处理)
class FileAreaOps : public QObject
{
    Q_OBJECT

public:
    enum class Kind { Loose, Linked, Online };
    using Done = std::function<void(const QString &error)>;

    FileAreaOps(FileStore *files, RemoteFileOps *remote, QObject *parent = nullptr);

    Kind folderKind(const QString &folder) const;
    Kind fileKind(const QString &fileId) const;
    bool isSourceRoot(const QString &folder) const;

    // 在 parent 里新建文件夹
    void makeFolder(const QString &parent, const QString &name, Done done);
    // 改文件名(newFileName 含扩展名)；只用于关联文件和在线文件
    void renameFile(const QString &fileId, const QString &newFileName, Done done);
    // 删除(按各自的种类)。一个个做，遇到失败就停下报错
    void removeFiles(const QStringList &ids, Done done);
    // 关联目录的子文件夹、在线文件夹的子文件夹：改真实位置的名字；其余只改文件区
    void renameFolder(const QString &folder, const QString &newName, Done done);
    // 关联目录的子文件夹移到回收站、在线文件夹的子文件夹在在线位置删除，文件区跟着去掉；根和普通文件夹不归这里
    void removeFolder(const QString &folder, Done done);
    // 电脑上的文件 / 文件夹放进关联文件夹(复制进目录)或在线文件夹(上传)。那里已有同名的跳过，skipped 里是跳过的名字
    using AddDone = std::function<void(const QString &error, const QStringList &skipped)>;
    void addPaths(const QStringList &paths, const QString &folder, AddDone done);
    // 在线文件夹里的零散文件(本机文件)上传到这个在线文件夹，成功后换成在线文件
    void uploadLoose(const QString &fileId, Done done);

    // 移到回收站(macOS 是废纸篓)。不行就报错，不直接删
    static bool moveToTrash(const QString &path, QString *error);
    // 测试用：换掉「移到回收站」(不往开发者自己的回收站里放东西)
    static void setTrashForTesting(std::function<bool(const QString &path)> trash);

signals:
    // 在线文件夹里新增了文件：文件区重新读这个在线文件夹
    void onlineFolderChanged(const QString &folder);
    // 正在上传 / 复制的进度文字(「正在上传 2/5：a.bin」)，做完是空字符串
    void progress(const QString &text);

private:
    FileStore *m_files;
    RemoteFileOps *m_remote;

    QString localDirOf(const QString &folder) const;
    void dropEntries(const QStringList &ids);  // 从文件区去掉，软件下载的本机副本一起删
    void addOnline(const QStringList &paths, const QString &folder, AddDone done);
    void addLinked(const QStringList &paths, const QString &folder, AddDone done);
};
