#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QHash>
#include <QStringList>

#include "comm/filetransfer.h"

// 文件区里的一个文件：起个名字，记住它在电脑上的位置。
// 怎么传(XMODEM、YMODEM、STM32 ISP……、等接收方多久)不归文件管：跟要烧的设备、发文件之前做了什么有关，
// 流程的「传输文件」步骤里设，手动发时弹窗口选(记住上次的)。
//
// 只记路径，不把文件内容存进来：每次发送前重新从磁盘读。
// 改完固件重新编译、覆盖了同名文件，下次发的就是新的，不用重新添加
struct FileEntry
{
    enum class SyncState { Idle, Pending, Uploading, Failed };
    QString id;    // 唯一编号，流程的「传输文件」步骤认它
    QString name;  // 列表里显示的名字，比如"固件"
    // 标签，可以有好几个，比如 {"0x1234", "Flash"}。流程按标签找文件，名字就能随便起。
    // 固件按 CRC 打标签，流程变量写 CRC，改一下变量就换了要传的固件
    QStringList tags;
    // 所在的文件夹(软件里的分类，不是电脑上的文件夹)：只用来在「文件」标签和下拉框里分组，
    // 流程找文件不看它。空的算「未分类」
    QString folder;
    QString path;  // 电脑上的完整路径
    // 从在线位置添加的文件(#10)：来源 "<连接编号>:<在线路径>"，path 是缓存到本机的位置。可以「保存到本机」下载、释放
    QString remote;
    // 下载到本机时本机副本的修改时间(毫秒)：之后本机副本的修改时间变了就是被改过。0 = 不知道(老版本下载的)
    qint64 savedAt = 0;
    // 云端已经删了、但本机副本下载后被修改过：留着等用户决定(上传回云端或移除)，别的都跟云端走
    bool remoteGone = false;
    SyncState syncState = SyncState::Idle;  // 当前会话的上传状态
    bool favorite = false;  // 收藏：文件区和视频控件的列表里带星标，视频控件里排在前面
    // 老版本在文件上设的传输方式(界面上不再显示，原样存回去)：老流程里没设传输方式的「传输文件」步骤用它，
    // 编辑这种步骤时先填上它；手动发第一次也先填上它。新加的文件没有
    TransferOptions legacyOptions;
    bool hasLegacyOptions = false;

    QString fileName() const;
    void markSaved();                  // 刚下载完：记下本机副本的修改时间
    bool localCopyModified() const;    // 本机副本在，且下载后被改过  // 路径里的文件名部分，YMODEM 发给接收方
    // 读出文件内容。文件不在了、读不了返回 false，error 里写原因
    bool read(QByteArray *data, QString *error) const;

    // CRC32(跟 zip、以太网同一种)，列表里显示，方便确认是不是同一个文件
    static quint32 crc32(QByteArrayView data);
    // 边读边算文件的 CRC32(不把整个文件读进内存，大文件也行)。读不了返回 false
    static bool crc32OfFile(const QString &path, quint32 *crc, QString *error = nullptr);
};

// 文件区：所有文件，按列表顺序。存进工作台布局文件的 "files"(跟指令一样)。
// 文件放在电脑上哪儿是每台电脑自己的事：文件区属于这台电脑，所有方案共用；导出 / 导入方案不带它
class FileStore : public QObject
{
    Q_OBJECT

public:
    // 按什么找文件：都找(先名字后标签)、只按名字、只按标签
    enum class Match { Any, Name, Tag };
    // 跟配置里的写法互换："name"、"tag"，Any 是空字符串(不写)。认不出来的返回 false
    static QString matchKey(Match match);
    static bool matchFromKey(const QString &key, Match *match);

    explicit FileStore(QObject *parent = nullptr);

    int count() const { return int(m_files.size()); }
    const FileEntry &at(int index) const { return m_files.at(index); }
    int indexOf(const QString &id) const;  // 找不到返回 -1
    // 流程的「传输文件」步骤按 key 找文件：先按编号，再按名字，最后按标签；
    // match 是 Name / Tag 时只按名字 / 只按标签找(编号总是认)。
    // 找不到、或者有好几个文件同名 / 带同一个标签(不知道传哪个)，返回 -1，error 里写原因
    int find(const QString &key, Match match = Match::Any, QString *error = nullptr) const;
    // 限定范围的查找(#13)：只在 folder(scoped 为 true 时；空 = 未分类)里找，subfolders 连同子文件夹。
    // key 带 * 或 ? 时按通配符匹配名称或电脑上的文件名(标签也认)，空的等于 *。
    // 匹配到好几个时：newest 为 true 取电脑上修改时间最新的那个(没有本机副本的算最旧)，否则报错
    struct Scope
    {
        bool scoped = false;
        QString folder;
        bool subfolders = false;
        bool newest = false;
        bool caseSensitive = true;
    };
    int find(const QString &key, Match match, const Scope &scope, QString *error = nullptr) const;
    bool inScope(const FileEntry &file, const Scope &scope) const;
    static bool isWildcard(const QString &key);
    // 所有文件用到的标签，去掉重复，按第一次出现的顺序
    QStringList allTags() const;
    // 哪个文件带着这个标签(不看编号是 exceptId 的那个，编辑文件时排除它自己)。没有返回 -1。
    // 打标签时用：同一个标签只能打在一个文件上，不然流程不知道传哪个
    int tagOwner(const QString &tag, const QString &exceptId = QString()) const;
    // 文件夹(软件里的分类，不会在电脑上建文件夹)可以一层套一层，用路径表示：「主控/Flash」是「主控」里的「Flash」。
    // 所以文件夹名字里不能有 "/"。
    //
    // 所有文件夹(包括空的)，按树的顺序：每个文件夹后面紧跟着它的子文件夹，同一层按用户排的顺序；
    // 有没分类的文件时最后是一个空字符串(界面上显示「未分类」)
    QStringList folders() const;
    static QString folderName(const QString &path);    // 主控/Flash → Flash
    static QString folderParent(const QString &path);  // 主控/Flash → 主控；最上层的返回空
    static int folderDepth(const QString &path);       // 主控 → 0，主控/Flash → 1

    // 新建：在 parent 里(空的是最上层)建一个叫 name 的文件夹，返回它的路径。
    // 名字是空的、带 "/"、那一层已经有了，返回空字符串
    QString addFolder(const QString &name, const QString &parent = QString());
    // 改名(位置不变)：里面的子文件夹、文件跟着改；新名字那一层已经有了返回 false
    bool renameFolder(const QString &path, const QString &newName);
    // 删除文件夹：里面的东西往上挪一层(子文件夹、文件都放进上一层；最上层的文件放进未分类)，不删文件
    void removeFolder(const QString &path);
    // 挪文件夹(连同里面的东西)：放进 newParent，排在 anchor 前面(after 为 true 是后面)；anchor 为空就排最后。
    // 挪进自己里面、那一层已经有同名的，返回 false
    bool moveFolder(const QString &path, const QString &newParent, const QString &anchor = QString(), bool after = false);
    // 在线文件夹(#10)：文件区的文件夹关联在线位置里的一个文件夹(RemoteRef 的文字)，
    // 「与在线文件夹同步」从那里补上新增的文件。改名、挪动跟着走；删除文件夹时关联一起去掉。没关联返回空
    QString folderRemote(const QString &folder) const { return m_folderRemote.value(folder); }
    // 在线文件夹(自己或上面某一层关联着在线位置)。在线文件只放在在线文件夹里，本机区只放本机文件
    bool isOnlineFolder(const QString &folder) const;
    void setFolderRemote(const QString &folder, const QString &remote);
    // 在线文件夹里某个文件夹对应的在线位置(RemoteRef 的文字)：自己关联的，或者上面某一层关联的接上中间的文件夹名。
    // 不是在线文件夹返回空
    QString onlineFolderRef(const QString &folder) const;
    // 文件夹在真实位置(关联的本机目录、在线位置)改了名之后，文件区跟着改：文件夹改名，里面子文件夹记的目录 / 在线位置、
    // 文件的本机路径 / 在线来源一起换成新名字(关联目录的子文件夹也能改)。新名字那一层已经有了返回 false
    bool renameFolderWithSource(const QString &path, const QString &newName);
    // 关联本机目录(#14)：文件区的文件夹镜像电脑上的一个真实目录(只记本机路径，不随方案导出)。
    // 子目录扫描时建成子文件夹并各自记下目录；改名、挪动跟着走。没关联返回空
    QString folderLocalPath(const QString &folder) const { return m_folderLocal.value(folder); }
    // 自己或上面某一层关联着本机目录
    bool isLinkedFolder(const QString &folder) const;
    // 关联本机目录的最上层文件夹(就是用户「关联」的那个)；不是关联目录返回空
    QString linkedRoot(const QString &folder) const;
    void setFolderLocalPath(const QString &folder, const QString &dir);
    // 关联文件夹或在线文件夹(连同子文件夹)：里面是真实文件。文件区有三种东西不混放：
    // 关联的本机文件、在线文件、导入的零散文件(其余文件夹)
    bool isSourceFolder(const QString &folder) const { return isLinkedFolder(folder) || isOnlineFolder(folder); }
    // 关联进来 / 连接进来的那一层(重命名只改文件区里的名字，删除是断开)
    bool isSourceRoot(const QString &folder) const;
    // 文件能不能挪到 folder：只有导入的零散文件能挪，且只能挪进普通文件夹
    bool canMoveTo(const FileEntry &file, const QString &folder) const;
    // 按真实目录同步关联文件夹(连同子目录)：新文件加进来，磁盘上没了的移除，新子目录建子文件夹，
    // 已有条目的标签、收藏、显示名保留。跳过隐藏和临时文件(.DS_Store、Thumbs.db、*.part、*.tmp)
    struct LocalSyncResult
    {
        int added = 0;
        int removed = 0;
        int renamed = 0;  // 磁盘上改了名(或挪到别的子目录)的：留着原来的记录，路径跟着改
        QString error;  // 目录不在了等
    };
    LocalSyncResult syncLinkedFolder(const QString &folder);
    // 断开关联：文件夹(连同子文件夹)和里面的条目从文件区移除，电脑上的文件不动
    void unlinkFolder(const QString &folder);
    static bool isIgnoredLocalFile(const QString &fileName);

    // 收藏 / 取消收藏(找不到这个编号不动)。只发 favoriteChanged，不发 changed：
    // 文件多时(在线文件夹几千个)整个文件区列表重建会卡一下，收藏只要改那一个星标
    void setFavorite(const QString &fileId, bool favorite);
    // 把文件挪到另一个文件夹(空字符串是未分类)
    void moveToFolder(const QString &fileId, const QString &folder);

    // 按名字排序用的比较(自然顺序)：数字按大小比(「第2段」在「第10段」前面)，其余不分大小写按本地习惯。
    // 不依赖 QCollator 的数字模式(有的系统上没有 ICU，那个模式不起作用)
    static int naturalCompare(const QString &a, const QString &b);

    // 搜索：名字、标签、文件夹、电脑上的文件名里有没有 text(不分大小写)。text 是空的算匹配
    static bool matches(const FileEntry &file, const QString &text);

    // 用户输入的「0x1234, Flash」拆成标签：中英文逗号、空格都能分隔，去掉空的和重复的
    static QStringList parseTags(const QString &text);

    // 在文件夹里找回：文件区里路径在这台电脑上不存在的文件，到 folder(连同子文件夹)里按文件名找。
    // 文件名不分大小写；同名的有好几个时，挑路径最后几层文件夹名跟原来一样多的那个，还分不出来就不选(免得烧错)。
    // 隐藏的文件夹不进去；翻过的文件超过 maxFiles 个就停下(选了整个硬盘也不会一直翻)
    struct Relink
    {
        QList<QPair<int, QString>> found;  // 文件区里第几个 → 找到的新路径
        QList<int> ambiguous;              // 有好几个同名的、分不出该用哪个
        QList<int> notFound;
        bool stopped = false;              // 翻到上限停下了，可能还有没翻到的
    };
    Relink findMissingIn(const QString &folder, int maxFiles = 200000) const;
    int missingCount() const;  // 路径在这台电脑上不存在的文件有几个(在线文件不算：可以重新下载)

    // 关联目录里的文件(按本机路径)、在线文件(按在线来源)上次同步时的大小、修改时间(毫秒)，不存盘：
    // 改了名的文件靠它认出来——大小、修改时间都跟上次记下的一样且只有一个，留着原来的记录(编号、标签、收藏)，
    // 不当成删一个加一个。记不下来(软件刚打开、在线位置不给修改时间)就不认，免得把标签挪到别的文件上
    struct FileStat
    {
        qint64 size = -1;
        qint64 modified = 0;
        qint64 born = 0;  // 创建时间(本机文件，系统给得出时)：改名不变，删了重建会变
        bool sameAs(const FileStat &other) const
        {
            return size >= 0 && modified > 0 && size == other.size && modified == other.modified
                   && (born == 0 || other.born == 0 || born == other.born);
        }
    };
    bool rememberStat(const QString &key, const FileStat &stat)
    {
        const auto old = statOf(key);
        if (old.size == stat.size && old.modified == stat.modified && old.born == stat.born)
            return false;
        m_stats.insert(key, stat);
        return true;
    }
    FileStat statOf(const QString &key) const { return m_stats.value(key); }
    // 登记了这个电脑上路径的文件(按绝对路径比)，没有返回 -1
    int indexOfLocalPath(const QString &path) const;
    QString add(FileEntry file);  // 没有编号就分配一个，返回编号
    // 一次添加好几个(添加在线文件夹时可能几千个)，只发一次 changed
    void addMany(QList<FileEntry> files);
    void update(int index, const FileEntry &file);
    // 在线文件缓存根目录迁移：把位于 oldCacheRoot 下的在线条目路径批量切到 newCacheRoot，返回更新条数
    int rebaseRemoteCachePaths(const QString &oldCacheRoot, const QString &newCacheRoot);
    void setTags(int index, const QStringList &tags);
    void setSyncState(const QString &fileId, FileEntry::SyncState state);
    void notifyListingChanged();  // 批量修改期间屏蔽信号，全部完成后通知一次
    void remove(int index);
    // 一次移除好几个(多选删除)，只发一次 changed
    void removeFiles(const QStringList &ids);
    // 全部删除：文件和文件夹都清掉(电脑上的文件不动)
    void clear();

    QJsonArray toJson() const;
    void loadJson(const QJsonArray &array);
    // 几份文件区(toJson 的格式)合成一份：老布局里每个方案各有一份，现在合成这台电脑共用的一份。
    // 同一个编号、或者名字和路径都一样的算同一个文件，只留前面那份；
    // 标签已经打在前面某个文件上的，后面的文件去掉这个标签(同一个标签只能有一个文件，不然流程不知道传哪个)
    static QJsonArray mergeJson(const QList<QJsonArray> &arrays);

    // 正在下载(保存到本机)的进度：只在内存里，不存进布局。文件区写，文件区和文件管理器控件都显示
    struct Progress
    {
        qint64 received = 0;
        qint64 total = -1;   // 不知道总大小是 -1
        double speed = 0;    // 字节 / 秒(平滑过的)，0 是还没算出来
    };
    void setProgress(const QString &fileId, const Progress &progress);
    void clearProgress(const QString &fileId);
    bool hasProgress(const QString &fileId) const { return m_progress.contains(fileId); }
    Progress progress(const QString &fileId) const { return m_progress.value(fileId); }
    // 显示用的文字：「4% · 15.0 MB / 352.8 MB · 2.3 MB/s」；还没收到数据是「正在连接…」
    QString progressText(const QString &fileId) const;

signals:
    void changed();
    void listingChanged();
    void tagsChanged(const QString &fileId, const QStringList &tags);
    void syncStateChanged(const QString &fileId, FileEntry::SyncState state);
    void favoriteChanged(const QString &fileId, bool favorite);
    void progressChanged(const QString &fileId);

private:
    QList<FileEntry> m_files;
    QHash<QString, Progress> m_progress;
    // 所有文件夹(空的也留着，直到删除文件夹)，同一层里的先后就是显示的顺序。
    // 文件放进一个新名字的文件夹时也记进来(连同上面几层)，不然把最后一个文件拖走，文件夹就跟着没了
    QStringList m_folders;
    QHash<QString, QString> m_folderRemote;  // 文件夹 → 关联的在线文件夹
    QHash<QString, QString> m_folderLocal;   // 文件夹 → 关联的本机目录(#14)
    QHash<QString, FileStat> m_stats;  // 见 rememberStat
    void rememberFolder(const QString &folder);
    void rebaseFolderRemote(const QString &from, const QString &to);
    bool renameFolderOnly(const QString &path, const QString &target);
};
