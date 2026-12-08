#include "ui/filepanel.h"
#include "ui/elidedlabel.h"
#include "ui/revealhover.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QContextMenuEvent>
#include <QDialog>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QUrl>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionButton>
#include <QToolButton>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

#include "comm/remotefs.h"
#include "data/filestore.h"
#include "data/remotefoldersync.h"
#include "data/remoteconnections.h"
#include "ui/localmediaserver.h"
#include "ui/remotebrowserdialog.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/helptext.h"
#include "ui/filegrid.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif

namespace {

// 拖动文件区里的文件时，拖的数据里放文件编号，用这个类型(只有本程序认)
constexpr int kDownloadStallMs = 30000;  // 保存到本机时多久没收到数据算断了
constexpr char kFileMime[] = "application/x-velix-file-id";
// 拖动文件夹：放文件夹路径
constexpr char kFolderMime[] = "application/x-velix-folder";

// 文件夹拖到另一个文件夹标题上，按落点分三种：上沿排在前面、下沿排在后面、中间放进里面
enum class FolderDrop { Before, After, Into };

FolderDrop folderDropZone(const QWidget *bar, qreal y)
{
    const qreal h = bar->height();
    return y < h * 0.3 ? FolderDrop::Before : y > h * 0.7 ? FolderDrop::After : FolderDrop::Into;
}

// 文件夹标题：名字放不下时中间变「…」(两头的 ▾ 和文件数留着)。
// 普通 QPushButton 按整段文字的宽度要地方，在线文件夹名字很长时把整个列表撑得比侧边栏还宽
class FolderHeaderButton : public QPushButton
{
public:
    void setFullText(const QString &text)
    {
        m_full = text;
        updateText();
        updateGeometry();
    }
    QString fullText() const { return m_full; }

    // 宽度不按文字要(多窄都行，放不下就截)；QPushButton::minimumSizeHint 会调 sizeHint，两个都从 QPushButton::sizeHint 取高度
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(QStringLiteral("▾ …")) + 24, QPushButton::sizeHint().height()}; }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QPushButton::resizeEvent(event);
        updateText();
    }
    void changeEvent(QEvent *event) override
    {
        QPushButton::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            updateText();
    }

private:
    void updateText()
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        const int available = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this).width() - 4;
        const QString shown = fontMetrics().elidedText(m_full, Qt::ElideMiddle, qMax(available, 0));
        if (shown != text())
            QPushButton::setText(shown);
    }
    QString m_full;
};

} // namespace

// 收藏的星：收藏了是实心的(警告色)，没收藏是灰色空心的。按按钮的 favorite 属性画，换主题时重画
static void applyFavoriteIcon(QToolButton *button)
{
    const bool favorite = button->property("favorite").toBool();
    button->setIcon(Theme::icon(favorite ? QStringLiteral("star-filled") : QStringLiteral("star"),
                                favorite ? QStringLiteral("warning") : QStringLiteral("mutedText"), 13,
                                QStringLiteral("warning")));
}

FilePanel::FilePanel(FileStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_remote(new RemoteConnectionStore(QString(), this))
    , m_rows(new QVBoxLayout)
    , m_scroll(new QScrollArea(this))
    , m_hint(new QLabel(this))
    , m_search(new QLineEdit(this))
    , m_noMatch(new QLabel(this))
{
    // 视频播放器在线播放没下载的在线文件：媒体服务向这里要访问在线位置的对象
    LocalMediaServer::instance()->setRemoteOpener([guard = QPointer<FilePanel>(this)](const QString &id, QObject *parent) -> RemoteFs * {
        if (!guard)
            return nullptr;
        const auto connection = guard->m_remote->find(id);
        if (!connection)
            return nullptr;
        RemoteFs *fs = RemoteFs::create(*connection, guard->m_remote->password(id), parent);
        if (fs)
            QObject::connect(fs, &RemoteFs::credentialsChanged, guard, [guard, id](const QString &secret) {
                guard->m_remote->updatePassword(id, secret);
            });
        return fs;
    });
    m_search->setPlaceholderText(tr("搜索名字、标签、文件夹"));
    m_search->setClearButtonEnabled(true);  // 右边带个 ×，一点就清空
    connect(m_search, &QLineEdit::textChanged, this, &FilePanel::rebuild);
    m_noMatch->setProperty("role", "commandContent");
    m_noMatch->setAlignment(Qt::AlignCenter);

    // QSettings 存的是字符串列表，转成 QSet 方便查
    const QStringList collapsed = QSettings().value("files/collapsedFolders").toStringList();
    m_collapsed = QSet<QString>(collapsed.cbegin(), collapsed.cend());

    // 顶部一排：搜索框 + ＋(添加电脑上的文件或整个文件夹) + ☁(在线位置)。
    // 新建文件区文件夹、多选放在右键菜单里
    auto makeToolButton = [this](const QString &icon, const QString &tip) {
        auto *button = new QToolButton(this);
        button->setToolTip(tip);
        // 跟搜索框一样高(搜索框变高矮时在 eventFilter 里跟着改)。不用 Expanding：列表空着时整排会被拉得很高
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setFixedHeight(m_search->sizeHint().height());
        Theme::setButtonIcon(button, icon, QStringLiteral("iconText"), 14, QStringLiteral("accent"));
        return button;
    };
    auto *addButton = makeToolButton(QStringLiteral("plus"), tr("添加电脑上的文件或文件夹(固件、配置文件……添加后终端和流程均可选用)"));
    addButton->setObjectName(QStringLiteral("addFiles"));
#ifdef Q_OS_MACOS
    // macOS 的「打开」面板文件、文件夹都能选：一点就弹，不用先选菜单
    connect(addButton, &QToolButton::clicked, this, [this] { addFilesOrFolders(); });
#else
    // Windows、Linux 的系统对话框只能选文件或只能选文件夹，分两项
    addButton->setPopupMode(QToolButton::InstantPopup);
    auto *addMenu = new QMenu(addButton);
    connect(addMenu->addAction(tr("添加文件…")), &QAction::triggered, this, [this] { addFile(); });
    connect(addMenu->addAction(tr("添加文件夹…")), &QAction::triggered, this, [this] { addLocalFolder(); });
    addButton->setMenu(addMenu);
#endif
    auto *remoteButton = makeToolButton(QStringLiteral("cloud"), tr("在线位置：连接 WebDAV 等在线位置，将其中的文件添加到文件区"));
    remoteButton->setObjectName(QStringLiteral("remoteLocations"));
    connect(remoteButton, &QToolButton::clicked, this, [this] { openRemote(); });
    m_viewButton = makeToolButton(QStringLiteral("view-grid"), tr("切换为方格视图"));
    m_viewButton->setObjectName(QStringLiteral("fileViewToggle"));
    connect(m_viewButton, &QToolButton::clicked, this, [this] { setGridView(!m_gridView); });
    if (QSettings().value("files/view").toString() == QLatin1String("grid")) {
        m_gridView = true;
        Theme::setButtonIcon(m_viewButton, QStringLiteral("view-list"), QStringLiteral("iconText"), 14, QStringLiteral("accent"));
        m_viewButton->setToolTip(tr("切换为列表视图"));
    }
    m_search->installEventFilter(this);
    m_normalBar = new QWidget(this);
    auto *buttons = new QHBoxLayout(m_normalBar);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(6);
    buttons->addWidget(m_viewButton);
    buttons->addWidget(addButton);
    buttons->addWidget(remoteButton);
    auto *topRow = new QHBoxLayout;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(6);
    topRow->addWidget(m_search, 1);
    topRow->addWidget(m_normalBar);

    // 多选时换成这一排
    m_selectBar = new QWidget(this);
    m_selectAll = new QPushButton(m_selectBar);
    m_selectAll->setObjectName(QStringLiteral("selectAllFiles"));
    connect(m_selectAll, &QPushButton::clicked, this, [this] {
        const bool all = m_selected.size() == m_store->count();
        m_selected.clear();
        if (!all) {
            for (int i = 0; i < m_store->count(); ++i)
                m_selected.insert(m_store->at(i).id);
        }
        refreshSelection();
    });
    m_moveSelected = new QPushButton(tr("移动到…"), m_selectBar);
    m_moveSelected->setToolTip(tr("将选中的文件移动到文件夹"));
    connect(m_moveSelected, &QPushButton::clicked, this, &FilePanel::moveSelected);
    m_deleteSelected = new QPushButton(m_selectBar);
    m_deleteSelected->setObjectName(QStringLiteral("deleteSelectedFiles"));
    m_deleteSelected->setProperty("role", "dangerButton");
    m_deleteSelected->setToolTip(tr("从文件区移除选中的文件(电脑上的文件不会删)"));
    connect(m_deleteSelected, &QPushButton::clicked, this, &FilePanel::deleteSelected);
    auto *done = new QPushButton(tr("完成"), m_selectBar);
    done->setProperty("role", "primary");
    connect(done, &QPushButton::clicked, this, [this] { setSelecting(false); });
    auto *selectLayout = new QHBoxLayout(m_selectBar);
    selectLayout->setContentsMargins(0, 0, 0, 0);
    selectLayout->addWidget(m_selectAll);
    selectLayout->addWidget(m_moveSelected);
    selectLayout->addWidget(m_deleteSelected, 1);
    selectLayout->addWidget(done);
    m_selectBar->hide();

    m_hint->setProperty("role", "hint");
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setText(tr("尚无文件\n\n单击右上角 ＋ 添加要发送给设备的文件(例如固件)或整个文件夹，也可直接将文件、文件夹拖入此处；右键可新建文件夹、多选。"
                       "传输方式在发送时或流程的「传输文件」步骤中设置。\n\n"
                       "此处仅记录文件位置，重新编译覆盖后发送的即为新文件。文件区属于本机，所有方案共用，导出方案时不包含文件区"));

    // 换了电脑、文件挪了地方：一行提示 + 「在文件夹里找…」
    m_missingRow = new QWidget(this);
    m_missingText = new QLabel(m_missingRow);
    m_missingText->setProperty("role", "hintError");
    // 不折行：折行的标签放在横排里，高度按窄的宽度算，整行会比实际要的高 / 矮，压到下面的搜索框
    m_missingText->setWordWrap(false);
    m_missingText->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // 面板窄时让给按钮，字截掉
    auto *findButton = new QPushButton(tr("在文件夹中查找…"), m_missingRow);
    findButton->setObjectName(QStringLiteral("findMissingFiles"));
    findButton->setToolTip(tr("选择一个文件夹(例如存放固件的文件夹)，按文件名一次性重新关联所有缺失的文件，包括子文件夹"));
    connect(findButton, &QPushButton::clicked, this, &FilePanel::findInFolder);
    auto *missingLayout = new QHBoxLayout(m_missingRow);
    missingLayout->setContentsMargins(0, 0, 0, 0);
    missingLayout->addWidget(m_missingText, 1);
    missingLayout->addWidget(findButton);

    auto *list = new QWidget;
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(2);
    m_rows->addStretch();
    list->setLayout(m_rows);
    m_scroll->setWidget(list);
    // 从电脑上拖文件进来：拖到列表空白处、或者还没有文件时的提示上，都加到「未分类」
    makeDropTarget(list, QString(), true);
    makeDropTarget(m_hint, QString(), true);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addLayout(topRow);
    layout->addWidget(m_selectBar);
    layout->addWidget(m_missingRow);
    layout->addWidget(m_noMatch);
    layout->addWidget(m_hint, 1);
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, &FilePanel::rebuild);
    layout->addWidget(m_scroll, 1);
    layout->addStretch(0);  // 列表、提示都藏着(还没有文件且关了说明文字)时顶住，搜索那排不掉到中间

    // 文件区变了：看得见就马上重建；不在这个标签(比如后台读在线文件夹)就记下，切过来时再重建一次
    // 正在保存到本机的进度：只改那一行的信息文字，不重建
    connect(m_store, &FileStore::progressChanged, this, [this](const QString &id) {
        if (!m_store->hasProgress(id))
            return;
        for (QWidget *widget : m_scroll->widget()->findChildren<QWidget *>()) {
            if (widget->property("fileId").toString() != id || !widget->property("dropFolder").isValid())
                continue;
            if (auto *info = dynamic_cast<ElidedLabel *>(widget->findChild<QLabel *>(QStringLiteral("fileInfo"))))
                info->setFullText(savingText(id));
            if (auto *tile = qobject_cast<FileTile *>(widget))
                tile->setProgress(m_store->progress(id).total > 0
                                      ? double(m_store->progress(id).received) / double(m_store->progress(id).total)
                                      : -1,
                                  savingText(id));
        }
    });
    connect(m_store, &FileStore::changed, this, [this] {
        if (isVisible())
            rebuild();
        else
            m_dirty = true;
    });
    // 收藏只改那一行的星标，不重建整个列表
    connect(m_store, &FileStore::favoriteChanged, this, [this](const QString &id, bool favorite) {
        for (QToolButton *button : findChildren<QToolButton *>(QStringLiteral("fileFavorite"))) {
            if (button->property("fileId").toString() != id)
                continue;
            button->setProperty("favorite", favorite);
            applyFavoriteIcon(button);
            button->setToolTip(favorite ? tr("取消收藏") : tr("收藏"));
            if (m_selecting)
                button->setVisible(favorite);
        }
    });
    rebuild();
}

// 列表里文件那一行的说明：在的话写名字、大小、CRC32(修改时间放在鼠标提示里，侧边栏窄)；不在了写出来(红字)。
// CRC 按路径 + 大小 + 修改时间缓存：切到文件标签时不用每次把所有文件重读一遍。
// 大文件(视频、大固件)放到后台算，先显示「计算中…」，算完只改那一行的字
QString FilePanel::fileInfoText(const FileEntry &entry, bool *missing)
{
    const QFileInfo info(entry.path);
    if (!info.isFile() || !info.isReadable()) {
        *missing = true;
        return tr("文件不存在：%1").arg(entry.path);
    }
    *missing = false;
    const QString key = info.absoluteFilePath();
    const qint64 size = info.size();
    const QDateTime modified = info.lastModified();
    auto hex = [](quint32 crc) { return QStringLiteral("%1").arg(crc, 8, 16, QLatin1Char('0')).toUpper(); };
    QString crcText;
    const auto cached = m_crc.constFind(key);
    if (cached != m_crc.cend() && cached->size == size && cached->modified == modified) {
        crcText = hex(cached->crc);
    } else if (size <= kSyncCrcBytes) {
        quint32 crc = 0;
        if (FileEntry::crc32OfFile(key, &crc)) {
            m_crc.insert(key, {size, modified, crc});
            crcText = hex(crc);
        } else {
            *missing = true;
            return tr("文件不存在：%1").arg(entry.path);
        }
    } else {
        crcText = tr("计算中…");
        if (!m_crcPending.contains(key)) {
            m_crcPending.insert(key);
            auto *watcher = new QFutureWatcher<std::optional<quint32>>(this);
            connect(watcher, &QFutureWatcher<std::optional<quint32>>::finished, this, [this, watcher, key, size, modified] {
                watcher->deleteLater();
                m_crcPending.remove(key);
                if (const std::optional<quint32> crc = watcher->result())
                    m_crc.insert(key, {size, modified, *crc});
                // 只改显示这个文件的那几行，不整个重建(拖动中重建会删掉正被拖的行)
                const auto labels = findChildren<QLabel *>(QStringLiteral("fileInfo"));
                for (QLabel *found : labels) {
                    auto *label = dynamic_cast<ElidedLabel *>(found);
                    if (!label || QFileInfo(label->property("filePath").toString()).absoluteFilePath() != key)
                        continue;
                    FileEntry probe;
                    probe.path = label->property("filePath").toString();
                    bool gone = false;
                    label->setFullText(fileInfoText(probe, &gone));
                }
            });
            watcher->setFuture(QtConcurrent::run([key]() -> std::optional<quint32> {
                quint32 crc = 0;
                if (FileEntry::crc32OfFile(key, &crc))
                    return crc;
                return std::nullopt;
            }));
        }
    }
    // formattedDataSize：按 1024 换算成 KB、MB，跟系统里看到的一样
    return QStringLiteral("%1 · %2 · CRC32 %3").arg(info.fileName(), QLocale().formattedDataSize(size), crcText);
}

void FilePanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    refreshOpenRemoteFolders();
    if (m_dirty) {
        rebuild();
        return;
    }
    // 文件可能在外面改过了(重新编译了固件)：只重读每一行的大小、CRC，不重建整个列表(文件多时很慢)；
    // 有文件变成不存在 / 又找回来了才重建(那一行的红字、「发送」按钮要变)
    const auto labels = findChildren<QLabel *>(QStringLiteral("fileInfo"));
    for (QLabel *found : labels) {
        auto *label = dynamic_cast<ElidedLabel *>(found);
        if (!label || label->property("updating").toBool())
            continue;
        FileEntry probe;
        probe.path = label->property("filePath").toString();
        bool missing = false;
        const QString text = fileInfoText(probe, &missing);
        if (missing != label->property("missing").toBool()) {
            rebuild();
            return;
        }
        if (!missing && text != label->fullText())
            label->setFullText(text);
    }
}

// 切到文件区：展开着(看得见)的在线文件夹读一下最新的。30 秒内读过的不读，一次最多读几个
void FilePanel::refreshOpenRemoteFolders()
{
    constexpr int kMaxAtOnce = 6;
    int started = 0;
    for (const QString &folder : m_store->folders()) {
        if (folder.isEmpty() || m_store->folderRemote(folder).isEmpty() || m_collapsed.contains(folder))
            continue;
        bool hidden = false;  // 上面哪层折叠着就看不见
        for (QString parent = FileStore::folderParent(folder); !parent.isEmpty(); parent = FileStore::folderParent(parent))
            hidden = hidden || m_collapsed.contains(parent);
        if (hidden)
            continue;
        if (refreshRemoteFolder(folder) && ++started >= kMaxAtOnce)
            break;
    }
}

void FilePanel::rebuild()
{
    // 拖动期间(QDrag::exec 的内层事件循环里)不能重建：重建会删掉正被拖的那一行，exec 返回时就崩溃。
    // 记下来，拖完再重建
    if (m_dragging) {
        m_dirty = true;
        return;
    }
    m_dirty = false;
    while (m_rows->count() > 1) {  // 最后一个是弹簧
        QLayoutItem *item = m_rows->takeAt(0);
        if (QWidget *row = item->widget()) {
            row->hide();
            row->deleteLater();
        }
        delete item;
    }
    // 按文件夹分组，子文件夹缩进。一个文件夹都没有(全是未分类)时不显示组标题，跟以前一样。
    // 搜索时不分层：只列有对得上的文件的文件夹，标题写完整路径(主控 / Flash)
    const QString query = m_search->text();
    const bool searching = !query.trimmed().isEmpty();
    // 本机的和在线的分两区：本机文件夹(连同未分类)在上，在线文件夹在下，各带一个小标题。
    // 看最上层那个文件夹是不是在线的，整棵子树跟着它走，顺序不变
    QStringList folders;
    QStringList onlineFolders;
    for (const QString &f : m_store->folders()) {
        const QString root = f.section(QLatin1Char('/'), 0, 0);
        if (!root.isEmpty() && !m_store->folderRemote(root).isEmpty())
            onlineFolders.append(f);
        else
            folders.append(f);
    }
    const int localCount = int(folders.size());
    folders += onlineFolders;
    const bool grouped = !(folders.size() == 1 && folders.first().isEmpty());
    const bool sectioned = grouped && localCount > 0 && !onlineFolders.isEmpty();
    int position = 0;
    auto addSectionTitle = [&](const QString &text) {
        auto *title = new QLabel(text);
        title->setProperty("role", "sectionTitle");
        title->setObjectName(QStringLiteral("fileSectionTitle"));
        title->setContentsMargins(4, position == 0 ? 2 : 10, 0, 2);
        m_rows->insertWidget(position++, title);
    };
    // 上面哪一层折叠了，这个文件夹就藏起来
    auto hiddenByParent = [&](const QString &folder) {
        for (QString parent = FileStore::folderParent(folder); !parent.isEmpty(); parent = FileStore::folderParent(parent)) {
            if (m_collapsed.contains(parent))
                return true;
        }
        return false;
    };
    // 先一遍把文件按文件夹分好(原来每个文件夹都把所有文件翻一遍，几千个文件、几十个文件夹时很慢)
    QHash<QString, QList<int>> byFolder;
    for (int i = 0; i < m_store->count(); ++i) {
        if (FileStore::matches(m_store->at(i), query))
            byFolder[m_store->at(i).folder].append(i);
    }
    QSet<QString> parents;  // 有子文件夹的
    QHash<QString, int> childFolders;  // 文件夹 → 直接的子文件夹个数
    for (const QString &f : folders)
        if (!f.isEmpty()) {
            parents.insert(FileStore::folderParent(f));
            ++childFolders[FileStore::folderParent(f)];
        }
    int shown = 0;
    int budget = kRowsTotal;  // 整个列表最多先建这么多行，剩下的文件夹只放「显示 N 个文件」
    // 搜索时某一区一个对得上的都没有，就不写这一区的小标题
    auto sectionHasMatch = [&](int from, int to) {
        if (!searching)
            return true;
        for (int i = from; i < to; ++i)
            if (!byFolder.value(folders.at(i)).isEmpty())
                return true;
        return false;
    };
    const bool showLocalTitle = sectioned && sectionHasMatch(0, localCount);
    const bool showOnlineTitle = sectioned && sectionHasMatch(localCount, int(folders.size()));
    for (int folderIndex = 0; folderIndex < folders.size(); ++folderIndex) {
        const QString &folder = folders.at(folderIndex);
        if (folderIndex == 0 && showLocalTitle)
            addSectionTitle(tr("本机"));
        if (folderIndex == localCount && showOnlineTitle)
            addSectionTitle(tr("在线"));
        const QList<int> members = byFolder.value(folder);
        if (members.isEmpty() && searching)
            continue;  // 搜索时整组都对不上，组标题也不显示
        if (!searching && hiddenByParent(folder))
            continue;
        shown += int(members.size());
        const int indent = searching || folder.isEmpty() ? 0 : FileStore::folderDepth(folder) * 16;
        if (grouped) {
            // 标题上的数：里面直接有几项(子文件夹 + 文件)，跟展开后看到的一致；搜索时是对得上的文件数。
            // 在线文件夹还没读过(这次没读、里面也没东西)时不写数，免得显示 0 像是空的
            int count = int(members.size());
            if (!searching && !folder.isEmpty()) {
                count += childFolders.value(folder);
                if (count == 0 && !m_store->folderRemote(folder).isEmpty() && !m_lastRefresh.contains(folder))
                    count = -1;
            }
            QWidget *header = createFolderHeader(folder, count);
            header->setContentsMargins(indent, 0, 0, 0);
            makeDropTarget(header, folder);  // 折叠着也能往里拖
            m_rows->insertWidget(position++, header);
        }
        if (grouped && !searching && m_collapsed.contains(folder))
            continue;  // 折叠了：只显示标题
        const bool hasChildren = !folder.isEmpty() && parents.contains(folder);
        if (members.isEmpty() && !hasChildren && HelpText::shown()) {  // 空文件夹：提示怎么往里放文件
            auto *empty = new QLabel(tr("空文件夹。可将文件拖放至此，或点击右侧 ⋯ →「在此添加文件…」"));
            empty->setProperty("role", "commandContent");
            empty->setWordWrap(true);
            empty->setContentsMargins(indent + 14, 0, 0, 4);
            makeDropTarget(empty, folder);
            m_rows->insertWidget(position++, empty);
        }
        // 一个文件夹先只列前 kRowsPerFolder 个，其余点「显示其余…」再列：几千行一次建出来会卡
        const int allowed = m_showAll.contains(folder) ? int(members.size()) : qMin(kRowsPerFolder, qMax(0, budget));
        const bool limited = members.size() > allowed;
        const QList<int> visible = limited ? members.mid(0, allowed) : members;
        budget -= int(visible.size());
        if (m_gridView && !visible.isEmpty()) {  // 方格：这个文件夹的文件排成一组卡片
            auto *grid = new FileGrid;
            grid->setObjectName(QStringLiteral("fileGrid"));
            makeDropTarget(grid, folder);
            for (int i : std::as_const(visible)) {
                FileTile *tile = createTile(i);
                makeDropTarget(tile, folder);
                grid->addTile(tile);
            }
            auto *wrap = new QWidget;
            auto *wrapLayout = new QHBoxLayout(wrap);
            wrapLayout->setContentsMargins(indent, 0, 0, 0);
            wrapLayout->addWidget(grid);
            m_rows->insertWidget(position++, wrap);
        }
        for (int i : m_gridView ? QList<int>() : visible) {
            QWidget *row = createRow(i);
            makeDropTarget(row, folder);  // 拖到某个文件上 = 拖进它所在的文件夹
            if (indent > 0) {  // 子文件夹里的文件跟着缩进：外面套一层留出左边距
                auto *wrap = new QWidget;
                auto *wrapLayout = new QHBoxLayout(wrap);
                wrapLayout->setContentsMargins(indent, 0, 0, 0);
                wrapLayout->addWidget(row);
                m_rows->insertWidget(position++, wrap);
            } else {
                m_rows->insertWidget(position++, row);
            }
        }
        if (limited) {
            const int rest = int(members.size() - visible.size());
            auto *more = new QPushButton(visible.isEmpty() ? tr("显示 %n 个文件", nullptr, rest)
                                                           : tr("显示其余 %n 个文件", nullptr, rest));
            more->setProperty("size", "small");
            more->setObjectName(QStringLiteral("fileShowMore"));
            connect(more, &QPushButton::clicked, this, [this, folder] {
                m_showAll.insert(folder);
                rebuild();
            });
            auto *wrap = new QWidget;
            auto *wrapLayout = new QHBoxLayout(wrap);
            wrapLayout->setContentsMargins(indent + 14, 2, 0, 6);
            wrapLayout->addWidget(more);
            wrapLayout->addStretch();
            m_rows->insertWidget(position++, wrap);
        }
    }
    m_noMatch->setText(tr("未找到匹配「%1」的文件").arg(query.trimmed()));
    m_noMatch->setVisible(searching && shown == 0);

    const bool empty = m_store->count() == 0 && folders.isEmpty();
    m_hint->setVisible(empty && HelpText::shown());  // 关了说明文字就空着
    const int missing = m_store->missingCount();
    m_missingText->setText(tr("%1 个文件在本机不存在").arg(missing));
    m_missingRow->setVisible(missing > 0);
    // 删掉了的文件不再算选中；一个文件都没有了就退出多选
    for (auto it = m_selected.begin(); it != m_selected.end();)
        it = m_store->indexOf(*it) < 0 ? m_selected.erase(it) : std::next(it);
    if (m_selecting && m_store->count() == 0)
        setSelecting(false);
    refreshSelection();
    m_scroll->setVisible(!empty);
}

// 文件夹标题：▾ 主控 Flash  2，点一下折叠 / 展开
QWidget *FilePanel::createFolderHeader(const QString &folder, int count)
{
    const bool collapsed = m_collapsed.contains(folder) && m_search->text().trimmed().isEmpty();
    // 用 QPushButton 不用 QToolButton：样式表的 text-align: left 只对 QPushButton 起作用
    auto *header = new FolderHeaderButton;
    header->setProperty("role", "folderHeader");
    header->setCursor(Qt::PointingHandCursor);
    // 平时只写文件夹自己的名字(层级看缩进)；搜索时不分层，写完整路径
    const bool searching = !m_search->text().trimmed().isEmpty();
    const QString title = folder.isEmpty() ? tr("未分类")
                          : searching      ? QString(folder).replace(QLatin1Char('/'), QStringLiteral(" / "))
                                           : FileStore::folderName(folder);
    const bool online = !folder.isEmpty() && !m_store->folderRemote(folder).isEmpty();
    QString base = QStringLiteral("%1  %2").arg(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"),
                                                 title);  // 在线的看分区和右边的云按钮，不再写「· 在线」
    if (count >= 0)  // -1：在线文件夹还没读过，不知道有几项
        base += QStringLiteral("  %1").arg(count);
    header->setProperty("countUnknown", count < 0);
    header->setProperty("baseText", base);
    const QString note = m_syncNotes.value(folder);
    header->setFullText(note.isEmpty() ? base : base + QStringLiteral("  · ") + note);
    if (!folder.isEmpty())
        m_folderHeaders.insert(folder, header);
    header->setToolTip(folder.isEmpty() ? (collapsed ? tr("展开") : tr("折叠"))
                                        : title + QLatin1Char('\n') + tr("单击%1。\n按住拖动到其他文件夹标题上：拖到上沿 / 下沿排在其前 / 后，"
                                             "拖到中间则放入其中")
                                              .arg(collapsed ? tr("展开") : tr("折叠")));
    if (const QString error = m_syncErrors.value(folder); !error.isEmpty()) {
        header->setProperty("syncError", true);
        header->setToolTip(tr("在线文件夹读取失败：%1\n可在 ⋯ 菜单中单击「刷新」重试").arg(error));
    }
    if (!folder.isEmpty()) {  // 文件夹能拖：按住标题拖
        header->setProperty("folderPath", folder);
        header->installEventFilter(this);
    }
    header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(header, &QPushButton::clicked, this, [this, folder] {
        if (!m_search->text().trimmed().isEmpty())
            return;  // 搜索时都是展开的，点了不折叠
        if (m_collapsed.contains(folder))
            m_collapsed.remove(folder);
        else
            m_collapsed.insert(folder);
        QSettings().setValue("files/collapsedFolders", QStringList(m_collapsed.cbegin(), m_collapsed.cend()));
        rebuild();
        if (!m_collapsed.contains(folder))
            refreshRemoteFolder(folder);  // 展开在线文件夹：读一下最新的(30 秒内读过就不读)
    });

    // 右边的 ⋯：在这里添加文件、改名、删除(「未分类」只能添加文件)
    auto *more = new QToolButton;
    more->setAutoRaise(true);
    Theme::setButtonIcon(more, QStringLiteral("more"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
    more->setToolTip(tr("文件夹操作"));
    more->setPopupMode(QToolButton::InstantPopup);  // 一点就弹出菜单
    auto *menu = new QMenu(more);
    connect(menu->addAction(tr("在此添加文件…")), &QAction::triggered, this, [this, folder] { addFile(folder); });
    connect(menu->addAction(tr("从在线位置添加…")), &QAction::triggered, this, [this, folder] { openRemote(folder); });
    if (!folder.isEmpty() && !m_store->folderRemote(folder).isEmpty()) {
        QAction *sync = menu->addAction(m_syncingFolders.contains(folder) ? tr("正在读取…") : tr("刷新"));
        sync->setEnabled(!m_syncingFolders.contains(folder));
        sync->setToolTip(tr("重新读取在线文件夹：新增的文件添加进来，在线已删除的移除。展开文件夹时也会自动读取"));
        connect(sync, &QAction::triggered, this, [this, folder] { refreshRemoteFolder(folder, true); });
    }
    // 在线文件夹最上层：「断开」(整个从文件区去掉，云端不动)；在线的子文件夹跟着云端走，不能单独删
    const bool onlineRoot = online && (FileStore::folderParent(folder).isEmpty()
                                       || m_store->folderRemote(FileStore::folderParent(folder)).isEmpty());
    if (!folder.isEmpty()) {
        connect(menu->addAction(tr("新建子文件夹…")), &QAction::triggered, this, [this, folder] { newFolder(folder); });
        connect(menu->addAction(tr("重命名…")), &QAction::triggered, this, [this, folder] { renameFolder(folder); });
        if (onlineRoot) {
            menu->addSeparator();
            QAction *disconnect = menu->addAction(tr("断开在线文件夹…"));
            disconnect->setObjectName(QStringLiteral("disconnectRemoteFolder"));
            connect(disconnect, &QAction::triggered, this, [this, folder] { disconnectRemoteFolder(folder); });
        } else if (!online) {
            menu->addSeparator();
            connect(menu->addAction(tr("删除文件夹…")), &QAction::triggered, this, [this, folder] { removeFolder(folder); });
        }
    }
    more->setMenu(menu);
    more->setProperty("role", "folderMore");  // 样式表里去掉右下角的小三角

    // 在线文件夹：整个保存到本机(云) / 已全部保存(绿色勾，再点释放本机副本)
    QToolButton *saveButton = nullptr;
    if (online) {
        saveButton = new QToolButton;
        saveButton->setObjectName(QStringLiteral("saveFolderLocally"));
        saveButton->setAutoRaise(true);
        const bool saving = m_folderSaving.contains(folder);
        const FolderSaveState state = folderSaveState(folder);
        const bool allSaved = !saving && state.online > 0 && state.saved == state.online;
        saveButton->setProperty("saved", allSaved);
        if (allSaved)
            Theme::setButtonIcon(saveButton, QStringLiteral("check"), QStringLiteral("success"), 13, QStringLiteral("success"));
        else
            Theme::setButtonIcon(saveButton, QStringLiteral("cloud"), saving ? QStringLiteral("accent") : QStringLiteral("mutedText"),
                                 13, QStringLiteral("text"));
        saveButton->setToolTip(saving     ? tr("正在保存到本机，单击停止")
                               : allSaved ? tr("文件夹中的文件已全部保存到本机。单击释放本机副本")
                                          : tr("将整个文件夹(含子文件夹)保存到本机，保存后可发送、传输"));
        connect(saveButton, &QToolButton::clicked, this, [this, folder, allSaved] {
            if (allSaved)
                releaseFolderLocally(folder);
            else
                saveFolderLocally(folder);
        });
    }

    auto *bar = new QFrame;
    bar->setProperty("role", "folderBar");  // 拖到上面时样式表画个蓝框
    auto *barLayout = new QHBoxLayout(bar);
    barLayout->setContentsMargins(0, 0, 0, 0);
    barLayout->setSpacing(0);
    barLayout->addWidget(header, 1);
    if (saveButton)
        barLayout->addWidget(saveButton);
    barLayout->addWidget(more);
    return bar;
}

// 在线文件右边的按钮(列表一行、方格一张卡片共用)：没在线来源的返回空
QToolButton *FilePanel::createSaveButton(const FileEntry &entry, bool missing, QWidget *parent)
{
    const QString id = entry.id;
    const RemoteRef remote = RemoteRef::parse(entry.remote);
    const bool updating = m_updating.contains(id);
    const bool remoteGone = entry.remoteGone && !missing;
    QToolButton *updateButton = nullptr;
    // 在线文件：「保存到本机」开关。没保存是云(点了下载到本机)，保存了是绿色的勾(再点释放本机副本)。
    // 文件区本来就实时读在线的，不用再单独「更新」；发送、传输要本机有文件
    if (remote.isValid() && remoteGone) {  // 云端删了、本机改过：只能上传回去(或者移除)
        updateButton = new QToolButton(parent);
        updateButton->setObjectName(QStringLiteral("uploadBack"));
        updateButton->setAutoRaise(true);
        Theme::setButtonIcon(updateButton, QStringLiteral("arrow-up"), QStringLiteral("accent"), 13, QStringLiteral("text"));
        updateButton->setToolTip(m_updating.contains(id) ? tr("正在上传…") : tr("上传回云端(恢复为在线文件)"));
        updateButton->setEnabled(!m_updating.contains(id));
        connect(updateButton, &QToolButton::clicked, this, [this, id] { uploadBack(id); });
    } else if (remote.isValid()) {
        const bool saved = !missing && !updating;
        updateButton = new QToolButton(parent);
        updateButton->setObjectName(QStringLiteral("updateFromRemote"));
        updateButton->setAutoRaise(true);
        updateButton->setProperty("saved", saved);
        if (saved)
            Theme::setButtonIcon(updateButton, QStringLiteral("check"), QStringLiteral("success"), 13, QStringLiteral("success"));
        else
            Theme::setButtonIcon(updateButton, QStringLiteral("cloud"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
        updateButton->setToolTip(updating ? tr("正在保存到本机…")
                                 : saved  ? tr("已保存到本机。单击释放本机副本(在线文件保留，仍可在线播放)")
                                          : tr("保存到本机(发送、传输需要本机副本)"));
        updateButton->setEnabled(!updating);
        connect(updateButton, &QToolButton::clicked, this, [this, id, saved] {
            if (saved)
                releaseLocalCopy(id);
            else
                updateFromRemote(id);
        });
    }

    return updateButton;
}

// 方格视图的一张卡片：缩略图、名字，右上角是在线文件的按钮。发送、修改、移除在右键菜单里
FileTile *FilePanel::createTile(int index)
{
    const FileEntry &entry = m_store->at(index);
    const QString id = entry.id;
    auto *tile = new FileTile(entry.name, entry.path, entry.remote);
    tile->setObjectName(QStringLiteral("fileTile"));
    tile->setProperty("fileId", id);
    bool missing = false;
    const QString info = m_updating.contains(id) ? savingText(id) : fileInfoText(entry, &missing);
    const bool online = RemoteRef::parse(entry.remote).isValid();
    tile->setMissing(missing && !online);
    tile->setFavorite(entry.favorite);
    tile->setSelected(m_selecting && m_selected.contains(id));
    tile->setWarning(entry.remoteGone && !missing);
    if (m_updating.contains(id) && m_store->hasProgress(id)) {
        const FileStore::Progress progress = m_store->progress(id);
        tile->setProgress(progress.total > 0 ? double(progress.received) / double(progress.total) : -1, savingText(id));
    }
    const QString status = entry.remoteGone && !missing ? tr("云端已删除，本机副本有修改")
                           : missing && online          ? tr("在线文件，尚未下载到本机")
                                                        : info;
    tile->setToolTip(tr("%1\n%2\n双击视频可在视频控件中播放；右键可发送、修改、移除").arg(entry.name, status));
    if (!m_selecting) {
        if (QToolButton *button = createSaveButton(entry, missing, tile))
            tile->setCornerButton(button);
    }
    return tile;
}

// 一个文件的右键菜单(方格视图里卡片上没有按钮，都在这里；列表视图也能用)
void FilePanel::showFileMenu(const QString &id, const QPoint &globalPos)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    const bool missing = !QFileInfo(entry.path).isFile();
    const bool online = RemoteRef::parse(entry.remote).isValid();
    QMenu menu(this);
    QAction *send = menu.addAction(tr("发送"));
    send->setEnabled(!missing);
    connect(send, &QAction::triggered, this, [this, id] { emit sendRequested(id); });
    if (online && entry.remoteGone && !missing) {
        connect(menu.addAction(tr("上传回云端")), &QAction::triggered, this, [this, id] { uploadBack(id); });
    } else if (online) {
        QAction *save = menu.addAction(missing ? tr("保存到本机") : tr("释放本机副本"));
        save->setEnabled(!m_updating.contains(id));
        connect(save, &QAction::triggered, this, [this, id, missing] {
            if (missing)
                updateFromRemote(id);
            else
                releaseLocalCopy(id);
        });
    }
    connect(menu.addAction(entry.favorite ? tr("取消收藏") : tr("收藏")), &QAction::triggered, this,
            [this, id, favorite = entry.favorite] { m_store->setFavorite(id, !favorite); });
    connect(menu.addAction(tr("修改…")), &QAction::triggered, this, [this, id] { edit(id); });
    menu.addSeparator();
    connect(menu.addAction(tr("从文件区移除…")), &QAction::triggered, this, [this, id] { remove(id); });
    menu.exec(globalPos);
}

void FilePanel::setGridView(bool on)
{
    if (m_gridView == on)
        return;
    m_gridView = on;
    QSettings().setValue("files/view", on ? "grid" : "list");
    Theme::setButtonIcon(m_viewButton, on ? QStringLiteral("view-list") : QStringLiteral("view-grid"),
                         QStringLiteral("iconText"), 14, QStringLiteral("accent"));
    m_viewButton->setToolTip(on ? tr("切换为列表视图") : tr("切换为方格视图"));
    rebuild();
}

QWidget *FilePanel::createRow(int index)
{
    const FileEntry &entry = m_store->at(index);
    const QString id = entry.id;

    auto *row = new QFrame;
    row->setProperty("role", "commandRow");  // 跟指令列表同一种小卡片
    RevealHover::attach(row);
    row->setProperty("fileId", id);          // 拖动时知道拖的是哪个文件
    row->setToolTip(tr("按住拖动到文件夹上即可移入该文件夹"));

    // 名字放不下时末尾变「…」：文件名大多没有空格，折行折不开，硬切会切在半个字母上压住旁边的标签
    auto *name = new ElidedLabel(entry.name, row);
    name->setProperty("role", "commandName");

    bool missing = false;
    const bool updating = m_updating.contains(id);
    auto *info = new ElidedLabel(updating ? savingText(id) : fileInfoText(entry, &missing), row);
    info->setObjectName(QStringLiteral("fileInfo"));
    info->setProperty("missing", missing);
    info->setProperty("updating", updating);
    info->setProperty("filePath", entry.path);
    const RemoteRef remote = RemoteRef::parse(entry.remote);
    const bool onlineOnly = missing && !updating && remote.isValid();
    if (onlineOnly)
        info->setFullText(tr("在线文件，尚未下载到本机"));
    const bool remoteGone = entry.remoteGone && !missing;
    if (remoteGone)
        info->setFullText(tr("云端已删除，本机副本有修改"));
    info->setProperty("role", (missing && !onlineOnly) || remoteGone ? "hintError" : "commandContent");
    QString infoTip = tr("%1\n修改时间 %2").arg(entry.path, QFileInfo(entry.path).lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    if (onlineOnly)
        infoTip = tr("视频播放器可直接在线播放；发送、传输前请先单击右侧的云图标保存到本机");
    if (remoteGone)
        infoTip = tr("此文件已在云端删除，但本机副本在下载后修改过，因此保留。\n"
                     "单击右侧的上传图标传回云端，或单击 × 移除(本机副本一并删除)\n%1").arg(entry.path);
    if (remote.isValid()) {
        const auto connection = m_remote->find(remote.connectionId);
        infoTip += tr("\n来自在线位置：%1%2").arg(connection ? connection->name : tr("(连接已删除)"), remote.path);
    }
    info->setToolTip(infoTip);

    auto *send = new QPushButton(tr("发送"), row);
    send->setProperty("size", "small");
    send->setEnabled(!missing);
    connect(send, &QPushButton::clicked, this, [this, id] { emit sendRequested(id); });

    QToolButton *updateButton = createSaveButton(entry, missing, row);

    // 收藏：收藏了是实心的星(警告色，跟蓝色强调区分开)，没收藏是灰色空心的
    auto *favoriteButton = new QToolButton(row);
    favoriteButton->setObjectName(QStringLiteral("fileFavorite"));
    favoriteButton->setAutoRaise(true);
    favoriteButton->setIconSize(QSize(13, 13));
    favoriteButton->setProperty("favorite", entry.favorite);
    applyFavoriteIcon(favoriteButton);
    connect(Theme::notifier(), &Theme::Notifier::changed, favoriteButton, [favoriteButton] { applyFavoriteIcon(favoriteButton); });
    favoriteButton->setToolTip(entry.favorite ? tr("取消收藏") : tr("收藏"));
    favoriteButton->setProperty("fileId", id);
    connect(favoriteButton, &QToolButton::clicked, this, [this, id] {
        const int at = m_store->indexOf(id);
        if (at >= 0)
            m_store->setFavorite(id, !m_store->at(at).favorite);
    });

    auto *editButton = new QToolButton(row);
    editButton->setAutoRaise(true);
    Theme::setButtonIcon(editButton, QStringLiteral("settings"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
    editButton->setToolTip(tr("修改"));
    connect(editButton, &QToolButton::clicked, this, [this, id] { edit(id); });

    auto *removeButton = new QToolButton(row);
    removeButton->setObjectName(QStringLiteral("closeButton"));
    removeButton->setAutoRaise(true);
    Theme::setButtonIcon(removeButton, QStringLiteral("close"), QStringLiteral("mutedText"), 11, QStringLiteral("danger"));
    removeButton->setToolTip(tr("从文件区移除(电脑上的文件不会删)"));
    connect(removeButton, &QToolButton::clicked, this, [this, id] { remove(id); });

    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(8, 6, 4, 6);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    // 多选时最前面一列是勾，发送 / 修改 / 移除藏起来(点一行就是选它)
    const int first = m_selecting ? 1 : 0;
    if (m_selecting) {
        auto *check = new QCheckBox(row);
        check->setObjectName(QStringLiteral("fileCheck"));
        check->setChecked(m_selected.contains(id));
        connect(check, &QCheckBox::clicked, this, [this, id] { toggleSelected(id); });
        grid->addWidget(check, 0, 0);
        send->hide();
        if (!entry.favorite)
            favoriteButton->hide();  // 多选时只留收藏了的星标，不能点
        favoriteButton->setEnabled(false);
        if (updateButton)
            updateButton->hide();
        editButton->hide();
        removeButton->hide();
    }
    grid->addWidget(name, 0, first);
    grid->setColumnStretch(first, 1);  // 名字那一列占剩下的宽度(名字长了在这一列里折行)
    grid->addWidget(favoriteButton, 0, first + 1);
    if (!m_selecting) {
        grid->addWidget(send, 0, 2);
        if (updateButton)
            grid->addWidget(updateButton, 0, 3);
        grid->addWidget(editButton, 0, 4);
        grid->addWidget(removeButton, 0, 5);
    }
    grid->addWidget(info, 1, first, 1, 6);

    // 标签一个个排成小方块
    if (!entry.tags.isEmpty()) {
        auto *tags = new QHBoxLayout;
        tags->setSpacing(4);
        for (const QString &text : entry.tags) {
            auto *chip = new QLabel(text, row);
            chip->setProperty("role", "commandTag");
            chip->setToolTip(tr("流程的「传输文件」可以用标签找到这个文件"));
            tags->addWidget(chip);
        }
        tags->addStretch();
        grid->addLayout(tags, 2, first, 1, 6);
    }
    return row;
}

void FilePanel::makeDropTarget(QWidget *widget, const QString &folder, bool externalOnly)
{
    widget->setAcceptDrops(true);
    widget->setProperty("dropFolder", folder);
    widget->setProperty("dropExternalOnly", externalOnly);
    widget->installEventFilter(this);
}

bool FilePanel::canDrop(const QWidget *target, const QMimeData *mime) const
{
    if (!target->property("dropFolder").isValid())
        return false;
    if (mime->hasFormat(QLatin1String(kFolderMime))) {
        // 文件夹只能拖到别的文件夹标题上；不能拖到自己或者自己的子文件夹上
        const QString dragged = QString::fromUtf8(mime->data(QLatin1String(kFolderMime)));
        const QString folder = target->property("dropFolder").toString();
        return target->property("role").toString() == QLatin1String("folderBar") && !folder.isEmpty()
               && folder != dragged && !folder.startsWith(dragged + QLatin1Char('/'));
    }
    if (mime->hasFormat(QLatin1String(kFileMime)))
        return !target->property("dropExternalOnly").toBool();
    // 从访达 / 资源管理器拖进来的：至少有一个是电脑上的文件(不是文件夹、网址)
    const QList<QUrl> urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &url) {
        return url.isLocalFile() && (QFileInfo(url.toLocalFile()).isFile() || QFileInfo(url.toLocalFile()).isDir());
    });
}

// 放下后要做的事：自己拖的(还在 exec 里)等拖完再做；别处拖进来的等这一轮事件处理完再做
void FilePanel::afterDrag(std::function<void()> action)
{
    if (m_dragging)
        m_afterDrag.append(std::move(action));
    else
        QTimer::singleShot(0, this, std::move(action));
}

void FilePanel::drop(const QMimeData *mime, const QString &folder)
{
    if (mime->hasFormat(QLatin1String(kFileMime))) {
        // 挪动会让列表整个重建、删掉现在的行，而拖放这时还没结束(被拖的那一行还在用)：等拖放结束再挪
        const QString id = QString::fromUtf8(mime->data(QLatin1String(kFileMime)));
        afterDrag([this, id, folder] { m_store->moveToFolder(id, folder); });
        return;
    }
    QStringList paths;
    for (const QUrl &url : mime->urls()) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    // 拖放还没结束时弹对话框，macOS 上访达会一直卡在"拖着"的状态：等这一轮事件处理完再弹
    QTimer::singleShot(0, this, [this, paths, folder] { addPaths(paths, folder); });
}

void FilePanel::addPaths(const QStringList &paths, const QString &folder)
{
    QStringList files;
    QStringList dirs;  // 文件夹：整个导入，子文件夹照搬
    for (const QString &path : paths) {
        const QFileInfo info(path);
        if (info.isDir())
            dirs.append(path);
        else if (info.isFile())
            files.append(path);
    }
    for (const QString &dir : std::as_const(dirs))
        importDirectory(dir, folder);
    if (files.size() == 1 && dirs.isEmpty()) {
        edit(QString(), files.first(), folder);  // 一个文件：跟「添加文件」一样，起名字、打标签
        return;
    }
    for (const QString &path : std::as_const(files)) {  // 好几个：直接加进来，名字用文件名，回头再点 ⚙ 改
        FileEntry entry;
        entry.path = path;
        entry.name = QFileInfo(path).completeBaseName();
        entry.folder = folder;
        m_store->add(entry);
    }
}

#ifdef Q_OS_MACOS
void FilePanel::addFilesOrFolders(const QString &folder)
{
    QSettings settings;
    const QStringList paths = MacWindow::chooseFilesOrFolders(tr("选择要添加的文件或文件夹(可多选)"), tr("添加"),
                                                              settings.value("files/lastDir").toString());
    if (paths.isEmpty())
        return;
    const QFileInfo first(paths.first());
    settings.setValue("files/lastDir", first.absolutePath());
    addPaths(paths, folder);
}
#endif

void FilePanel::setDropHighlight(QWidget *widget, bool on)
{
    widget->setProperty("dropTarget", on);
    widget->setProperty("dropZone", QString());
    Theme::repolish(widget);
}

bool FilePanel::eventFilter(QObject *watched, QEvent *event)
{
    auto *widget = qobject_cast<QWidget *>(watched);
    if (!widget)
        return QWidget::eventFilter(watched, event);
    if (widget == m_search) {
        if (event->type() == QEvent::Resize) {
            for (auto *button : m_normalBar->findChildren<QToolButton *>())
                button->setFixedHeight(m_search->height());
        }
        return QWidget::eventFilter(watched, event);
    }

    switch (event->type()) {
    // ---- 拖出去：在文件那一行按下，移动超过系统规定的距离才算开始拖(免得点一下也变成拖) ----
    case QEvent::MouseButtonPress: {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() == Qt::LeftButton
            && (widget->property("fileId").isValid() || widget->property("folderPath").isValid())) {
            m_pressedRow = widget;
            m_pressPos = mouse->globalPosition().toPoint();
        }
        break;
    }
    case QEvent::MouseButtonDblClick: {
        auto *mouse = static_cast<QMouseEvent *>(event);
        const QString id = widget->property("fileId").toString();
        if (id.isEmpty() || mouse->button() != Qt::LeftButton || m_selecting)
            break;
        m_pressedRow = nullptr;
        emit fileActivated(id);
        return true;
    }
        case QEvent::MouseButtonRelease: {
        // 按下又松开、没拖动：点了一行。多选时选上 / 取消；平时按住 ⌘ / Ctrl 点就进入多选
        auto *mouse = static_cast<QMouseEvent *>(event);
        const QString id = widget->property("fileId").toString();
        if (m_pressedRow != widget || id.isEmpty() || mouse->button() != Qt::LeftButton)
            break;
        m_pressedRow = nullptr;
        if (m_selecting) {
            toggleSelected(id);
            return true;
        }
        if (mouse->modifiers() & Qt::ControlModifier) {  // macOS 上 ⌘ 在 Qt 里就是 ControlModifier
            setSelecting(true);
            toggleSelected(id);
            return true;
        }
        break;
    }
    case QEvent::MouseMove: {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (m_pressedRow != widget || !(mouse->buttons() & Qt::LeftButton))
            break;
        if ((mouse->globalPosition().toPoint() - m_pressPos).manhattanLength() < QApplication::startDragDistance())
            break;
        m_pressedRow = nullptr;
        auto *mime = new QMimeData;
        const bool isFolder = widget->property("folderPath").isValid();
        if (isFolder)
            mime->setData(QLatin1String(kFolderMime), widget->property("folderPath").toString().toUtf8());
        else
            mime->setData(QLatin1String(kFileMime), widget->property("fileId").toString().toUtf8());
        // 文件夹拖的是整条标题(连同右边的 ⋯)
        QWidget *shown = isFolder ? widget->parentWidget() : widget;
        // QDrag：一次拖放。拖的时候鼠标下面跟着这一行的截图(半透明)
        // QDrag 挂在面板上，不挂在这一行上：放下时列表会重建，这一行会被删掉，
        // 挂在它上面的话拖放对象跟着被删，exec() 还没返回就崩溃
        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        QPixmap image = shown->grab();
        QPixmap faded(image.size());
        faded.setDevicePixelRatio(image.devicePixelRatio());
        faded.fill(Qt::transparent);
        QPainter painter(&faded);
        painter.setOpacity(0.7);
        painter.drawPixmap(0, 0, image);
        painter.end();
        drag->setPixmap(faded);
        drag->setHotSpot(shown->mapFromGlobal(m_pressPos));
        // QPointer：exec() 期间这个控件可能已经被删了(列表重建)，删了它会自动变成空指针
        const QPointer<QWidget> source(widget);
        m_dragging = true;
        drag->exec(Qt::MoveAction);  // 一直到松开鼠标才返回
        m_dragging = false;
        drag->deleteLater();
        if (auto *button = qobject_cast<QPushButton *>(source.data()))
            button->setDown(false);  // 按下的标题按钮松开了(松开事件被拖放用掉了，它自己不知道)
        // 放下后的挪动、拖动期间攒下的重建：回到外层事件循环再做(这个事件处理完、这一行才能安全删掉)
        const auto pending = std::exchange(m_afterDrag, {});
        const bool dirty = m_dirty;
        QTimer::singleShot(0, this, [this, pending, dirty] {
            for (const auto &action : pending)
                action();
            if (dirty && m_dirty)
                rebuild();
        });
        return true;
    }
    // ---- 拖进来 ----
    case QEvent::DragEnter:
    case QEvent::DragMove: {
        auto *drag = static_cast<QDragMoveEvent *>(event);
        if (!canDrop(widget, drag->mimeData()))
            break;
        // 文件区里的文件、文件夹：挪动；外面拖进来的：复制(只是记下位置，原文件不动)
        const bool external = !drag->mimeData()->hasFormat(QLatin1String(kFileMime))
                              && !drag->mimeData()->hasFormat(QLatin1String(kFolderMime));
        drag->setDropAction(external ? Qt::CopyAction : Qt::MoveAction);
        drag->accept();
        if (drag->mimeData()->hasFormat(QLatin1String(kFolderMime))) {
            // 文件夹：按落点画线(上沿 / 下沿)或者虚线框(中间，放进去)
            const FolderDrop zone = folderDropZone(widget, drag->position().y());
            widget->setProperty("dropZone", zone == FolderDrop::Before ? "before" : zone == FolderDrop::After ? "after" : "into");
            widget->setProperty("dropTarget", false);
            Theme::repolish(widget);
        } else {
            setDropHighlight(widget, true);
        }
        return true;
    }
    case QEvent::DragLeave:
        setDropHighlight(widget, false);
        break;
    case QEvent::Drop: {
        auto *dropEvent = static_cast<QDropEvent *>(event);
        setDropHighlight(widget, false);
        if (!canDrop(widget, dropEvent->mimeData()))
            break;
        dropEvent->acceptProposedAction();
        if (dropEvent->mimeData()->hasFormat(QLatin1String(kFolderMime))) {
            const QString dragged = QString::fromUtf8(dropEvent->mimeData()->data(QLatin1String(kFolderMime)));
            const QString target = widget->property("dropFolder").toString();
            const FolderDrop zone = folderDropZone(widget, dropEvent->position().y());
            // 跟挪文件一样，等拖放结束再挪：挪完列表重建，现在的标题(包括被拖的那个)都会被删掉
            afterDrag([this, dragged, target, zone] {
                const bool ok = zone == FolderDrop::Into
                                    ? m_store->moveFolder(dragged, target)
                                    : m_store->moveFolder(dragged, FileStore::folderParent(target), target,
                                                          zone == FolderDrop::After);
                if (!ok) {
                    QMessageBox::warning(this, tr("未移动"),
                                         tr("那里已经有一个叫「%1」的文件夹了").arg(FileStore::folderName(dragged)));
                } else if (zone == FolderDrop::Into) {
                    m_collapsed.remove(target);  // 放进去了：展开，让人看到
                    rebuild();
                }
            });
            return true;
        }
        drop(dropEvent->mimeData(), widget->property("dropFolder").toString());
        return true;
    }
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

void FilePanel::addFile(const QString &folder)
{
    // 记住上次从哪个文件夹选的，下次直接打开那里
    QSettings settings;
    const QString path = QFileDialog::getOpenFileName(this, tr("选择要发送的文件"),
                                                      settings.value("files/lastDir").toString());
    if (path.isEmpty())
        return;
    settings.setValue("files/lastDir", QFileInfo(path).absolutePath());
    edit(QString(), path, folder);
}

void FilePanel::addLocalFolder(const QString &folder)
{
    QSettings settings;
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择要添加的文件夹"), settings.value("files/lastDir").toString());
    if (dir.isEmpty())
        return;
    settings.setValue("files/lastDir", dir);
    const int added = importDirectory(dir, folder);
    if (added == 0)
        QMessageBox::information(this, tr("添加文件夹"), tr("「%1」中没有可添加的新文件").arg(QFileInfo(dir).fileName()));
}

int FilePanel::importDirectory(const QString &dir, const QString &folder)
{
    const QDir root(dir);
    if (!root.exists())
        return 0;
    {  // 文件特别多(选错成整个用户目录)：先确认
        constexpr int kManyFiles = 3000;
        int count = 0;
        QDirIterator probe(root.absolutePath(), QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (probe.hasNext() && count <= kManyFiles) {
            probe.next();
            ++count;
        }
        if (count > kManyFiles
            && QMessageBox::question(this, tr("添加文件夹"),
                                     tr("「%1」中的文件超过 %2 个，全部添加到文件区吗？").arg(root.dirName()).arg(kManyFiles))
                   != QMessageBox::Yes)
            return 0;
    }
    QString rootName = root.dirName();
    if (rootName.isEmpty())  // 选的是盘符 / 根目录
        rootName = QDir::toNativeSeparators(root.absolutePath()).remove(QLatin1Char(':')).remove(QLatin1Char('\\')).remove(QLatin1Char('/'));
    if (rootName.isEmpty())
        rootName = tr("文件夹");
    rootName.replace(QLatin1Char('/'), QLatin1Char('_'));
    // 文件区文件夹：已有同名的就用它(addFolder 返回空)
    auto ensureFolder = [this](const QString &name, const QString &parent) {
        const QString created = m_store->addFolder(name, parent);
        return created.isEmpty() ? (parent.isEmpty() ? name : parent + QLatin1Char('/') + name) : created;
    };
    QSet<QString> known;  // 已经添加过的路径
    for (int i = 0; i < m_store->count(); ++i)
        known.insert(QDir::cleanPath(m_store->at(i).path));
    const QString top = ensureFolder(rootName, folder);
    QHash<QString, QString> folderOf;  // 电脑上的相对路径 → 文件区文件夹
    folderOf.insert(QString(), top);
    QList<FileEntry> entries;
    QDirIterator it(root.absolutePath(), QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = QDir::cleanPath(it.next());
        const QFileInfo info = it.fileInfo();
        if (info.isHidden() || known.contains(path))
            continue;
        const QString relative = QDir::cleanPath(root.relativeFilePath(info.absolutePath()));
        const QString key = relative == QLatin1String(".") ? QString() : relative;
        if (!folderOf.contains(key)) {
            QString parent = top;
            QString walked;
            bool hidden = false;
            for (const QString &part : key.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
                if (part.startsWith(QLatin1Char('.')))
                    hidden = true;  // .git 这类隐藏文件夹不导入
                walked = walked.isEmpty() ? part : walked + QLatin1Char('/') + part;
                if (!folderOf.contains(walked) && !hidden)
                    folderOf.insert(walked, ensureFolder(part, parent));
                parent = folderOf.value(walked);
            }
            if (hidden) {
                folderOf.insert(key, QString());  // 记下来，同一文件夹里的其他文件也跳过
                continue;
            }
        }
        const QString target = folderOf.value(key);
        if (target.isEmpty())
            continue;
        FileEntry entry;
        entry.path = path;
        entry.name = info.completeBaseName().isEmpty() ? info.fileName() : info.completeBaseName();
        entry.folder = target;
        entries.append(entry);
        known.insert(path);
    }
    const int added = int(entries.size());
    if (!entries.isEmpty())
        m_store->addMany(entries);
    m_collapsed.remove(folder);
    return added;
}

void FilePanel::contextMenuEvent(QContextMenuEvent *event)
{
    if (!m_selecting) {  // 点在文件上：文件的菜单
        for (QWidget *widget = childAt(event->pos()); widget && widget != this; widget = widget->parentWidget()) {
            if (widget->property("fileId").isValid() && widget->property("dropFolder").isValid()) {
                showFileMenu(widget->property("fileId").toString(), event->globalPos());
                return;
            }
        }
    }
    // 在哪个文件夹上点的：往上找带 dropFolder 的(文件夹标题、文件行都有)
    QString folder;
    for (QWidget *widget = childAt(event->pos()); widget && widget != this; widget = widget->parentWidget()) {
        if (widget->property("dropFolder").isValid() && !widget->property("dropExternalOnly").toBool()) {
            folder = widget->property("dropFolder").toString();
            break;
        }
    }
    QMenu menu(this);
#ifdef Q_OS_MACOS
    connect(menu.addAction(tr("添加文件或文件夹…")), &QAction::triggered, this, [this, folder] { addFilesOrFolders(folder); });
#else
    connect(menu.addAction(tr("添加文件…")), &QAction::triggered, this, [this, folder] { addFile(folder); });
    connect(menu.addAction(tr("添加文件夹…")), &QAction::triggered, this, [this, folder] { addLocalFolder(folder); });
#endif
    connect(menu.addAction(tr("从在线位置添加…")), &QAction::triggered, this, [this, folder] { openRemote(folder); });
    menu.addSeparator();
    connect(menu.addAction(folder.isEmpty() ? tr("新建文件夹…") : tr("新建子文件夹…")), &QAction::triggered, this,
            [this, folder] { newFolder(folder); });
    if (m_store->count() > 0) {
        menu.addSeparator();
        QAction *select = menu.addAction(m_selecting ? tr("退出多选") : tr("多选…"));
        select->setObjectName(QStringLiteral("selectFiles"));
        connect(select, &QAction::triggered, this, [this] { setSelecting(!m_selecting); });
    }
    menu.exec(event->globalPos());
}

void FilePanel::newFolder(const QString &parent)
{
    bool ok = false;
    const QString prompt = parent.isEmpty()
                               ? tr("文件夹名字(只是文件区里的分类，不会在电脑上建文件夹)：")
                               : tr("在「%1」里新建文件夹，名字：").arg(FileStore::folderName(parent));
    const QString name = QInputDialog::getText(this, tr("新建文件夹"), prompt, QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (name.contains(QLatin1Char('/'))) {
        QMessageBox::warning(this, tr("未新建"), tr("文件夹名字里不能有 /"));
        return;
    }
    if (m_store->addFolder(name, parent).isEmpty()) {
        QMessageBox::warning(this, tr("未新建"), tr("这里已经有文件夹「%1」了").arg(name));
        return;
    }
    m_collapsed.remove(parent);  // 在折叠着的文件夹里建了子文件夹：展开，让人看到
}

void FilePanel::renameFolder(const QString &folder)
{
    bool ok = false;
    const QString oldName = FileStore::folderName(folder);
    const QString name = QInputDialog::getText(this, tr("重命名文件夹"), tr("新名称："), QLineEdit::Normal, oldName, &ok).trimmed();
    if (!ok || name.isEmpty() || name == oldName)
        return;
    if (name.contains(QLatin1Char('/'))) {
        QMessageBox::warning(this, tr("未重命名"), tr("文件夹名字里不能有 /"));
        return;
    }
    if (!m_store->renameFolder(folder, name)) {
        QMessageBox::warning(this, tr("未重命名"), tr("这里已经有文件夹「%1」了").arg(name));
        return;
    }
    const QString parent = FileStore::folderParent(folder);
    if (m_collapsed.remove(folder))  // 折叠状态跟着新名字走
        m_collapsed.insert(parent.isEmpty() ? name : parent + QLatin1Char('/') + name);
}

void FilePanel::removeFolder(const QString &folder)
{
    const QString parent = FileStore::folderParent(folder);
    const QString where = parent.isEmpty() ? tr("「未分类」") : tr("上一层「%1」").arg(FileStore::folderName(parent));
    const QString question = tr("删除文件夹「%1」？\n其中的文件和子文件夹不会删除，将移至%2")
                                 .arg(FileStore::folderName(folder), parent.isEmpty() ? tr("最外面(文件放进「未分类」)") : where);
    if (QMessageBox::question(this, tr("删除文件夹"), question) == QMessageBox::Yes)
        m_store->removeFolder(folder);
}

// 断开在线文件夹：文件夹(连同子文件夹)和里面的在线文件从文件区去掉，下载到本机的副本一起删，云端不动。
// 用户自己放进去的本机文件留着(挪到外面)
void FilePanel::disconnectRemoteFolder(const QString &folder)
{
    const QString prefix = folder + QLatin1Char('/');
    QStringList onlineIds;
    QStringList caches;
    int saved = 0;
    int modified = 0;
    int local = 0;
    for (int i = 0; i < m_store->count(); ++i) {
        const FileEntry &entry = m_store->at(i);
        if (entry.folder != folder && !entry.folder.startsWith(prefix))
            continue;
        if (entry.remote.isEmpty()) {
            ++local;
            continue;
        }
        onlineIds.append(entry.id);
        const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
        if (!cache.isEmpty() && QFileInfo(entry.path).isFile()
            && QFileInfo(entry.path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath()) {
            caches.append(cache);
            ++saved;
            if (entry.remoteGone || entry.localCopyModified())
                ++modified;
        }
    }
    QString text = tr("断开在线文件夹「%1」？\n文件夹及其中 %n 个在线文件将从文件区移除，云端文件不受影响。", nullptr,
                      int(onlineIds.size()))
                       .arg(FileStore::folderName(folder));
    if (saved > 0)
        text += QLatin1Char('\n') + tr("已保存到本机的 %n 个副本将一并删除。", nullptr, saved);
    if (modified > 0)
        text += QLatin1Char('\n') + tr("其中 %n 个本机副本有修改且未上传，修改将丢失。", nullptr, modified);
    if (local > 0)
        text += QLatin1Char('\n') + tr("文件夹中的 %n 个本机文件将保留，移至外层。", nullptr, local);
    QMessageBox box(QMessageBox::Question, tr("断开在线文件夹"), text, QMessageBox::Cancel, this);
    QPushButton *confirm = box.addButton(tr("断开"), QMessageBox::AcceptRole);
    confirm->setProperty("role", "danger");
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != confirm)
        return;

    if (m_folderSaving.contains(folder))
        m_folderSaving[folder].cancelled = true;
    QStringList nested;
    for (const QString &f : m_store->folders())
        if (f == folder || f.startsWith(prefix))
            nested.append(f);
    std::sort(nested.begin(), nested.end(), [](const QString &a, const QString &b) {
        return FileStore::folderDepth(a) > FileStore::folderDepth(b);
    });
    {
        const QSignalBlocker blocker(m_store);
        m_store->removeFiles(onlineIds);
        for (const QString &f : std::as_const(nested)) {
            m_store->setFolderRemote(f, QString());
            m_store->removeFolder(f);  // 剩下的本机文件逐层挪到外面
            m_lastRefresh.remove(f);
            m_collapsed.remove(f);
        }
    }
    emit m_store->changed();
    for (const QString &cache : std::as_const(caches)) {
        bool stillUsed = false;  // 别处(另一个在线文件夹)还指着同一个副本就不删
        for (int i = 0; i < m_store->count() && !stillUsed; ++i)
            stillUsed = QFileInfo(m_store->at(i).path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
        if (!stillUsed)
            QFile::remove(cache);
    }
}

void FilePanel::edit(const QString &id, const QString &newPath, const QString &newFolder)
{
    const int index = m_store->indexOf(id);
    FileEntry entry = index >= 0 ? m_store->at(index) : FileEntry();
    if (index < 0)
        entry.folder = newFolder;
    if (!newPath.isEmpty()) {
        entry.path = newPath;
        entry.name = QFileInfo(newPath).completeBaseName();  // 默认用文件名(不带扩展名)当名字
    }

    QDialog dialog(this);
    dialog.setWindowTitle(index >= 0 ? tr("修改文件") : tr("添加文件"));

    auto *name = new QLineEdit(entry.name, &dialog);
    name->setPlaceholderText(tr("例如 固件"));
    // 文件夹：可编辑的下拉框，选已有的，或者打一个新名字就是新文件夹
    auto *folder = new QComboBox(&dialog);
    folder->setEditable(true);
    folder->setInsertPolicy(QComboBox::NoInsert);
    for (const QString &existing : m_store->folders()) {
        if (!existing.isEmpty())
            folder->addItem(existing);
    }
    folder->setCurrentText(entry.folder);
    folder->lineEdit()->setPlaceholderText(tr("可以不填；选一个，或者打个新名字"));
    auto *tags = new QLineEdit(entry.tags.join(QStringLiteral(", ")), &dialog);
    tags->setPlaceholderText(tr("可选；例如 0x1234, Flash(以逗号或空格分隔)"));
    tags->setToolTip(tr("流程的「传输文件」步骤可按标签查找文件。\n"
                        "例如按 CRC 为固件设置标签，流程中用变量指定目标 CRC，修改变量即可切换要传输的固件"));
    auto *path = new QLineEdit(entry.path, &dialog);
    path->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    path->setMinimumWidth(360);
    auto *browse = new QPushButton(tr("浏览…"), &dialog);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const QString chosen = QFileDialog::getOpenFileName(&dialog, tr("选择文件"), QFileInfo(path->text()).absolutePath());
        if (!chosen.isEmpty())
            path->setText(chosen);
    });
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(path, 1);
    pathRow->addWidget(browse);

    auto *info = new QLabel(&dialog);
    info->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *tagError = new QLabel(&dialog);
    tagError->setProperty("role", "hintError");
    tagError->setWordWrap(true);

    // 路径一改就重新看文件在不在；标签一改就看有没有打在别的文件上。有问题就不让确定
    auto refresh = [&] {
        FileEntry probe;
        probe.path = path->text().trimmed();
        bool missing = false;
        info->setText(probe.path.isEmpty() ? tr("选择文件") : fileInfoText(probe, &missing));
        missing = missing || probe.path.isEmpty();
        info->setProperty("role", missing ? "hintError" : "commandContent");
        Theme::repolish(info);

        // 同一个标签只能打在一个文件上，不然流程按标签找时不知道传哪个
        QStringList taken;
        for (const QString &tag : FileStore::parseTags(tags->text())) {
            const int owner = m_store->tagOwner(tag, entry.id);
            if (owner >= 0)
                taken.append(tr("「%1」已经打在「%2」上了").arg(tag, m_store->at(owner).name));
        }
        tagError->setText(taken.join('\n') + (taken.isEmpty() ? QString() : tr("\n同一个标签只能打在一个文件上，先把那边的去掉")));
        tagError->setVisible(!taken.isEmpty());
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!missing && taken.isEmpty());
    };
    connect(path, &QLineEdit::textChanged, &dialog, refresh);
    connect(tags, &QLineEdit::textChanged, &dialog, refresh);
    refresh();

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("名称"), name);
    form->addRow(tr("文件夹"), folder);
    form->addRow(tr("标签"), tags);
    form->addRow(QString(), tagError);
    form->addRow(tr("文件"), pathRow);
    form->addRow(QString(), info);
    form->addRow(buttons);
    form->setSizeConstraint(QLayout::SetFixedSize);

    if (dialog.exec() != QDialog::Accepted)
        return;
    entry.path = path->text().trimmed();
    entry.name = name->text().trimmed().isEmpty() ? QFileInfo(entry.path).fileName() : name->text().trimmed();
    entry.tags = FileStore::parseTags(tags->text());
    entry.folder = folder->currentText().trimmed();
    if (index >= 0)
        m_store->update(index, entry);
    else
        m_store->add(entry);
}

void FilePanel::openRemote(const QString &folder)
{
    RemoteBrowserDialog dialog(m_remote, m_store, folder, this);
    // 「添加文件夹」由文件区在后台读：窗口开着时显示进度，关掉也不停
    dialog.setFolderSyncStarter([this](const QString &target) { return refreshRemoteFolder(target, true); });
    dialog.exec();
}

void FilePanel::setSyncNote(const QString &folder, const QString &note, const QString &error)
{
    if (note.isEmpty())
        m_syncNotes.remove(folder);
    else
        m_syncNotes.insert(folder, note);
    if (error.isEmpty())
        m_syncErrors.remove(folder);
    else
        m_syncErrors.insert(folder, error);
    if (auto *header = static_cast<FolderHeaderButton *>(m_folderHeaders.value(folder).data())) {
        const QString base = header->property("baseText").toString();
        header->setFullText(note.isEmpty() ? base : base + QStringLiteral("  · ") + note);
        header->setProperty("syncError", !error.isEmpty());
        if (!error.isEmpty())
            header->setToolTip(tr("在线文件夹读取失败：%1\n可在 ⋯ 菜单中单击「刷新」重试").arg(error));
        Theme::repolish(header);
    }
}

RemoteFolderSync *FilePanel::refreshRemoteFolder(const QString &folder, bool manual)
{
    const RemoteRef ref = RemoteRef::parse(m_store->folderRemote(folder));
    if (!ref.isValid() || m_syncingFolders.contains(folder))
        return nullptr;
    constexpr qint64 kFreshMs = 30000;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!manual && m_lastRefresh.contains(folder) && now - m_lastRefresh.value(folder) < kFreshMs)
        return nullptr;
    QString error;
    // 挂在文件区上(不是「在线位置」窗口)：关掉窗口也接着读
    RemoteFolderSync *sync = RemoteFolderSync::create(m_remote, ref, m_store, folder, this, &error, true);
    if (!sync) {
        if (manual)
            QMessageBox::warning(this, tr("无法读取"), error);
        else
            setSyncNote(folder, tr("无法读取"));
        return nullptr;
    }
    m_syncingFolders.insert(folder);
    const QStringList foldersBefore = m_store->folders();
    setSyncNote(folder, tr("正在读取…"));
    connect(sync, &RemoteFolderSync::done, this,
            [this, sync, folder, manual, foldersBefore](int added, const QString &error, bool truncated) {
        m_syncingFolders.remove(folder);
        m_lastRefresh.insert(folder, QDateTime::currentMSecsSinceEpoch());
        // 新出现的子文件夹先折叠：展开时才去读它(一次读完整棵树又慢又卡)
        bool collapsedAny = false;
        for (const QString &f : m_store->folders()) {
            if (f.startsWith(folder + QLatin1Char('/')) && !foldersBefore.contains(f) && !m_collapsed.contains(f)) {
                m_collapsed.insert(f);
                collapsedAny = true;
            }
        }
        if (collapsedAny) {
            QSettings().setValue("files/collapsedFolders", QStringList(m_collapsed.cbegin(), m_collapsed.cend()));
            if (isVisible())
                rebuild();
            else
                m_dirty = true;
        }
        // 读完是空的：文件区没变不会重建，标题上补个 0(读之前不写数)
        if (auto *header = m_folderHeaders.value(folder).data(); header && header->property("countUnknown").toBool()) {
            if (isVisible())
                rebuild();
            else
                m_dirty = true;
        }
        const int removed = sync->removed();
        if (!error.isEmpty()) {
            // 一直留着(不像别的提示几秒后消失)，直到下次读成功；悬停看原因
            setSyncNote(folder, tr("无法连接"), error);
            if (manual)
                QMessageBox::warning(this, tr("读取失败"), tr("在线文件夹「%1」读取失败：\n%2").arg(FileStore::folderName(folder), error));
        } else if (truncated) {
            setSyncNote(folder, tr("文件过多，仅显示前 %1 个").arg(RemoteFolderSync::kMaxFiles));
        } else if (sync->kept() > 0) {
            setSyncNote(folder, tr("%n 个文件云端已删除，本机副本有修改，已保留", nullptr, sync->kept()));
        } else if (added > 0 || removed > 0) {
            setSyncNote(folder, removed > 0 ? tr("新增 %1 个，移除 %2 个").arg(added).arg(removed)
                                            : tr("新增 %n 个文件", nullptr, added));
        } else {
            setSyncNote(folder, manual ? tr("已是最新") : QString());
        }
        if (error.isEmpty()) {
            QTimer::singleShot(4000, this, [this, folder] {
                if (!m_syncingFolders.contains(folder) && !m_syncErrors.contains(folder))
                    setSyncNote(folder, QString());
            });
        }
    });
    sync->start();
    return sync;
}

void FilePanel::updateFromRemote(const QString &id, std::function<void(const QString &)> done)
{
    // done 为空：单个文件，出错弹窗；不为空(整个文件夹保存)：不弹窗，结果交给 done
    auto fail = [this, done](const QString &error) {
        if (done)
            done(error);
        else
            QMessageBox::warning(this, tr("无法保存到本机"), error);
    };
    const int index = m_store->indexOf(id);
    if (index < 0 || m_updating.contains(id)) {
        if (done)
            done(QString());
        return;
    }
    const RemoteRef ref = RemoteRef::parse(m_store->at(index).remote);
    const auto connection = m_remote->find(ref.connectionId);
    if (!connection) {
        fail(tr("此文件所属的在线位置连接已删除。"));
        return;
    }
    RemoteFs *fs = RemoteFs::create(*connection, m_remote->password(connection->id), this);
    if (!fs) {
        fail(tr("暂不支持「%1」类型的连接").arg(RemoteConnectionDialog::kindLabel(connection->kind)));
        return;
    }
    connect(fs, &RemoteFs::credentialsChanged, this,
            [this, id = connection->id](const QString &secret) { m_remote->updatePassword(id, secret); });
    m_updating.insert(id);
    m_store->setProgress(id, {});
    m_speed.remove(id);
    rebuild();
    // 进度信号很密，又可能一停几秒(网络、磁盘)：信号只记下最新进度，显示由定时器每 250 ms 刷新一次。
    // 停顿时速度如实往下掉，不会停在最后一个值上像是卡住了；速度平滑一下，不会一跳一跳
    connect(fs, &RemoteFs::downloadProgress, this, [this, id](const QString &, qint64 received, qint64 total) {
        SpeedSample &sample = m_speed[id];
        if (!sample.timer.isValid()) {
            sample.timer.start();
            sample.bytes = received;
        }
        sample.received = received;
        sample.total = total;
    });
    auto *ticker = new QTimer(fs);
    ticker->setInterval(250);
    connect(ticker, &QTimer::timeout, this, [this, id] {
        const auto it = m_speed.find(id);
        if (it == m_speed.end() || it->received < 0)
            return;
        SpeedSample &sample = *it;
        const qint64 now = sample.timer.elapsed();
        const qint64 span = now - sample.lastUpdate;
        if (span <= 0)
            return;
        FileStore::Progress progress = m_store->progress(id);
        const double instant = double(sample.received - sample.bytes) * 1000.0 / double(span);
        progress.speed = sample.lastUpdate > 0 && progress.speed > 0 ? progress.speed * 0.7 + instant * 0.3 : instant;
        sample.lastUpdate = now;
        sample.bytes = sample.received;
        progress.received = sample.received;
        progress.total = sample.total;
        m_store->setProgress(id, progress);
    });
    ticker->start();
    // 看门狗：30 秒没收到数据(在线位置关了、网断了)就不等了，报错结束。
    // SMB 这类在后台线程里读的，连接断了可能一直卡住不回来，所以不靠它自己报错
    auto *watchdog = new QTimer(fs);
    watchdog->setSingleShot(true);
    watchdog->setInterval(kDownloadStallMs);
    connect(fs, &RemoteFs::downloadProgress, watchdog, qOverload<>(&QTimer::start));
    connect(watchdog, &QTimer::timeout, fs, [fs] {
        fs->cancel();
        emit fs->downloaded(QString(), QString(),
                            tr("连接中断：%1 秒内没有收到数据，在线位置可能已关闭或网络已断开").arg(kDownloadStallMs / 1000));
    });
    watchdog->start();
    connect(fs, &RemoteFs::downloaded, this, [this, fs, id, done](const QString &, const QString &localFile, const QString &error) {
        disconnect(fs, &RemoteFs::downloaded, this, nullptr);  // 看门狗报过了，后台线程迟到的结果不再处理
        fs->deleteLater();
        m_updating.remove(id);
        m_speed.remove(id);
        m_store->clearProgress(id);
        const int at = m_store->indexOf(id);
        if (error.isEmpty() && at >= 0) {
            FileEntry entry = m_store->at(at);
            entry.path = localFile;
            entry.markSaved();
            entry.remoteGone = false;
            m_store->update(at, entry);  // 发 changed，列表重新读大小、CRC
        } else {
            rebuild();
        }
        if (done)
            done(error);
        else if (!error.isEmpty())
            QMessageBox::warning(this, tr("无法保存到本机"), tr("下载失败：%1").arg(error));
    });
    fs->download(ref.path, RemoteConnectionStore::cachePath(ref));
}

// 文件夹(连同子文件夹)里的在线文件：编号、其中已保存到本机的
FilePanel::FolderSaveState FilePanel::folderSaveState(const QString &folder) const
{
    FolderSaveState state;
    const QString prefix = folder + QLatin1Char('/');
    for (int i = 0; i < m_store->count(); ++i) {
        const FileEntry &entry = m_store->at(i);
        if (entry.remote.isEmpty() || entry.remoteGone || (entry.folder != folder && !entry.folder.startsWith(prefix)))
            continue;
        ++state.online;
        if (QFileInfo(entry.path).isFile())
            ++state.saved;
        else
            state.unsaved.append(entry.id);
    }
    return state;
}

void FilePanel::saveFolderLocally(const QString &folder)
{
    if (m_folderSaving.contains(folder)) {  // 正在保存：再点一下停下(当前这个文件下完)
        m_folderSaving[folder].cancelled = true;
        setSyncNote(folder, tr("正在停止…"));
        return;
    }
    const RemoteRef ref = RemoteRef::parse(m_store->folderRemote(folder));
    if (!ref.isValid())
        return;
    QString error;
    // 先把整个文件夹(连同子文件夹)读一遍：子文件夹平时展开才读，里面的文件可能还不在文件区
    RemoteFolderSync *sync = RemoteFolderSync::create(m_remote, ref, m_store, folder, this, &error);
    if (!sync) {
        QMessageBox::warning(this, tr("无法保存到本机"), error);
        return;
    }
    m_folderSaving.insert(folder, {});
    setSyncNote(folder, tr("正在读取文件夹…"));
    rebuild();
    connect(sync, &RemoteFolderSync::progress, this, [this, folder](int, int files) {
        setSyncNote(folder, tr("正在读取文件夹… 已找到 %n 个文件", nullptr, files));
    });
    connect(sync, &RemoteFolderSync::done, this, [this, folder](int, const QString &error, bool truncated) {
        FolderSaveJob &job = m_folderSaving[folder];
        job.queue = folderSaveState(folder).unsaved;
        job.total = int(job.queue.size());
        if (!error.isEmpty())
            job.errors.append(error);
        if (truncated)
            job.errors.append(tr("文件超过 %1 个，其余未读取").arg(RemoteFolderSync::kMaxFiles));
        saveNextInFolder(folder);
    });
    sync->start();
}

void FilePanel::saveNextInFolder(const QString &folder)
{
    FolderSaveJob &job = m_folderSaving[folder];
    if (job.cancelled || job.queue.isEmpty()) {
        const FolderSaveJob finished = m_folderSaving.take(folder);
        const int saved = finished.total - int(finished.queue.size()) - finished.failed;
        setSyncNote(folder, finished.cancelled ? tr("已停止，保存了 %n 个文件", nullptr, saved)
                            : finished.failed > 0 ? tr("已保存 %1 个，%2 个失败").arg(saved).arg(finished.failed)
                                                  : tr("已全部保存到本机"));
        QTimer::singleShot(6000, this, [this, folder] {
            if (!m_folderSaving.contains(folder) && !m_syncingFolders.contains(folder))
                setSyncNote(folder, QString());
        });
        if (isVisible())
            rebuild();
        else
            m_dirty = true;
        if (!finished.errors.isEmpty())
            QMessageBox::warning(this, tr("部分文件未保存"),
                                 tr("文件夹「%1」中有文件未能保存到本机：\n%2")
                                     .arg(FileStore::folderName(folder), finished.errors.mid(0, 5).join(QLatin1Char('\n'))));
        return;
    }
    const QString id = job.queue.first();
    setSyncNote(folder, tr("正在保存到本机… %1 / %2").arg(job.total - job.queue.size() + 1).arg(job.total));
    updateFromRemote(id, [this, folder, id](const QString &error) {
        if (!m_folderSaving.contains(folder))
            return;
        FolderSaveJob &current = m_folderSaving[folder];
        current.queue.removeOne(id);
        if (!error.isEmpty()) {
            ++current.failed;
            const int index = m_store->indexOf(id);
            current.errors.append(QStringLiteral("%1：%2").arg(index >= 0 ? m_store->at(index).name : id, error));
        }
        // 下一个放到事件循环里：别在下载对象的信号里接着开新的
        QTimer::singleShot(0, this, [this, folder] {
            if (m_folderSaving.contains(folder))
                saveNextInFolder(folder);
        });
    });
}

// 释放整个文件夹的本机副本：只删缓存目录里下载的，文件区里还是在线文件
void FilePanel::releaseFolderLocally(const QString &folder)
{
    const FolderSaveState state = folderSaveState(folder);
    if (state.saved == 0)
        return;
    if (QMessageBox::question(this, tr("释放本机副本"),
                              tr("释放文件夹「%1」中 %2 个文件的本机副本？\n在线文件保留，视频仍可在线播放")
                                  .arg(FileStore::folderName(folder)).arg(state.saved))
        != QMessageBox::Yes)
        return;
    const QString prefix = folder + QLatin1Char('/');
    int failed = 0;
    {
        const QSignalBlocker blocker(m_store);  // 一个个 update 不各发一次 changed，最后统一发
        for (int i = 0; i < m_store->count(); ++i) {
            const FileEntry entry = m_store->at(i);
            if (entry.remote.isEmpty() || entry.remoteGone || (entry.folder != folder && !entry.folder.startsWith(prefix)))
                continue;  // 云端已删除、本机改过的不动：释放就没了
            const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
            if (!QFileInfo(entry.path).isFile() || QFileInfo(entry.path).absoluteFilePath() != QFileInfo(cache).absoluteFilePath())
                continue;  // 没保存的、关联的是用户自己文件的不动
            if (QFile::remove(cache)) {
                FileEntry released = entry;
                released.savedAt = 0;
                m_store->update(i, released);
            }
            else
                ++failed;
        }
    }
    emit m_store->changed();  // 每行换回云图标、文件控件跟着更新
    if (failed > 0)
        QMessageBox::warning(this, tr("释放本机副本"), tr("%n 个文件无法删除", nullptr, failed));
}

// 「正在保存到本机… 45%(12.3 MB / 27.1 MB)」：还没收到进度、不知道总大小时少写一点
QString FilePanel::savingText(const QString &id) const
{
    return m_store->progressText(id);
}

// 释放本机副本：删掉下载到缓存里的文件，文件区里还是在线文件。只删缓存目录里的(路径是用户自己的文件不删)
void FilePanel::releaseLocalCopy(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    const RemoteRef ref = RemoteRef::parse(entry.remote);
    if (!ref.isValid())
        return;
    const QString cache = RemoteConnectionStore::cachePath(ref);
    if (QFileInfo(entry.path).absoluteFilePath() != QFileInfo(cache).absoluteFilePath()) {
        QMessageBox::information(this, tr("释放本机副本"),
                                 tr("「%1」关联的是本机上的其他文件(%2)，不是下载的副本，未删除").arg(entry.name, entry.path));
        return;
    }
    if (QFileInfo::exists(cache) && !QFile::remove(cache)) {
        QMessageBox::warning(this, tr("释放本机副本"), tr("无法删除本机副本：%1").arg(cache));
        return;
    }
    FileEntry released = entry;
    released.savedAt = 0;
    m_store->update(index, released);  // 发 changed：这一行换回云图标、「尚未下载到本机」
}

// 云端已删除、本机改过的文件传回云端原来的位置，又变回普通的在线文件(已保存到本机)
void FilePanel::uploadBack(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0 || m_updating.contains(id))
        return;
    const FileEntry entry = m_store->at(index);
    const RemoteRef ref = RemoteRef::parse(entry.remote);
    const auto connection = m_remote->find(ref.connectionId);
    if (!connection) {
        QMessageBox::warning(this, tr("无法上传"), tr("此文件所属的在线位置连接已删除。"));
        return;
    }
    RemoteFs *fs = RemoteFs::create(*connection, m_remote->password(connection->id), this);
    if (!fs) {
        QMessageBox::warning(this, tr("无法上传"),
                             tr("暂不支持「%1」类型的连接").arg(RemoteConnectionDialog::kindLabel(connection->kind)));
        return;
    }
    connect(fs, &RemoteFs::credentialsChanged, m_remote,
            [this, cid = connection->id](const QString &secret) { m_remote->updatePassword(cid, secret); });
    m_updating.insert(id);
    rebuild();
    connect(fs, &RemoteFs::uploaded, this, [this, fs, id](const QString &, const QString &error) {
        fs->deleteLater();
        m_updating.remove(id);
        const int at = m_store->indexOf(id);
        if (error.isEmpty() && at >= 0) {
            FileEntry done = m_store->at(at);
            done.remoteGone = false;
            done.markSaved();
            m_store->update(at, done);
        } else {
            rebuild();
        }
        if (!error.isEmpty())
            QMessageBox::warning(this, tr("无法上传"), tr("上传失败：%1").arg(error));
    });
    fs->upload(entry.path, ref.path);
}

void FilePanel::remove(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    // 云端已删除的：本机副本是软件下载的(在缓存目录里)，移除就连它一起删，不然没人管了
    const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
    const bool dropCache = entry.remoteGone && !cache.isEmpty()
                           && QFileInfo(entry.path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
    const auto answer = QMessageBox::question(
        this, tr("移除文件"),
        dropCache ? tr("从文件区移除「%1」？\n此文件已在云端删除，本机副本(包括修改)将一并删除").arg(entry.name)
                  : tr("从文件区移除「%1」？电脑上的文件不会删").arg(entry.name));
    if (answer != QMessageBox::Yes)
        return;
    m_store->remove(index);
    if (dropCache)
        QFile::remove(cache);
}

void FilePanel::findInFolder()
{
    const QString folder = QFileDialog::getExistingDirectory(this, tr("选择查找目录"), QDir::homePath());
    if (folder.isEmpty())
        return;
    QApplication::setOverrideCursor(Qt::WaitCursor);  // 文件夹大的话要翻一会儿
    const FileStore::Relink result = m_store->findMissingIn(folder);
    QApplication::restoreOverrideCursor();

    for (const auto &[index, path] : result.found) {
        FileEntry entry = m_store->at(index);
        entry.path = path;
        m_store->update(index, entry);
    }
    QStringList parts;
    parts.append(tr("找回了 %1 个文件。").arg(result.found.size()));
    auto names = [this](const QList<int> &indexes) {
        QStringList lines;
        for (int index : indexes)
            lines.append(tr("「%1」 %2").arg(m_store->at(index).name, m_store->at(index).fileName()));
        return lines.join('\n');
    };
    if (!result.ambiguous.isEmpty())
        parts.append(tr("这些有好几个同名的文件，分不出该用哪个，点它旁边的 ⚙ 自己选：\n%1").arg(names(result.ambiguous)));
    if (!result.notFound.isEmpty())
        parts.append(tr("这些在这个文件夹里没找到，可以换个文件夹再找，或者点 ⚙ 自己选：\n%1").arg(names(result.notFound)));
    if (result.stopped)
        parts.append(tr("文件夹里的文件太多，翻到一部分就停了，可以选小一点的文件夹再找一次"));
    QMessageBox::information(this, tr("在文件夹中查找"), parts.join(QStringLiteral("\n\n")));
}

void FilePanel::setSelecting(bool on)
{
    if (m_selecting == on)
        return;
    m_selecting = on;
    if (!on)
        m_selected.clear();
    m_normalBar->setVisible(!on);
    m_selectBar->setVisible(on);
    rebuild();  // 每行换成带勾的样子(或者换回来)
}

void FilePanel::toggleSelected(const QString &id)
{
    if (m_selected.contains(id))
        m_selected.remove(id);
    else
        m_selected.insert(id);
    refreshSelection();
}

void FilePanel::refreshSelection()
{
    // 只改颜色和勾，不重建列表(重建会闪、滚动位置会跳)
    for (QFrame *row : m_scroll->widget()->findChildren<QFrame *>()) {
        const QString id = row->property("fileId").toString();
        if (id.isEmpty())
            continue;
        const bool selected = m_selecting && m_selected.contains(id);
        if (row->property("selected").toBool() != selected) {
            row->setProperty("selected", selected);
            Theme::repolish(row);
        }
        if (auto *check = row->findChild<QCheckBox *>(QStringLiteral("fileCheck")))
            check->setChecked(selected);
    }
    const int count = int(m_selected.size());
    const bool all = count > 0 && count == m_store->count();
    m_selectAll->setText(all ? tr("全不选") : tr("全选"));
    m_moveSelected->setEnabled(count > 0);
    m_deleteSelected->setEnabled(count > 0);
    m_deleteSelected->setText(all ? tr("全部删除") : count > 0 ? tr("删除 %1 个").arg(count) : tr("删除"));
}

void FilePanel::moveSelected()
{
    if (m_selected.isEmpty())
        return;
    QMenu menu(this);
    QStringList folders = m_store->folders();
    folders.removeAll(QString());
    for (const QString &folder : std::as_const(folders)) {
        const QString shown = QString(FileStore::folderDepth(folder) * 2, QLatin1Char(' ')) + FileStore::folderName(folder);
        menu.addAction(shown)->setData(folder);
    }
    if (!folders.isEmpty())
        menu.addSeparator();
    menu.addAction(tr("未分类"))->setData(QString());
    menu.addAction(tr("新建文件夹…"))->setData(QStringLiteral("\n"));  // 不会是文件夹名字的特殊值
    QAction *chosen = menu.exec(m_moveSelected->mapToGlobal(QPoint(0, m_moveSelected->height())));
    if (!chosen)
        return;
    QString target = chosen->data().toString();
    if (target == QLatin1String("\n")) {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("新建文件夹"), tr("文件夹名称："), QLineEdit::Normal,
                                                   QString(), &ok);
        if (!ok)
            return;
        target = m_store->addFolder(name.trimmed());
        if (target.isEmpty()) {
            QMessageBox::warning(this, tr("未新建"), tr("名字不能是空的、不能带 /，也不能跟已有的文件夹重名"));
            return;
        }
    }
    for (const QString &id : QStringList(m_selected.cbegin(), m_selected.cend()))
        m_store->moveToFolder(id, target);
}

void FilePanel::deleteSelected()
{
    if (m_selected.isEmpty())
        return;
    const bool all = int(m_selected.size()) == m_store->count();
    const QString question =
        all ? tr("从文件区移除全部 %1 个文件，文件夹也一起清掉？电脑上的文件不会删").arg(m_store->count())
            : tr("从文件区移除选中的 %1 个文件？电脑上的文件不会删").arg(m_selected.size());
    if (QMessageBox::question(this, all ? tr("全部删除") : tr("移除文件"), question) != QMessageBox::Yes)
        return;
    if (all)
        m_store->clear();
    else
        m_store->removeFiles(QStringList(m_selected.cbegin(), m_selected.cend()));
    m_selected.clear();
    refreshSelection();
}
