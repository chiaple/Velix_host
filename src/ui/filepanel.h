#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QVariantMap>
#include <QWidget>

#include <functional>

#include "ui/filebrowserdelegate.h"

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QMimeData;
class QPushButton;
class QTimer;
class QToolButton;
class Breadcrumb;
class FileStore;
class QFileSystemWatcher;
class RemoteFileOps;
class FileAreaOps;
class RemoteFolderSync;
struct FileEntry;
class RemoteConnectionStore;

// 侧边栏「文件」标签页：与工作台「文件管理器」控件同一套交互和样式，
// 支持路径面包屑浏览、方格 / 列表视图(Ctrl+滚轮缩放)、仅看收藏、本地与在线文件夹管理
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    using View = FileBrowserDelegate::View;
    using Save = FileBrowserDelegate::Save;

    explicit FilePanel(FileStore *store, QWidget *parent = nullptr);

    QJsonObject exportConfig(bool includeSensitive) const;
    void importConfig(const QJsonObject &config);

    View view() const { return m_view; }
    void setView(View view);
    QStringList selectedFileIds() const;
    QString folder() const { return m_folder; }
    void openFolder(const QString &folder);
    void showMessage(const QString &text, bool error = false);

    // 先选文件，再起名字、选传输方式。命令行的「添加文件…」也调它。folder：放进哪个文件夹(空的是未分类)
    void addFile(const QString &folder = QString());
    // 添加电脑上的整个文件夹：选一个文件夹，在 folder 里建同名的文件区文件夹，子文件夹照搬，里面的文件都加进来
    void addLocalFolder(const QString &folder = QString());
    // 不弹窗，直接导入 dir(拖进来的文件夹也用它)。同名文件夹已有就并进去，已经添加过的文件(同一路径)不重复。
    // 返回新添加的文件数
    int importDirectory(const QString &dir, const QString &folder = QString());
    // 添加一批电脑上的路径(拖进来的、选好的)：文件夹整个导入；只有一个文件时弹编辑窗口起名字，多个直接加
    void addPaths(const QStringList &paths, const QString &folder = QString());
#ifdef Q_OS_MACOS
    // macOS：系统「打开」面板里文件、文件夹一起选
    void addFilesOrFolders(const QString &folder = QString());
#endif
    // 「在线位置」窗口(#10)：浏览 WebDAV 等，选中的文件下载到本机缓存后加进 folder
    void openRemote(const QString &folder = QString());
    // 在线文件夹实时读取：读在线文件夹这一层，让文件区跟在线的一致(新增的补上、在线删掉的去掉)；
    // 在后台读，进度写在文件夹项和底部状态栏上。
    // manual：用户点了「刷新」——不管刚读过没有都读，出错弹窗；否则 30 秒内读过就不再读。
    RemoteFolderSync *refreshRemoteFolder(const QString &folder, bool manual = false,
                                          std::function<void(const QString &)> done = {});
    // 批量校验文件夹：在线文件夹先递归读完整个目录树，读完再发 checksumFolderRequested，
    // 避免未展开的子文件夹里文件还没进文件区、被漏掉
    void checksumFolder(const QString &folder);
    // 批量校验文件：在线文件先下载到本机缓存，再发 checksumFilesRequested
    void checksumFiles(const QStringList &ids);
    // 在线文件夹里刚上传、新建、删除过：马上重新读(不受 30 秒限制)，正在读的读完再读一次
    void rereadAfterChange(const QString &folder);
    // 在线文件保存到本机 / 释放本机副本 / 云端已删除的传回云端(文件管理器控件也用)
    void saveToLocal(const QString &id) { updateFromRemote(id); }
    void saveOnlineFile(const QString &id, std::function<void(const QString &)> done) { updateFromRemote(id, done); }
    void releaseLocal(const QString &id) { releaseLocalCopy(id); }
    void uploadToCloud(const QString &id) { uploadBack(id); }
    // 关联本机目录(#14)：选一个目录，在 parent 旁边建同名文件夹镜像它(子目录、文件跟着电脑上的目录走)
    void linkLocalFolder(const QString &parent = QString());
    // 不弹窗，直接关联 dir(测试也用)。返回建好的文件夹，失败返回空
    QString linkDirectory(const QString &dir, const QString &parent = QString());
    // 按电脑上的目录重新同步(folder 是关联文件夹或它的子文件夹)。manual：用户点的，出错弹窗
    void refreshLinkedFolder(const QString &folder, bool manual = false);
    // 所有关联本机目录的文件夹都同步一遍(流程运行前调用)
    void refreshAllLinkedFolders();
    // 在线文件的上传 / 下载(流程步骤也用这一个，同一文件不会同时上传两次)
    RemoteFileOps *remoteOps() const { return m_ops; }
    // 填充多选移动目标菜单，校验不通过时返回 false（便于界面与单元测试共用）
    bool populateMoveMenu(QMenu *menu);

signals:
    void sendRequested(const QString &fileId);
    // 双击了一个视频文件(非多选)：主窗口放到工作台的视频播放器里
    void fileActivated(const QString &fileId);
    // 右键「校验文件…」、多选栏「校验…」/ 文件夹「批量校验文件夹…」(连同子文件夹)：主窗口交给校验计算器
    void checksumFilesRequested(const QStringList &fileIds);
    void checksumFolderRequested(const QString &folder);

protected:
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void refresh();
    void scheduleRefresh();
    void applyView();
    QString viewKey() const;
    void remapFolderViews(const QString &folder, const QString &target = {});
    void updateFavoritesIcon();
    void setThumbSize(int size);
    void updateFolderBar();
    void updateStatus();
    void activate(QListWidgetItem *item);
    void showContextMenu(const QPoint &pos);
    void fillAreaMenu(QMenu *menu, bool includeFolderActions);
    void fillFolderMenu(QMenu *menu, const QString &folder, bool includeOpen);
    void fillFileMenu(QMenu *menu, const QString &id);
    void downloadForChecksum(const QStringList &ids, int index, std::function<void()> done);

    QString fileInfoText(const FileEntry &entry, bool *missing);
    void edit(const QString &id, const QString &newPath = QString(), const QString &folder = QString());
    void newFolder(const QString &parent = QString());
    void renameFolder(const QString &folder);
    void followFolderRename(const QString &folder, const QString &renamed);
    void removeFolder(const QString &folder);
    // 关联文件夹、在线文件夹里的操作落到真实文件上(filepanel_source.cpp)。返回 false 表示不是这两种，照旧只改文件区
    bool isSourceFolder(const QString &folder) const;
    bool addToSource(const QStringList &paths, const QString &folder);
    bool newSourceFolder(const QString &parent);
    bool renameSourceFolder(const QString &folder);
    bool removeSourceFolder(const QString &folder);
    void renameSourceFile(const QString &id);
    void deleteFiles(const QStringList &ids, const QStringList &folders = {});
    void uploadLooseFile(const QString &id);

    bool hasDropUrls(const QMimeData *mime) const;
    bool canDropInto(const QString &targetFolder, const QMimeData *mime) const;
    void setDropHighlightItem(QListWidgetItem *item);
    void clearAllDropHighlights();
    void dropInto(const QMimeData *mime, const QString &folder);
    void afterDrag(std::function<void()> action);

    void remove(const QString &id);
    void updateFromRemote(const QString &id, std::function<void(const QString &)> done = {});
    void saveFolderLocally(const QString &folder);
    void saveNextInFolder(const QString &folder);
    void releaseFolderLocally(const QString &folder);
    void uploadBack(const QString &id, bool quiet = false);
    void syncFolderToRemote(const QString &folder);
    void updateWatchedCopies();
    void localCopyChanged(const QString &path);
    void queueSync(const QString &id);
    void disconnectRemoteFolder(const QString &folder);
    QString placeTarget(const QString &folder) const;
    void unlinkLocalFolder(const QString &folder);
    void openLinkedDirectory(const QString &folder);
    void updateLinkedWatches();
    void cancelRemoteSyncs(const QString &folder);
    void saveAction(const QString &id, int state);

    struct FolderSaveState
    {
        int online = 0;  // 文件夹(连同子文件夹)里的在线文件
        int saved = 0;   // 其中本机副本在的
        QStringList unsaved;
    };
    FolderSaveState folderSaveState(const QString &folder) const;
    void releaseLocalCopy(const QString &id);
    void showMissingFiles();

    void setSelecting(bool on);
    QStringList selectedFolders() const;
    void checksumSelected();
    void prepareChecksumFolders(QStringList folders, std::function<void()> done);
    void removeAreaItems(const QStringList &folders, const QStringList &ids);
    void removeSourceItems(QList<QPair<QString, QString>> folders, const QStringList &ids);
    void refreshSelection();
    void moveSelected();
    void moveSelectionTo(QString target);
    void deleteSelected();
    void setSyncNote(const QString &folder, const QString &note, const QString &error = QString());

    FileStore *m_store;
    RemoteConnectionStore *m_remote;
    RemoteFileOps *m_ops;
    FileAreaOps *m_areaOps;
    // 在线文件的本机副本：被改了就安排自动上传
    QFileSystemWatcher *m_watcher;
    QSet<QString> m_pendingLinked;
    QTimer *m_syncTimer;
    // 关联本机目录(#14)：监视目录，有增删就等 0.8 秒(批量复制时不连续刷新)再同步
    QFileSystemWatcher *m_dirWatcher;
    QTimer *m_linkTimer;
    QSet<QString> m_pendingSync;
    View m_view = View::Grid;
    View m_defaultView = View::Grid;
    QVariantMap m_folderViews;
    enum class SortBy { Name, Modified, Type, Size };
    SortBy m_sortBy = SortBy::Name;
    bool m_sortDescending = false;
    void fillSortMenu(QMenu *menu);
    void setSortOrder(SortBy by, bool descending);
    QString m_folder;
    bool m_favoritesOnly = false;
    int m_thumbSize = 116;

    QSet<QString> m_updating;
    bool m_dirty = false;
    QTimer *m_refreshCooldown = nullptr;
    QTimer *m_watchCooldown = nullptr;
    bool m_watchDirty = false;
    QSet<QString> m_syncingFolders;
    QHash<QString, QPointer<RemoteFolderSync>> m_activeSyncs;

    struct SpeedSample
    {
        QElapsedTimer timer;
        qint64 bytes = 0;
        qint64 lastUpdate = 0;
        qint64 received = -1;
        qint64 total = -1;
    };
    QHash<QString, SpeedSample> m_speed;
    struct FolderSaveJob
    {
        QPointer<RemoteFolderSync> sync;
        QStringList queue;
        int total = 0;
        int failed = 0;
        bool cancelled = false;
        QStringList errors;
    };
    QHash<QString, FolderSaveJob> m_folderSaving;

    bool m_dragging = false;
    QList<std::function<void()>> m_afterDrag;
    QPoint m_pressPos;
    QListWidgetItem *m_pressItem = nullptr;
    QListWidgetItem *m_dropItem = nullptr;

    QHash<QString, qint64> m_lastRefresh;
    QSet<QString> m_resyncAfter;  // 读取期间在线文件夹又有改动：读完再读一次
    QHash<QString, QString> m_syncNotes;
    QHash<QString, QString> m_syncErrors;

    struct CrcCache
    {
        qint64 size;
        QDateTime modified;
        quint32 crc;
    };
    QHash<QString, CrcCache> m_crc;
    QSet<QString> m_crcPending;
    static constexpr qint64 kSyncCrcBytes = 4 * 1024 * 1024;

    QToolButton *m_up = nullptr;
    Breadcrumb *m_path = nullptr;
    QToolButton *m_folderSave = nullptr;
    QToolButton *m_folderMore = nullptr;
    QMenu *m_folderMenu = nullptr;

    QLineEdit *m_search = nullptr;
    QWidget *m_normalBar = nullptr;
    QToolButton *m_favorites = nullptr;
    QToolButton *m_grid = nullptr;
    QToolButton *m_list = nullptr;
    QToolButton *m_addButton = nullptr;
    QToolButton *m_remoteButton = nullptr;

    QWidget *m_selectBar = nullptr;
    QPushButton *m_selectAll = nullptr;
    QPushButton *m_moveSelected = nullptr;
    QPushButton *m_checksumSelected = nullptr;
    QPushButton *m_deleteSelected = nullptr;

    QLabel *m_hint = nullptr;
    QListWidget *m_items = nullptr;
    QHash<QString, QListWidgetItem *> m_fileItems;
    QLabel *m_status = nullptr;
    QString m_message;
    bool m_messageError = false;
    QTimer *m_messageTimer = nullptr;
    bool m_selecting = false;
};
