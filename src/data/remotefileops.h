#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class FileStore;
class RemoteConnectionStore;
class RemoteFs;

// 文件区在线文件的上传 / 下载(#10、#13)，界面无关：文件区面板、流程步骤共用。
// - upload：把本机副本(下载后在本机改过的)覆盖到在线位置，成功后记下新的修改时间，不再算「本机已修改」
// - download：下载到本机缓存，成功后条目的 path 指向缓存
// - uploadFile：把电脑上任意文件上传到在线文件夹(流程把测试记录、日志回传在线目录)
// 同一个文件同时只做一件事；回调里 error 为空表示成功
class RemoteFileOps : public QObject
{
    Q_OBJECT

public:
    using Done = std::function<void(const QString &error)>;

    RemoteFileOps(FileStore *files, RemoteConnectionStore *connections, QObject *parent = nullptr);

    bool busy(const QString &fileId) const { return m_jobs.contains(fileId); }
    RemoteConnectionStore *connections() const { return m_connections; }
    void upload(const QString &fileId, Done done);
    void download(const QString &fileId, Done done);
    // remoteDir 是 "<连接编号>:<在线目录>"(文件区在线文件夹的 folderRemote)
    void uploadFile(const QString &localFile, const QString &remoteDir, Done done);
    // 改动在线位置(文件区在线文件夹里的新建、删除、重命名)：ref 是 "<连接编号>:<在线路径>"
    void makeDir(const QString &ref, Done done);
    void removeRemote(const QString &ref, bool isDir, Done done);
    void renameRemote(const QString &ref, const QString &newPath, bool isDir, Done done);
    void cancelAll();
    // 测试用：按连接编号造在线位置访问(不经连接列表)
    void setFsFactoryForTesting(std::function<RemoteFs *(const QString &connectionId, QObject *parent)> factory)
    {
        m_factory = std::move(factory);
    }

signals:
    void busyChanged(const QString &fileId);

private:
    RemoteFs *open(const QString &connectionId, QString *error);
    void finish(const QString &fileId);
    void change(const QString &ref, const std::function<void(RemoteFs *fs, const QString &path)> &start, Done done);

    FileStore *m_files;
    RemoteConnectionStore *m_connections;
    QHash<QString, QPointer<RemoteFs>> m_jobs;
    std::function<RemoteFs *(const QString &, QObject *)> m_factory;  // 文件编号(上传任意文件时是本机路径) → 正在用的连接
};
