#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QWidget>

#include <functional>

class QMimeData;

class QLabel;
class QPushButton;
class QToolButton;
class FileTile;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;
class FileStore;
class RemoteFolderSync;
class QPushButton;
struct FileEntry;
class RemoteConnectionStore;

// 文件区(侧边栏的「文件」标签)：要发给设备的文件(固件、配置……)存在这里，
// 命令行的「发送文件」、流程的「传输文件」步骤都从这里选。
//
//   [＋ 添加文件] [＋ 文件夹]
//   [搜索名字、标签、文件夹……]
//   ▾ 主控 Flash  2                     ⋯   ← 文件夹，点一下折叠 / 展开；⋯ 里添加文件、改名、删除
//   固件  [YMODEM]                [发送] ⚙ ✕
//   app.bin · 48.0 KB · CRC32 1A2B3C4D
//   [0x1234]                                ← 标签
//
// 拖动：按住文件那一行拖到文件夹标题(或者那个文件夹里的任意一行)上，就挪进那个文件夹；
// 从访达 / 资源管理器拖文件进来，放在哪个文件夹就添加到哪个文件夹。
//
// 文件夹也能拖：拖到别的文件夹标题上沿 / 下沿是排在它前面 / 后面，拖到中间是放进它里面(变成子文件夹)。
//
// 文件夹是软件里的分类(不会在电脑上建文件夹)，可以一层套一层(子文件夹缩进)，没放进文件夹的在「未分类」；
// 一个文件夹都没有时不显示分组。
// 搜索时只显示对得上的文件，所有文件夹都展开。
//
// 只记路径：文件重新编译、覆盖之后，这里的大小、时间、CRC 跟着变(切到这个标签时重新读)，
// 发送时也是读最新的。跟 CommandPanel 一样只管显示和编辑，真正发送由主窗口接 sendRequested 去做
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    explicit FilePanel(FileStore *store, QWidget *parent = nullptr);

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
    // 子文件夹展开时再读它自己那一层。在后台读，进度写在文件夹标题上。
    // manual：用户点了「刷新」——不管刚读过没有都读，出错弹窗；否则 30 秒内读过就不再读，出错只写在标题上。
    // 不是在线文件夹、正在读、刚读过返回空
    RemoteFolderSync *refreshRemoteFolder(const QString &folder, bool manual = false);
    // 在线文件保存到本机 / 释放本机副本 / 云端已删除的传回云端(文件管理器控件也用)
    void saveToLocal(const QString &id) { updateFromRemote(id); }
    void releaseLocal(const QString &id) { releaseLocalCopy(id); }
    void uploadToCloud(const QString &id) { uploadBack(id); }

signals:
    void sendRequested(const QString &fileId);
    // 双击了一个文件(不在多选状态)：主窗口判断是视频就放到工作台的视频播放器里
    void fileActivated(const QString &fileId);

protected:
    void showEvent(QShowEvent *event) override;  // 切到这个标签时重新读文件信息
    // 右键：添加文件 / 文件夹、新建文件夹、多选。在文件夹标题、文件上右键时对着那个文件夹
    void contextMenuEvent(QContextMenuEvent *event) override;
    // 事件过滤器：文件那一行、文件夹标题的鼠标和拖放事件先到这里，不用给每种行写一个子类
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void rebuild();
    void refreshOpenRemoteFolders();
    QString fileInfoText(const FileEntry &entry, bool *missing);
    QWidget *createRow(int index);
    QWidget *createFolderHeader(const QString &folder, int count);
    // id 为空表示新建；folder 是新建时默认放进的文件夹
    void edit(const QString &id, const QString &newPath = QString(), const QString &folder = QString());
    void newFolder(const QString &parent = QString());  // parent 为空：建在最外面
    void renameFolder(const QString &folder);
    void removeFolder(const QString &folder);
    // 让 widget 能接住拖过来的东西，放下就进 folder(空的是未分类)。
    // externalOnly：只接从电脑上拖进来的文件(空白处、还没有文件时的提示)，文件区里的文件拖到这不挪
    void makeDropTarget(QWidget *widget, const QString &folder, bool externalOnly = false);
    bool canDrop(const QWidget *target, const QMimeData *mime) const;
    void drop(const QMimeData *mime, const QString &folder);
    void setDropHighlight(QWidget *widget, bool on);
    void remove(const QString &id);
    // 保存到本机：从在线位置下载到本机缓存(已有就覆盖)。done 不为空时不弹窗，结果(错误信息，成功为空)交给它
    void updateFromRemote(const QString &id, std::function<void(const QString &)> done = {});
    // 在线文件夹整个保存到本机：先把整棵树读一遍，再一个个下载；正在保存时再调一次是停下
    void saveFolderLocally(const QString &folder);
    void saveNextInFolder(const QString &folder);
    void releaseFolderLocally(const QString &folder);
    void uploadBack(const QString &id);
    void disconnectRemoteFolder(const QString &folder);
    void afterDrag(std::function<void()> action);
    QToolButton *createSaveButton(const FileEntry &entry, bool missing, QWidget *parent);
    FileTile *createTile(int index);
    void showFileMenu(const QString &id, const QPoint &globalPos);
    void setGridView(bool on);  // 云端已删除、本机改过的传回云端
    struct FolderSaveState
    {
        int online = 0;  // 文件夹(连同子文件夹)里的在线文件
        int saved = 0;   // 其中本机副本在的
        QStringList unsaved;
    };
    FolderSaveState folderSaveState(const QString &folder) const;
    void releaseLocalCopy(const QString &id);
    QString savingText(const QString &id) const;  // 正在保存的那一行的信息文字(带百分比)  // 释放本机副本：删掉缓存里的文件，还是在线文件
    // 换了电脑路径对不上：选一个文件夹，按文件名把找不到的文件一次对上(见 FileStore::findMissingIn)
    void findInFolder();
    // 多选：点「选择」进入，每行前面出一个勾，点一行就选上 / 取消；⌘ / Ctrl + 点一行也直接进来。
    // 选好了可以一起挪到文件夹、一起删；全选了删就是「全部删除」(文件夹也清掉)
    void setSelecting(bool on);
    void toggleSelected(const QString &id);
    void refreshSelection();  // 选中的行换颜色、勾对上，底下那排按钮的字跟着变
    void moveSelected();
    void deleteSelected();

    FileStore *m_store;
    RemoteConnectionStore *m_remote;
    QSet<QString> m_updating;
    static constexpr int kRowsPerFolder = 100;
    static constexpr int kRowsTotal = 200;
    bool m_dirty = false;  // 不在这个标签时文件区变了：切过来时重建
    QSet<QString> m_showAll;  // 点过「显示其余…」的文件夹(这次运行里一直全部显示)
    QSet<QString> m_syncingFolders;  // 正在读取的在线文件夹
    struct SpeedSample
    {
        QElapsedTimer timer;
        qint64 bytes = 0;       // 上次刷新时下了多少
        qint64 lastUpdate = 0;  // 上次刷新的时间(毫秒，从开始下载算)
        qint64 received = -1;   // 最新收到的进度(还没收到为 -1)
        qint64 total = -1;
    };
    QHash<QString, SpeedSample> m_speed;  // 正在保存到本机的文件：算速度用
    struct FolderSaveJob
    {
        QStringList queue;  // 还没下的文件编号
        int total = 0;
        int failed = 0;
        bool cancelled = false;
        QStringList errors;
    };
    QHash<QString, FolderSaveJob> m_folderSaving;
    bool m_gridView = false;          // 方格视图(记在 QSettings 的 files/view)
    QToolButton *m_viewButton = nullptr;
    bool m_dragging = false;                       // 正在 QDrag::exec 里(拖着文件区里的一行)
    QList<std::function<void()>> m_afterDrag;      // 拖完要做的(挪文件、挪文件夹)  // 正在整个保存到本机的在线文件夹  // 正在保存到本机的文件 → 已下载、总大小
    QHash<QString, qint64> m_lastRefresh;  // 在线文件夹 → 上次读完的时间(毫秒)，展开、切过来时 30 秒内不重读
    QHash<QString, QString> m_syncNotes;   // 文件夹 → 标题后面写的进度 / 结果
    QHash<QString, QString> m_syncErrors;  // 读取失败的在线文件夹 → 原因(标题悬停显示)
    QHash<QString, QPointer<QPushButton>> m_folderHeaders;  // 进度变了只改标题文字，不重建整个列表
    void setSyncNote(const QString &folder, const QString &note, const QString &error = QString());
    // CRC 缓存(见 fileInfoText)：路径 → 算的时候的大小、修改时间、结果
    struct CrcCache
    {
        qint64 size;
        QDateTime modified;
        quint32 crc;
    };
    QHash<QString, CrcCache> m_crc;
    QSet<QString> m_crcPending;
    static constexpr qint64 kSyncCrcBytes = 4 * 1024 * 1024;  // 不超过这么大的当场算  // 正在从在线位置更新的文件
    QVBoxLayout *m_rows;
    QScrollArea *m_scroll;
    QLabel *m_hint;
    QLineEdit *m_search;
    QLabel *m_noMatch;               // 搜不到时的提示
    QWidget *m_missingRow = nullptr;  // 有文件找不到时：「有 N 个文件在这台电脑上找不到 [在文件夹里找…]」
    QLabel *m_missingText = nullptr;
    QWidget *m_normalBar = nullptr;   // 平时：＋ 添加文件、＋ 文件夹、选择
    QWidget *m_selectBar = nullptr;   // 多选时：全选、移到…、删除、完成
    QPushButton *m_selectAll = nullptr;
    QPushButton *m_moveSelected = nullptr;
    QPushButton *m_deleteSelected = nullptr;
    bool m_selecting = false;
    QSet<QString> m_selected;         // 选中的文件编号
    QSet<QString> m_collapsed;       // 折叠起来的文件夹(记在 QSettings 里，下次打开还是折叠的)
    // 拖动：按下时在哪一行、按在哪。QPointer：那一行被删掉后自动变成空指针，不会指向已经释放的内存
    QPointer<QWidget> m_pressedRow;
    QPoint m_pressPos;
};
