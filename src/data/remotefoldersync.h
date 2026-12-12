#pragma once

#include <QList>
#include <QObject>
#include <QStringList>

#include "comm/remotefs.h"

class FileStore;
class RemoteConnectionStore;
struct RemoteRef;

// 在线文件夹(#10)：把在线位置里的一个文件夹(连同子文件夹)整个添加到文件区，都是在线文件(不下载)。
// 文件区里建一个同名文件夹跟它关联(FileStore::folderRemote)，以后「与在线文件夹同步」把新增的文件补上。
//
// 先 start() 一层层列出所有文件(一次只列一个文件夹，列完一个再列下一个)，finished 给出全部文件；
// 再 apply() 放进文件区：在线的子文件夹对应文件区的子文件夹，已经添加过的(同一个在线文件)不重复。
//
// 实时模式(setRecursive(false)，文件区展开在线文件夹时用)：只列这一层，finished 里文件和子文件夹都有；
// applyLive() 让文件区的这一层跟在线的一致：补上新增的、去掉在线已经没有的，子文件夹关联各自的在线文件夹，
// 展开时再读(不用一次把整棵树读完)
class RemoteFolderSync : public QObject
{
    Q_OBJECT

public:
    static constexpr int kListTimeoutMs = 20000;  // 列一个文件夹多久没回音算连不上(在线位置关了、网断了)
    static constexpr int kMaxFiles = 5000;  // 太多了停下(finished 里说明)，免得误选整个硬盘卡很久
    static constexpr int kMaxDepth = 8;

    // fs 由调用方管(可以跟别的操作共用)；rootPath 是在线路径，从 "/" 开始
    RemoteFolderSync(RemoteFs *fs, const QString &rootPath, QObject *parent = nullptr);
    void start();
    void cancel();
    void setRecursive(bool on) { m_recursive = on; }
    void setListTimeout(int ms);  // 测试里改短

    // 隐藏文件(名字以 . 开头：.DS_Store、._xxx 这类)不添加
    static bool isHidden(const QString &name);
    // files 里的文件放进 store 的 folder 文件夹；返回新添加的个数。
    // 文件夹不存在会建；在线路径不在 rootPath 下的跳过
    static int apply(FileStore *store, const QString &folder, const QString &connectionId,
                     const QString &rootPath, const QList<RemoteItem> &files, bool *statsChanged = nullptr);
    // 实时模式：items 是 rootPath 这一层(文件和子文件夹)。folder 里的在线文件、关联的子文件夹
    // 跟 items 对齐：新增的加进来，在线已删除的移除(子文件夹连同里面的在线文件一起去掉)。
    // 用户自己放进来的本机文件、别处的在线文件不动；在线删了但已保存到本机的留着，变成本机文件
    // (所在的子文件夹在线删了时挪到上一层)。返回新增、移除、留下的文件数
    struct LiveResult
    {
        int added = 0;
        int removed = 0;
        int kept = 0;  // 在线已删除、但已保存到本机的：留下来变成本机文件
        int renamed = 0;  // 在线改了名的：原来的记录(标签等)跟过去
    };
    static LiveResult applyLive(FileStore *store, const QString &folder, const QString &connectionId,
                                const QString &rootPath, const QList<RemoteItem> &items);
    static int followRenames(FileStore *store, const QString &folder, const QString &connectionId,
                             const QString &root, const QList<RemoteItem> &files);

    // 一步到位：按 ref 的连接造一个 RemoteFs，列完放进 store 的 folder，发 done(之后自己释放)。
    // 连接删了、暂不支持返回 nullptr，error 里写原因。接好 done 再调 start()
    // live：实时模式(只读这一层，applyLive)，done 之后 removed() 是移除的个数
    static RemoteFolderSync *create(RemoteConnectionStore *connections, const RemoteRef &ref, FileStore *store,
                                    const QString &folder, QObject *parent, QString *error, bool live = false);
    int removed() const { return m_removed; }
    int kept() const { return m_kept; }  // 在线已删除、留作本机文件的个数

signals:
    void progress(int folders, int files);
    // error 不空：列某个文件夹失败了(已列出的照样在 files 里)；truncated：文件太多，没列完
    void finished(const QList<RemoteItem> &files, const QString &error, bool truncated);
    // create 造的：已放进文件区，added 是新添加的个数
    void done(int added, const QString &error, bool truncated);

private:
    void listNext();
    void onListed(const QString &path, const QList<RemoteItem> &items, const QString &error);

    RemoteFs *m_fs;
    QString m_root;
    QStringList m_pending;  // 还没列的文件夹
    QString m_current;
    QList<RemoteItem> m_files;
    int m_folders = 0;
    bool m_running = false;
    bool m_recursive = true;
    int m_removed = 0;
    int m_kept = 0;
    class QTimer *m_timeout = nullptr;
};
