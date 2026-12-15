#include "ui/filepanel.h"
#include "data/remotefileops.h"
#include "data/fileareaops.h"

#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDrag>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QFileSystemWatcher>
#include <QSettings>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <optional>
#include <utility>

#include "comm/remotefs.h"
#include "data/filestore.h"
#include "data/remoteconnections.h"
#include "data/remotefoldersync.h"
#include "ui/breadcrumb.h"
#include "ui/helptext.h"
#include "ui/localmediaserver.h"
#include "ui/remotebrowserdialog.h"
#include "ui/theme.h"
#include "ui/thumbnailcache.h"
#include "ui/transferoptionseditor.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif

namespace {

// 文件夹按完整路径匹配，不能把 A2 当成 A 的子目录。
bool inSelection(const QString &path, const QStringList &folders)
{
    for (const auto &folder : folders)
        if (path == folder || path.startsWith(folder + QLatin1Char('/')))
            return true;
    return false;
}


constexpr int kDownloadStallMs = 30000;  // 保存到本机时多久没收到数据算断了
constexpr int kDefaultThumb = 116;       // 侧边栏默认较窄，116px 可稳定排两列
constexpr char kFolderViews[] = "files/folderViews";
constexpr char kFileMime[] = "application/x-velix-file-id";
constexpr char kFolderMime[] = "application/x-velix-folder";

void setDropHighlight(QWidget *widget, bool on)
{
    if (!widget || widget->property("dropTarget").toBool() == on)
        return;
    widget->setProperty("dropTarget", on);
    Theme::repolish(widget);
}

}  // namespace

FilePanel::FilePanel(FileStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_remote(new RemoteConnectionStore(QString(), this))
    , m_ops(new RemoteFileOps(store, m_remote, this))
    , m_areaOps(new FileAreaOps(store, m_ops, this))
    , m_watcher(new QFileSystemWatcher(this))
    , m_syncTimer(new QTimer(this))
    , m_dirWatcher(new QFileSystemWatcher(this))
    , m_linkTimer(new QTimer(this))
    , m_up(new QToolButton(this))
    , m_path(new Breadcrumb(this))
    , m_folderSave(new QToolButton(this))
    , m_folderMore(new QToolButton(this))
    , m_folderMenu(new QMenu(m_folderMore))
    , m_search(new QLineEdit(this))
    , m_normalBar(new QWidget(this))
    , m_favorites(new QToolButton(this))
    , m_grid(new QToolButton(this))
    , m_list(new QToolButton(this))
    , m_hint(new QLabel(this))
    , m_items(new QListWidget(this))
    , m_status(new QLabel(this))
    , m_messageTimer(new QTimer(this))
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

    // 第一排导航栏：上一级、可点击路径面包屑、当前在线文件夹保存开关、当前文件夹操作菜单
    Theme::setButtonIcon(m_up, QStringLiteral("arrow-up"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    m_up->setToolTip(tr("上一级文件夹"));
    m_up->setAutoRaise(true);
    m_up->setAcceptDrops(true);
    m_up->installEventFilter(this);
    connect(m_up, &QToolButton::clicked, this, [this] { openFolder(FileStore::folderParent(m_folder)); });

    m_path->setAcceptDrops(true);
    m_path->installEventFilter(this);
    connect(m_path, &Breadcrumb::activated, this, [this](int depth) {
        const QStringList parts = m_folder.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        openFolder(parts.mid(0, depth).join(QLatin1Char('/')));
    });

    m_folderSave->setObjectName(QStringLiteral("saveFolderLocally"));
    m_folderSave->setAutoRaise(true);
    m_folderSave->setIconSize(QSize(14, 14));
    m_folderSave->hide();
    connect(m_folderSave, &QToolButton::clicked, this, [this] {
        if (m_folder.isEmpty())
            return;
        if (m_folderSave->property("saved").toBool())
            releaseFolderLocally(m_folder);
        else
            saveFolderLocally(m_folder);
    });

    m_folderMore->setObjectName(QStringLiteral("folderMoreButton"));
    m_folderMore->setProperty("role", "folderMore");
    m_folderMore->setAutoRaise(true);
    Theme::setButtonIcon(m_folderMore, QStringLiteral("more"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    m_folderMore->setToolTip(tr("文件区操作"));
    m_folderMore->setAccessibleName(tr("文件区操作"));
    m_folderMore->setPopupMode(QToolButton::InstantPopup);
    m_folderMore->setMenu(m_folderMenu);
    connect(m_folderMenu, &QMenu::aboutToShow, this, [this] {
        // clear() 会移除子菜单的入口，子菜单仍是菜单的子对象，重建前一起释放。
        for (QMenu *submenu : m_folderMenu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly))
            delete submenu;
        m_folderMenu->clear();
        fillAreaMenu(m_folderMenu, true);
    });

    auto *navRow = new QHBoxLayout;
    navRow->setContentsMargins(0, 0, 0, 0);
    navRow->setSpacing(4);
    navRow->addWidget(m_up);
    navRow->addWidget(m_path, 1);
    navRow->addWidget(m_folderSave);
    navRow->addWidget(m_folderMore);

    // 第二排工具栏：搜索 + 仅看收藏 / 方格 / 列表 + ＋(添加文件/文件夹) + ☁(在线位置)
    m_search->setPlaceholderText(tr("搜索名字、标签、文件夹"));
    m_search->setClearButtonEnabled(true);
    m_search->installEventFilter(this);
    connect(m_search, &QLineEdit::textChanged, this, [this] {
        refresh();
        if (!m_search->text().trimmed().isEmpty() && m_selecting)
            refreshSelection();
    });

    m_favorites->setObjectName(QStringLiteral("fileFavoritesToggle"));
    m_favorites->setCheckable(true);
    m_favorites->setAutoRaise(true);
    m_favorites->setToolTip(tr("仅显示收藏的文件"));
    m_favorites->setIconSize(QSize(14, 14));
    connect(m_favorites, &QToolButton::toggled, this, [this](bool on) {
        m_favoritesOnly = on;
        updateFavoritesIcon();
        refresh();
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &FilePanel::updateFavoritesIcon);
    updateFavoritesIcon();

    for (QToolButton *button : {m_grid, m_list}) {
        button->setCheckable(true);
        button->setAutoRaise(true);
    }
    m_grid->setObjectName(QStringLiteral("fileViewGrid"));
    m_list->setObjectName(QStringLiteral("fileViewList"));
    Theme::setButtonIcon(m_grid, QStringLiteral("view-grid"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    Theme::setButtonIcon(m_list, QStringLiteral("view-list"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    m_grid->setToolTip(tr("方格视图(按住 Ctrl 滚动滚轮调整大小)"));
    m_list->setToolTip(tr("列表视图"));
    connect(m_grid, &QToolButton::clicked, this, [this] { setView(View::Grid); });
    connect(m_list, &QToolButton::clicked, this, [this] { setView(View::List); });

    auto makeBoxButton = [this](const QString &icon, const QString &tip) {
        auto *button = new QToolButton(m_normalBar);
        button->setToolTip(tip);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setFixedHeight(m_search->sizeHint().height());
        Theme::setButtonIcon(button, icon, QStringLiteral("iconText"), 14, QStringLiteral("accent"));
        return button;
    };
    m_addButton = makeBoxButton(QStringLiteral("plus"), tr("添加电脑上的文件或文件夹(固件、配置文件……添加后终端和流程均可选用)"));
    m_addButton->setObjectName(QStringLiteral("addFiles"));
    m_addButton->setPopupMode(QToolButton::InstantPopup);
    auto *addMenu = new QMenu(m_addButton);
#ifdef Q_OS_MACOS
    connect(addMenu->addAction(tr("添加文件或文件夹…")), &QAction::triggered, this, [this] { addFilesOrFolders(m_folder); });
#else
    connect(addMenu->addAction(tr("添加文件…")), &QAction::triggered, this, [this] { addFile(m_folder); });
    connect(addMenu->addAction(tr("添加文件夹…")), &QAction::triggered, this, [this] { addLocalFolder(m_folder); });
#endif
    addMenu->addSeparator();
    QAction *linkAction = addMenu->addAction(tr("关联本机文件夹…"));
    linkAction->setObjectName(QStringLiteral("linkLocalFolder"));
    linkAction->setToolTip(tr("文件区中的文件夹跟随电脑上的目录：新增、删除的文件自动同步"));
    connect(linkAction, &QAction::triggered, this, [this] { linkLocalFolder(m_folder); });
    // 关联 / 在线文件夹里只能添加真实文件，不能再关联别的目录(三种文件不混放)
    connect(addMenu, &QMenu::aboutToShow, this, [this, linkAction] { linkAction->setVisible(!isSourceFolder(m_folder)); });
    m_addButton->setMenu(addMenu);
    m_remoteButton = makeBoxButton(QStringLiteral("cloud"), tr("在线位置：连接 WebDAV 等在线位置，将其中的文件添加到文件区"));
    m_remoteButton->setObjectName(QStringLiteral("remoteLocations"));
    connect(m_remoteButton, &QToolButton::clicked, this, [this] { openRemote(m_folder); });

    auto *normalLayout = new QHBoxLayout(m_normalBar);
    normalLayout->setContentsMargins(0, 0, 0, 0);
    normalLayout->setSpacing(4);
    normalLayout->addWidget(m_favorites);
    normalLayout->addWidget(m_grid);
    normalLayout->addWidget(m_list);
    normalLayout->addWidget(m_addButton);
    normalLayout->addWidget(m_remoteButton);

    auto *topRow = new QHBoxLayout;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(6);
    topRow->addWidget(m_search, 1);
    topRow->addWidget(m_normalBar);

    // 多选操作栏：全选 / 移动到… / 删除 / 完成
    m_selectBar = new QWidget(this);
    m_selectAll = new QPushButton(m_selectBar);
    m_selectAll->setObjectName(QStringLiteral("selectAllFiles"));
    connect(m_selectAll, &QPushButton::clicked, this, [this] {
        const QSignalBlocker blocker(m_items);
        if (m_items->selectedItems().size() == m_items->count())
            m_items->clearSelection();
        else
            m_items->selectAll();
        refreshSelection();
    });
    m_moveSelected = new QPushButton(tr("移动到…"), m_selectBar);
    m_moveSelected->setObjectName("moveSelectedFiles");
    m_moveSelected->setToolTip(tr("移动选中的文件和文件夹"));
    connect(m_moveSelected, &QPushButton::clicked, this, &FilePanel::moveSelected);
    m_checksumSelected = new QPushButton(tr("校验…"), m_selectBar);
    m_checksumSelected->setObjectName("checksumSelectedFiles");
    m_checksumSelected->setToolTip(tr("校验选中的文件和文件夹内的所有文件（含子文件夹）"));
    connect(m_checksumSelected, &QPushButton::clicked, this, &FilePanel::checksumSelected);
    m_deleteSelected = new QPushButton(m_selectBar);
    m_deleteSelected->setObjectName(QStringLiteral("deleteSelectedFiles"));
    m_deleteSelected->setProperty("role", "dangerButton");
    m_deleteSelected->setToolTip(tr("删除选中的文件和文件夹，确认前会说明影响范围"));
    connect(m_deleteSelected, &QPushButton::clicked, this, &FilePanel::deleteSelected);
    auto *done = new QPushButton(tr("完成"), m_selectBar);
    done->setProperty("role", "primary");
    connect(done, &QPushButton::clicked, this, [this] { setSelecting(false); });
    auto *selectLayout = new QHBoxLayout(m_selectBar);
    selectLayout->setContentsMargins(0, 0, 0, 0);
    selectLayout->addWidget(m_selectAll);
    selectLayout->addWidget(m_moveSelected);
    selectLayout->addWidget(m_checksumSelected);
    selectLayout->addWidget(m_deleteSelected, 1);
    selectLayout->addWidget(done);
    m_selectBar->hide();

    m_hint->setProperty("role", "hint");
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setAcceptDrops(true);
    m_hint->installEventFilter(this);
    m_hint->setText(tr("尚无文件\n\n单击右上角 ＋ 添加要发送给设备的文件(例如固件)或整个文件夹，也可直接将文件、文件夹拖入此处；右键可新建文件夹、多选。"
                       "传输方式在发送时或流程的「传输文件」步骤中设置。\n\n"
                       "此处仅记录文件位置，重新编译覆盖后发送的即为新文件。文件区属于本机，所有方案共用，导出方案时不包含文件区"));

    // 列表 / 方格区域：与工作台文件管理器共用 FileBrowserDelegate
    m_items->setObjectName(QStringLiteral("fileBrowserList"));
    m_items->setItemDelegate(new FileBrowserDelegate(m_items));
    m_items->setFrameShape(QFrame::NoFrame);
    m_items->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_items->setMouseTracking(true);
    m_items->viewport()->setAttribute(Qt::WA_Hover);
    m_items->viewport()->setAcceptDrops(true);
    m_items->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_items->setUniformItemSizes(true);
    m_items->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_items->setContextMenuPolicy(Qt::CustomContextMenu);
    m_items->viewport()->installEventFilter(this);
    m_items->installEventFilter(this);
    connect(m_items, &QListWidget::itemActivated, this, &FilePanel::activate);
    connect(m_items, &QListWidget::customContextMenuRequested, this, &FilePanel::showContextMenu);
    connect(m_items, &QListWidget::itemSelectionChanged, this, &FilePanel::refreshSelection);

    m_status->setProperty("role", "note");
    m_status->setWordWrap(false);
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_messageTimer->setSingleShot(true);
    connect(m_messageTimer, &QTimer::timeout, this, [this] {
        m_message.clear();
        updateStatus();
    });

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addLayout(navRow);
    layout->addLayout(topRow);
    layout->addWidget(m_selectBar);
    layout->addWidget(m_hint, 1);
    layout->addWidget(m_items, 1);
    layout->addWidget(m_status);

    // 保留旧版全局视图作为未设置目录的默认值。完整路径放在映射内，避免被 QSettings 拆成分组。
    const QSettings settings;
    m_defaultView = settings.value("files/view").toString() == QLatin1String("list") ? View::List : View::Grid;
    m_folderViews = settings.value(kFolderViews).toMap();
    const int sortBy = settings.value("files/sortBy", int(SortBy::Name)).toInt();
    if (sortBy >= int(SortBy::Name) && sortBy <= int(SortBy::Size))
        m_sortBy = SortBy(sortBy);
    m_sortDescending = settings.value("files/sortDescending", false).toBool();
    m_thumbSize = qBound(FileBrowserDelegate::kMinThumb, settings.value("files/thumbSize", kDefaultThumb).toInt(),
                         FileBrowserDelegate::kMaxThumb);

    m_refreshCooldown = new QTimer(this);
    m_refreshCooldown->setSingleShot(true);
    m_refreshCooldown->setInterval(50);
    connect(m_refreshCooldown, &QTimer::timeout, this, [this] {
        if (m_dirty && isVisible()) {
            refresh();
            m_refreshCooldown->start();
        }
    });
    m_watchCooldown = new QTimer(this);
    m_watchCooldown->setSingleShot(true);
    m_watchCooldown->setInterval(100);
    connect(m_watchCooldown, &QTimer::timeout, this, [this] {
        if (m_watchDirty) {
            m_watchDirty = false;
            updateWatchedCopies();
            updateLinkedWatches();
            m_watchCooldown->start();
        }
    });
    auto scheduleWatches = [this] {
        if (m_watchCooldown->isActive()) {
            m_watchDirty = true;
            return;
        }
        m_watchDirty = false;
        updateWatchedCopies();
        updateLinkedWatches();
        m_watchCooldown->start();
    };
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, &FilePanel::scheduleRefresh);
    connect(ThumbnailCache::instance(), &ThumbnailCache::ready, m_items->viewport(), [this] { m_items->viewport()->update(); });
    connect(m_store, &FileStore::listingChanged, this, &FilePanel::scheduleRefresh);
    connect(m_store, &FileStore::tagsChanged, this, [this](const QString &id, const QStringList &tags) {
        auto *item = m_fileItems.value(id);
        const QString search = m_search->text().trimmed();
        if (!search.isEmpty()) {
            const int index = m_store->indexOf(id);
            const bool matches = index >= 0 && (!m_favoritesOnly || m_store->at(index).favorite)
                                 && FileStore::matches(m_store->at(index), search);
            if (matches != (item != nullptr)) {
                scheduleRefresh();
                return;
            }
        }
        if (item)
            FileBrowserDelegate::setItemTags(item, tags);
    });
    connect(m_store, &FileStore::syncStateChanged, this, [this](const QString &id, FileEntry::SyncState state) {
        if (auto *item = m_fileItems.value(id))
            FileBrowserDelegate::setItemSyncState(item, state);
    });
    // 在线文件的本机副本被改了：列表标「本机已修改」，等文件写完(停 1.5 秒)再上传
    m_syncTimer->setSingleShot(true);
    m_syncTimer->setInterval(1500);
    connect(m_store, &FileStore::listingChanged, this, scheduleWatches);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &FilePanel::localCopyChanged);
    connect(m_syncTimer, &QTimer::timeout, this, [this] {
        const QSet<QString> ids = std::exchange(m_pendingSync, {});
        for (const QString &id : ids) {
            const int at = m_store->indexOf(id);
            if (m_updating.contains(id) || m_ops->busy(id))
                m_pendingSync.insert(id);
            else if (at >= 0 && m_store->at(at).localCopyModified() && !m_store->at(at).remoteGone)
                uploadBack(id, true);
            else if (at >= 0 && m_store->at(at).syncState == FileEntry::SyncState::Pending)
                m_store->setSyncState(id, FileEntry::SyncState::Idle);
        }
    });
    connect(m_ops, &RemoteFileOps::busyChanged, this, [this](const QString &id) {
        if (!m_ops->busy(id) && m_pendingSync.contains(id) && !m_syncTimer->isActive())
            m_syncTimer->start();
    }, Qt::QueuedConnection);
    updateWatchedCopies();
    // 往在线文件夹里上传完了：重新读那个在线文件夹，新文件显示出来
    connect(m_areaOps, &FileAreaOps::onlineFolderChanged, this, &FilePanel::rereadAfterChange);
    connect(m_areaOps, &FileAreaOps::progress, this, [this](const QString &text) {
        if (!text.isEmpty())
            showMessage(text);
    });
    m_linkTimer->setSingleShot(true);
    m_linkTimer->setInterval(800);
    connect(m_dirWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &dir) {
        const QString clean = QDir::cleanPath(dir);
        for (const QString &f : m_store->folders()) {
            if (m_store->folderLocalPath(f) == clean) {
                m_pendingLinked.insert(m_store->linkedRoot(f));
                m_linkTimer->start();
                return;
            }
        }
    });
    connect(m_linkTimer, &QTimer::timeout, this, [this] {
        const QSet<QString> roots = std::exchange(m_pendingLinked, {});
        for (const QString &root : roots)
            refreshLinkedFolder(root, false);
    });
    updateLinkedWatches();

    connect(m_store, &FileStore::progressChanged, this, [this](const QString &id) {
        if (!m_store->hasProgress(id)) {
            scheduleRefresh();
            return;
        }
        const FileStore::Progress progress = m_store->progress(id);
        const double fraction = progress.total > 0 ? double(progress.received) / double(progress.total) : -1.0;
        const QString text = m_store->progressText(id);
        for (int i = 0; i < m_items->count(); ++i) {
            QListWidgetItem *item = m_items->item(i);
            if (item->data(FileBrowserDelegate::kIdRole).toString() != id)
                continue;
            item->setData(FileBrowserDelegate::kProgressRole, fraction);
            item->setData(FileBrowserDelegate::kMetaRole, text);
            break;
        }
    });

    connect(m_store, &FileStore::favoriteChanged, this, [this](const QString &id, bool favorite) {
        if (m_favoritesOnly) {
            scheduleRefresh();
            return;
        }
        for (int i = 0; i < m_items->count(); ++i) {
            QListWidgetItem *item = m_items->item(i);
            if (item->data(FileBrowserDelegate::kIdRole).toString() == id) {
                item->setData(FileBrowserDelegate::kFavoriteRole, favorite);
                break;
            }
        }
    });

    applyView();
    refresh();
}

QString FilePanel::viewKey() const
{
    if (!m_search->text().trimmed().isEmpty())
        return QStringLiteral("search");
    if (m_favoritesOnly)
        return QStringLiteral("favorites");
    return QLatin1Char('/') + m_folder;
}

QJsonObject FilePanel::exportConfig(bool includeSensitive) const
{
    QJsonArray connections;
    for (const auto &location : m_remote->connections()) {
        auto entry = location.toJson();
        if (includeSensitive)
            entry.insert("password", m_remote->password(location.id));
        connections.append(entry);
    }
    return {{"entries", m_store->toJson()}, {"connections", connections},
            {"folderViews", QJsonObject::fromVariantMap(m_folderViews)}, {"list", m_defaultView == View::List},
            {"sortBy", int(m_sortBy)}, {"descending", m_sortDescending}, {"thumbSize", m_thumbSize}};
}

void FilePanel::importConfig(const QJsonObject &config)
{
    if (!config.value("entries").isArray())
        return;
    // 合并在线位置，遇到同编号的不同服务器时分配新编号，避免复用本机凭据。
    QHash<QString, QString> ids;
    for (const auto &item : config.value("connections").toArray()) {
        const auto json = item.toObject();
        auto location = RemoteConnection::fromJson(json);
        const QString id = location.id;
        if (id.isEmpty() || location.kind.isEmpty())
            continue;
        const auto existing = m_remote->find(id);
        if (existing && (existing->url != location.url || existing->user != location.user
                         || existing->kind != location.kind || existing->clientId != location.clientId))
            location.id.clear();
        if (id.contains('/') || id.contains('\\') || id.contains(':') || id == "." || id == "..")
            location.id.clear();
        ids.insert(id, m_remote->save(location, json.value("password").toString(), !json.contains("password")));
    }
    QJsonArray entries;
    for (const auto &item : config.value("entries").toArray()) {
        auto entry = item.toObject();
        if (entry.isEmpty())
            continue;
        auto ref = RemoteRef::parse(entry.value("remote").toString());
        if (ref.isValid() && ids.contains(ref.connectionId)) {
            ref.connectionId = ids.value(ref.connectionId);
            entry.insert("remote", ref.toString());
        }
        entries.append(entry);
    }
    m_defaultView = config.value("list").toBool() ? View::List : View::Grid;
    m_folderViews = config.value("folderViews").toObject().toVariantMap();
    m_sortBy = SortBy(qBound(0, config.value("sortBy").toInt(), int(SortBy::Size)));
    m_sortDescending = config.value("descending").toBool();
    m_thumbSize = qBound(FileBrowserDelegate::kMinThumb, config.value("thumbSize").toInt(kDefaultThumb),
                         FileBrowserDelegate::kMaxThumb);
    QSettings settings;
    settings.setValue("files/view", m_defaultView == View::List ? "list" : "grid");
    settings.setValue(kFolderViews, m_folderViews);
    settings.setValue("files/sortBy", int(m_sortBy));
    settings.setValue("files/sortDescending", m_sortDescending);
    settings.setValue("files/thumbSize", m_thumbSize);
    m_folder.clear();
    m_store->loadJson(entries);
    applyView();
    refresh();
}

void FilePanel::setView(View view)
{
    if (m_view == view) {
        // 再点当前模式时仍保持按钮选中。
        m_grid->setChecked(view == View::Grid);
        m_list->setChecked(view == View::List);
        return;
    }
    m_view = view;
    if (view == m_defaultView)
        m_folderViews.remove(viewKey());
    else
        m_folderViews.insert(viewKey(), view == View::List);
    QSettings().setValue(kFolderViews, m_folderViews);
    applyView();
}

// 移动或重命名时连同子目录一起迁移；删除或断开关联时清理记录。
void FilePanel::remapFolderViews(const QString &folder, const QString &target)
{
    if (folder.isEmpty() || folder == target || m_folderViews.isEmpty())
        return;
    const QString oldKey = QLatin1Char('/') + folder;
    const QString prefix = oldKey + QLatin1Char('/');
    QVariantMap moved;
    bool changed = false;
    for (auto it = m_folderViews.begin(); it != m_folderViews.end();) {
        if (it.key() != oldKey && !it.key().startsWith(prefix)) {
            ++it;
            continue;
        }
        if (!target.isEmpty())
            moved.insert(QLatin1Char('/') + target + it.key().mid(oldKey.size()), it.value());
        it = m_folderViews.erase(it);
        changed = true;
    }
    if (changed) {
        m_folderViews.insert(moved);
        QSettings().setValue(kFolderViews, m_folderViews);
    }
}

void FilePanel::setSortOrder(SortBy by, bool descending)
{
    if (m_sortBy == by && m_sortDescending == descending)
        return;
    m_sortBy = by;
    m_sortDescending = descending;
    QSettings settings;
    settings.setValue("files/sortBy", int(by));
    settings.setValue("files/sortDescending", descending);
    refresh();
}

void FilePanel::fillSortMenu(QMenu *menu)
{
    auto *keys = new QActionGroup(menu);
    const auto addKey = [this, keys, menu](const QString &label, const QString &id, SortBy by) {
        auto *action = keys->addAction(menu->addAction(label));
        action->setObjectName(id);
        action->setCheckable(true);
        action->setData(int(by));
        connect(action, &QAction::triggered, this, [this, by] { setSortOrder(by, m_sortDescending); });
    };
    addKey(tr("名称"), QStringLiteral("fileSortName"), SortBy::Name);
    addKey(tr("修改日期"), QStringLiteral("fileSortModified"), SortBy::Modified);
    addKey(tr("类型"), QStringLiteral("fileSortType"), SortBy::Type);
    addKey(tr("大小"), QStringLiteral("fileSortSize"), SortBy::Size);

    menu->addSeparator();
    auto *directions = new QActionGroup(menu);
    auto *ascending = directions->addAction(menu->addAction(tr("升序")));
    auto *descending = directions->addAction(menu->addAction(tr("降序")));
    ascending->setObjectName(QStringLiteral("fileSortAscending"));
    descending->setObjectName(QStringLiteral("fileSortDescending"));
    ascending->setCheckable(true);
    descending->setCheckable(true);
    connect(ascending, &QAction::triggered, this, [this] { setSortOrder(m_sortBy, false); });
    connect(descending, &QAction::triggered, this, [this] { setSortOrder(m_sortBy, true); });

    const auto syncChecks = [this, keys, ascending, descending] {
        for (QAction *key : keys->actions()) {
            if (key->data().toInt() == int(m_sortBy))
                key->setChecked(true);
        }
        (m_sortDescending ? descending : ascending)->setChecked(true);
    };
    syncChecks();
    connect(menu, &QMenu::aboutToShow, this, syncChecks);
}

void FilePanel::applyView()
{
    auto *delegate = static_cast<FileBrowserDelegate *>(m_items->itemDelegate());
    m_grid->setChecked(m_view == View::Grid);
    m_list->setChecked(m_view == View::List);
    FileBrowserDelegate::applyView(m_items, delegate, m_view, m_thumbSize);
    m_items->setDragEnabled(false);
    m_items->viewport()->setAcceptDrops(true);
}

void FilePanel::updateFavoritesIcon()
{
    m_favorites->setIcon(Theme::icon(m_favoritesOnly ? QStringLiteral("star-filled") : QStringLiteral("star"),
                                     m_favoritesOnly ? QStringLiteral("warning") : QStringLiteral("mutedText"), 14,
                                     QStringLiteral("warning")));
}

void FilePanel::setThumbSize(int size)
{
    size = qBound(FileBrowserDelegate::kMinThumb, size, FileBrowserDelegate::kMaxThumb);
    if (size == m_thumbSize)
        return;
    m_thumbSize = size;
    QSettings().setValue("files/thumbSize", m_thumbSize);
    applyView();
}

void FilePanel::openFolder(const QString &folder)
{
    m_folder = folder;
    if (!m_search->text().isEmpty()) {
        const QSignalBlocker block(m_search);
        m_search->clear();
    }
    refresh();
    if (!m_folder.isEmpty() && !m_store->folderRemote(m_folder).isEmpty())
        refreshRemoteFolder(m_folder);
}

void FilePanel::showMessage(const QString &text, bool error)
{
    m_message = text;
    m_messageError = error;
    m_messageTimer->start(error ? 5000 : 3000);
    updateStatus();
}

void FilePanel::scheduleRefresh()
{
    if (!isVisible() || (m_refreshCooldown && m_refreshCooldown->isActive())) {
        m_dirty = true;
        return;
    }
    refresh();
    if (m_refreshCooldown)
        m_refreshCooldown->start();
}

void FilePanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (m_dirty)
        refresh();
    if (!m_folder.isEmpty() && !m_store->folderRemote(m_folder).isEmpty())
        refreshRemoteFolder(m_folder);
}

void FilePanel::updateFolderBar()
{
    const bool flat = !m_search->text().trimmed().isEmpty() || m_favoritesOnly;
    const bool inFolder = !flat && !m_folder.isEmpty() && m_store->folders().contains(m_folder);
    const bool online = inFolder && !m_store->folderRemote(m_folder).isEmpty();
    m_folderSave->setVisible(online);
    if (online) {
        const bool saving = m_folderSaving.contains(m_folder);
        const FolderSaveState state = folderSaveState(m_folder);
        const bool allSaved = !saving && state.online > 0 && state.saved == state.online;
        m_folderSave->setProperty("saved", allSaved);
        if (allSaved)
            Theme::setButtonIcon(m_folderSave, QStringLiteral("check"), QStringLiteral("success"), 14, QStringLiteral("success"));
        else
            Theme::setButtonIcon(m_folderSave, QStringLiteral("cloud"),
                                 saving ? QStringLiteral("accent") : QStringLiteral("mutedText"), 14, QStringLiteral("text"));
        m_folderSave->setToolTip(saving     ? tr("正在保存到本机，单击停止")
                                 : allSaved ? tr("文件夹中的文件已全部保存到本机。单击释放本机副本")
                                            : tr("将整个文件夹(含子文件夹)保存到本机，保存后可发送、传输"));
    }
}

void FilePanel::updateStatus()
{
    if (!m_message.isEmpty()) {
        m_status->setText(m_message);
        m_status->setToolTip(m_message);
        m_status->setProperty("role", m_messageError ? "hintError" : "note");
    } else if (const QString syncNote = m_folder.isEmpty() ? QString() : m_syncNotes.value(m_folder); !syncNote.isEmpty()) {
        const QString err = m_syncErrors.value(m_folder);
        m_status->setText(err.isEmpty() ? syncNote : tr("读取失败：%1").arg(err));
        m_status->setToolTip(err.isEmpty() ? syncNote : tr("在线文件夹读取失败：%1\n可在 ⋯ 菜单中单击「刷新」重试").arg(err));
        m_status->setProperty("role", err.isEmpty() ? "note" : "hintError");
    } else {
        const int count = m_items->count();
        const QString text = count == 0
                                 ? (m_store->count() == 0 && m_store->folders().isEmpty()
                                        ? tr("尚无文件")
                                        : (m_search->text().trimmed().isEmpty() && !m_favoritesOnly
                                               ? tr("空文件夹")
                                               : tr("没有符合条件的文件")))
                                 : tr("%n 个项目", nullptr, count);
        m_status->setText(text);
        m_status->setToolTip(QString());
        m_status->setProperty("role", "note");
    }
    Theme::repolish(m_status);
}

void FilePanel::refresh()
{
    if (m_dragging) {
        m_dirty = true;
        return;
    }
    m_dirty = false;
    m_pressItem = nullptr;
    m_dropItem = nullptr;

    // 记下当前选中了哪些文件 / 文件夹，重建后尽量保持选中
    const QStringList prevSelectedIds = selectedFileIds();
    const QStringList prevSelectedFolders = selectedFolders();
    const QString prevCurrentId = m_items->currentItem() ? m_items->currentItem()->data(FileBrowserDelegate::kIdRole).toString()
                                                         : QString();

    const QStringList allFolders = m_store->folders();
    while (!m_folder.isEmpty() && !allFolders.contains(m_folder))
        m_folder = FileStore::folderParent(m_folder);

    const bool list = m_folderViews.value(viewKey(), m_defaultView == View::List).toBool();
    const View view = list ? View::List : View::Grid;
    if (m_view != view) {
        m_view = view;
        applyView();
    }

    const QString search = m_search->text().trimmed();
    const bool flat = !search.isEmpty() || m_favoritesOnly;
    m_up->setEnabled(!flat && !m_folder.isEmpty());
    if (!search.isEmpty())
        m_path->setText(tr("搜索「%1」").arg(search));
    else if (m_favoritesOnly)
        m_path->setText(tr("收藏的文件"));
    else
        m_path->setPath(tr("文件区"), m_folder.split(QLatin1Char('/'), Qt::SkipEmptyParts));

    {
        const QSignalBlocker blockSelection(m_items);
        m_fileItems.clear();
        m_items->clear();

        // 文件夹在前(搜索和仅看收藏时不分层)
        if (!flat) {
            QStringList children;
            for (const QString &f : allFolders) {
                if (!f.isEmpty() && FileStore::folderParent(f) == m_folder)
                    children.append(f);
            }
            for (const QString &folder : std::as_const(children)) {
                int count = 0;
                for (const QString &f : allFolders)
                    count += !f.isEmpty() && FileStore::folderParent(f) == folder ? 1 : 0;
                for (int i = 0; i < m_store->count(); ++i)
                    count += m_store->at(i).folder == folder ? 1 : 0;

                const QString remote = m_store->folderRemote(folder);
                const QString note = m_syncNotes.value(folder);
                const QString error = m_syncErrors.value(folder);
                QString meta;
                if (!note.isEmpty())
                    meta = note;
                else if (count == 0 && !remote.isEmpty() && !m_lastRefresh.contains(folder))
                    meta = QString();
                else
                    meta = tr("%n 项", nullptr, count);

                auto *item = new QListWidgetItem(FileStore::folderName(folder), m_items);
                item->setData(FileBrowserDelegate::kFolderRole, folder);
                item->setData(FileBrowserDelegate::kOnlineFolderRole, !remote.isEmpty());
                const QString localDir = m_store->folderLocalPath(folder);
                item->setData(FileBrowserDelegate::kLinkedFolderRole, !localDir.isEmpty());
                item->setData(FileBrowserDelegate::kSyncErrorRole, !error.isEmpty());
                item->setData(FileBrowserDelegate::kMetaRole, meta);

                QString tip = remote.isEmpty() ? folder : tr("%1(在线文件夹)").arg(folder);
                if (!localDir.isEmpty())
                    tip = tr("%1\n关联本机目录：%2").arg(folder, QDir::toNativeSeparators(localDir));
                if (!error.isEmpty())
                    tip += QLatin1Char('\n') + tr("在线文件夹读取失败：%1\n可在右键菜单中单击「刷新」重试").arg(error);
                item->setToolTip(tip);
                if (prevSelectedFolders.contains(folder))
                    item->setSelected(true);
            }
        }

        struct FileRow
        {
            int index;
            QFileInfo info;
            QString name;
            QString type;
            std::optional<qint64> metric;
        };
        QList<FileRow> files;
        for (int i = 0; i < m_store->count(); ++i) {
            const FileEntry &entry = m_store->at(i);
            if (m_favoritesOnly && !entry.favorite)
                continue;
            if (!search.isEmpty() ? !FileStore::matches(entry, search) : (!flat && entry.folder != m_folder))
                continue;
            QFileInfo info(entry.path);
            FileRow row{i, info, entry.name.isEmpty() ? info.fileName() : entry.name, {}, {}};
            if (m_sortBy == SortBy::Type) {
                row.type = info.suffix();
            } else if (m_sortBy == SortBy::Modified || m_sortBy == SortBy::Size) {
                const auto remote = m_store->statOf(entry.remote);
                if (!entry.remote.isEmpty() && !entry.remoteGone) {
                    if (m_sortBy == SortBy::Size && remote.size >= 0)
                        row.metric = remote.size;
                    else if (m_sortBy == SortBy::Modified && remote.modified != 0)
                        row.metric = remote.modified;
                } else if (info.isFile()) {
                    if (m_sortBy == SortBy::Size)
                        row.metric = info.size();
                    else if (const auto modified = info.lastModified(); modified.isValid())
                        row.metric = modified.toMSecsSinceEpoch();
                }
            }
            files.append(std::move(row));
        }
        std::stable_sort(files.begin(), files.end(), [this](const FileRow &a, const FileRow &b) {
            // 服务端没给大小 / 日期，或本机文件不存在时，排在有数据的文件之后。
            if (a.metric.has_value() != b.metric.has_value())
                return a.metric.has_value();
            int order = 0;
            if (a.metric != b.metric)
                order = a.metric < b.metric ? -1 : 1;
            else if (m_sortBy == SortBy::Type)
                order = QString::compare(a.type, b.type, Qt::CaseInsensitive);
            if (order == 0)
                order = FileStore::naturalCompare(a.name, b.name);
            return m_sortDescending ? order > 0 : order < 0;
        });

        QListWidgetItem *recurrent = nullptr;
        for (const FileRow &row : std::as_const(files)) {
            const FileEntry &entry = m_store->at(row.index);
            const QFileInfo &info = row.info;
            const bool local = info.isFile();
            const RemoteRef remote = RemoteRef::parse(entry.remote);
            const bool remoteGone = entry.remoteGone && local;
            const bool modified = !remoteGone && local && remote.isValid() && entry.localCopyModified();
            QString meta;
            if (remoteGone)
                meta = tr("云端已删除");
            else if (modified)
                meta = tr("本机已修改");
            else if (local)
                meta = QLocale().formattedDataSize(info.size(), 1, QLocale::DataSizeTraditionalFormat);
            else if (remote.isValid())
                meta = tr("在线");
            else
                meta = tr("缺失");
            if (flat && !entry.folder.isEmpty())
                meta = FileStore::folderName(entry.folder) + QStringLiteral(" · ") + meta;

            auto *item = new QListWidgetItem(row.name, m_items);
            m_fileItems.insert(entry.id, item);
            item->setData(FileBrowserDelegate::kIdRole, entry.id);
            item->setData(FileBrowserDelegate::kMetaRole, meta);
            item->setData(FileBrowserDelegate::kFavoriteRole, entry.favorite);
            item->setData(FileBrowserDelegate::kPathRole, entry.path);
            item->setData(FileBrowserDelegate::kRemoteRole, entry.remote);
            item->setData(FileBrowserDelegate::kMissingRole, !local && !remote.isValid());
            if (m_store->hasProgress(entry.id)) {
                const FileStore::Progress progress = m_store->progress(entry.id);
                item->setData(FileBrowserDelegate::kProgressRole,
                              progress.total > 0 ? double(progress.received) / double(progress.total) : -1.0);
                item->setData(FileBrowserDelegate::kMetaRole, m_store->progressText(entry.id));
            }
            item->setData(FileBrowserDelegate::kSaveRole,
                          !remote.isValid() ? Save::NotOnline
                          : remoteGone      ? Save::RemoteGone
                          : modified        ? Save::Modified
                          : local           ? Save::Saved
                                            : Save::Unsaved);

            QString tip = entry.fileName().isEmpty() ? entry.name : entry.fileName();
            tip += QLatin1Char('\n') + meta;
            if (local)
                tip += QLatin1Char('\n')
                       + tr("修改时间 %1").arg(info.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
            if (remoteGone)
                tip += QLatin1Char('\n') + tr("此文件已在云端删除，但本机副本在下载后修改过，可上传回云端或移除");
            else if (modified)
                tip += QLatin1Char('\n') + tr("本机副本在下载后修改过，点击右侧图标或右键「同步到在线位置」覆盖在线文件");
            else if (!local && remote.isValid())
                tip += QLatin1Char('\n') + tr("视频可直接在线播放；发送、传输或打开需先保存到本机");
            if (remote.isValid()) {
                const auto connection = m_remote->find(remote.connectionId);
                tip += tr("\n来自在线位置：%1%2").arg(connection ? connection->name : tr("(连接已删除)"), remote.path);
            }
            item->setData(FileBrowserDelegate::kFileToolTipRole, tip);
            FileBrowserDelegate::setItemTags(item, entry.tags);
            if (entry.syncState != FileEntry::SyncState::Idle)
                FileBrowserDelegate::setItemSyncState(item, entry.syncState);

            if (prevSelectedIds.contains(entry.id))
                item->setSelected(true);
            if (entry.id == prevCurrentId)
                recurrent = item;
        }
        if (recurrent)
            m_items->setCurrentItem(recurrent, QItemSelectionModel::NoUpdate);
    }

    const bool empty = m_store->count() == 0 && allFolders.isEmpty();
    m_hint->setVisible(empty && HelpText::shown());
    m_items->setVisible(!empty || !HelpText::shown());
    if (m_selecting && empty)
        setSelecting(false);
    updateFolderBar();
    refreshSelection();
    updateStatus();
}

void FilePanel::activate(QListWidgetItem *item)
{
    if (!item || m_selecting)
        return;
    const QString id = item->data(FileBrowserDelegate::kIdRole).toString();
    if (id.isEmpty()) {
        openFolder(item->data(FileBrowserDelegate::kFolderRole).toString());
        return;
    }
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry &entry = m_store->at(index);
    const bool local = QFileInfo(entry.path).isFile();
    if (ThumbnailCache::kindOf(entry.fileName().isEmpty() ? entry.remote : entry.fileName()) == ThumbnailCache::Kind::Video
        && (local || !entry.remote.isEmpty())) {
        emit fileActivated(id);
        return;
    }
    if (local) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(entry.path));
    } else if (!entry.remote.isEmpty()) {
        showMessage(tr("在线文件需先保存到本机才能打开：单击云图标，或右键选择「保存到本机」"), true);
    } else {
        showMessage(tr("文件「%1」不存在，可在文件区「…」→「查看失效文件」中找回").arg(item->text()), true);
    }
}

void FilePanel::saveAction(const QString &id, int state)
{
    if (state == Save::Unsaved) {
        showMessage(tr("正在保存到本机…"), false);
        updateFromRemote(id);
    } else if (state == Save::Saved) {
        releaseLocalCopy(id);
    } else if (state == Save::RemoteGone || state == Save::Modified) {
        uploadBack(id);
    }
}

void FilePanel::fillFolderMenu(QMenu *menu, const QString &folder, bool includeOpen)
{
    if (includeOpen) {
        connect(menu->addAction(tr("打开文件夹")), &QAction::triggered, this, [this, folder] { openFolder(folder); });
        menu->addSeparator();
    }
    if (m_store->isLinkedFolder(folder)) {
        // 关联本机目录：新建、添加、删除、重命名都直接改电脑上的目录
        const bool root = m_store->linkedRoot(folder) == folder;
        QAction *refreshAction = menu->addAction(tr("刷新"));
        refreshAction->setObjectName(QStringLiteral("refreshLinkedFolder"));
        refreshAction->setToolTip(tr("按电脑上的目录重新同步：新增的文件添加进来，已删除的移除"));
        connect(refreshAction, &QAction::triggered, this, [this, folder] { refreshLinkedFolder(folder, true); });
        connect(menu->addAction(tr("在系统文件管理器中打开")), &QAction::triggered, this,
                [this, folder] { openLinkedDirectory(folder); });
        menu->addSeparator();
#ifdef Q_OS_MACOS
        connect(menu->addAction(tr("在此添加文件或文件夹…")), &QAction::triggered, this,
                [this, folder] { addFilesOrFolders(folder); });
#else
        connect(menu->addAction(tr("在此添加文件…")), &QAction::triggered, this, [this, folder] { addFile(folder); });
        connect(menu->addAction(tr("在此添加文件夹…")), &QAction::triggered, this, [this, folder] { addLocalFolder(folder); });
#endif
        QAction *makeSub = menu->addAction(tr("新建子文件夹…"));
        makeSub->setObjectName(QStringLiteral("newSourceFolder"));
        connect(makeSub, &QAction::triggered, this, [this, folder] { newFolder(folder); });
        menu->addSeparator();
        connect(menu->addAction(tr("重命名…")), &QAction::triggered, this, [this, folder] { renameFolder(folder); });
        connect(menu->addAction(tr("批量校验文件夹…")), &QAction::triggered, this,
                [this, folder] { checksumFolder(folder); });
        menu->addSeparator();
        if (root) {
            QAction *unlink = menu->addAction(tr("断开关联…"));
            unlink->setObjectName(QStringLiteral("unlinkLocalFolder"));
            connect(unlink, &QAction::triggered, this, [this, folder] { unlinkLocalFolder(folder); });
        } else {
            QAction *removeAction = menu->addAction(tr("删除文件夹…"));
            removeAction->setObjectName(QStringLiteral("removeFolder"));
            connect(removeAction, &QAction::triggered, this, [this, folder] { removeFolder(folder); });
        }
        return;
    }
#ifdef Q_OS_MACOS
    connect(menu->addAction(tr("在此添加文件或文件夹…")), &QAction::triggered, this,
            [this, folder] { addFilesOrFolders(folder); });
#else
    connect(menu->addAction(tr("在此添加文件…")), &QAction::triggered, this, [this, folder] { addFile(folder); });
    connect(menu->addAction(tr("在此添加文件夹…")), &QAction::triggered, this, [this, folder] { addLocalFolder(folder); });
#endif
    if (!m_store->isOnlineFolder(folder)) {  // 在线文件夹里只放这个在线位置自己的文件
        connect(menu->addAction(tr("从在线位置添加…")), &QAction::triggered, this, [this, folder] { openRemote(folder); });
        connect(menu->addAction(tr("在此关联本机文件夹…")), &QAction::triggered, this,
                [this, folder] { linkLocalFolder(folder); });
    }
    const bool online = !folder.isEmpty() && m_store->isOnlineFolder(folder);
    if (online) {
        QAction *sync = menu->addAction(m_syncingFolders.contains(folder) ? tr("正在读取…")
                                                                         : tr("刷新（含子文件夹）"));
        sync->setEnabled(!m_syncingFolders.contains(folder));
        sync->setToolTip(tr("重新读取在线文件夹及其所有子文件夹：新增的文件添加进来，在线已删除的移除"));
        connect(sync, &QAction::triggered, this, [this, folder] { refreshRemoteFolder(folder, true); });

        if (m_folderSaving.contains(folder)) {
            connect(menu->addAction(tr("停止保存")), &QAction::triggered, this, [this, folder] { saveFolderLocally(folder); });
        } else {
            const FolderSaveState state = folderSaveState(folder);
            int modifiedCount = 0;
            const QString prefix = folder + QLatin1Char('/');
            for (int i = 0; i < m_store->count(); ++i) {
                const FileEntry &e = m_store->at(i);
                if ((e.folder == folder || e.folder.startsWith(prefix)) && RemoteRef::parse(e.remote).isValid()
                    && !e.remoteGone && e.localCopyModified())
                    ++modifiedCount;
            }
            if (modifiedCount > 0) {
                QAction *syncAll = menu->addAction(tr("同步本机修改到在线位置(%1)").arg(modifiedCount));
                connect(syncAll, &QAction::triggered, this, [this, folder] { syncFolderToRemote(folder); });
            }
            if (state.online > 0 && state.saved == state.online) {
                connect(menu->addAction(tr("释放本机副本")), &QAction::triggered, this,
                        [this, folder] { releaseFolderLocally(folder); });
            } else {
                connect(menu->addAction(tr("全部保存到本机")), &QAction::triggered, this,
                        [this, folder] { saveFolderLocally(folder); });
            }
        }
    }
    const bool onlineRoot = online
                            && (FileStore::folderParent(folder).isEmpty()
                                || m_store->folderRemote(FileStore::folderParent(folder)).isEmpty());
    menu->addSeparator();
    connect(menu->addAction(tr("新建子文件夹…")), &QAction::triggered, this, [this, folder] { newFolder(folder); });
    connect(menu->addAction(tr("重命名…")), &QAction::triggered, this, [this, folder] { renameFolder(folder); });
    connect(menu->addAction(tr("批量校验文件夹…")), &QAction::triggered, this,
            [this, folder] { checksumFolder(folder); });
    if (onlineRoot) {
        menu->addSeparator();
        QAction *disconnectAction = menu->addAction(tr("断开在线文件夹…"));
        disconnectAction->setObjectName(QStringLiteral("disconnectRemoteFolder"));
        connect(disconnectAction, &QAction::triggered, this, [this, folder] { disconnectRemoteFolder(folder); });
    } else {
        menu->addSeparator();
        QAction *removeAction = menu->addAction(tr("删除文件夹…"));
        removeAction->setObjectName(QStringLiteral("removeFolder"));
        connect(removeAction, &QAction::triggered, this, [this, folder] { removeFolder(folder); });
    }
}

void FilePanel::fillFileMenu(QMenu *menu, const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    const bool local = QFileInfo(entry.path).isFile();
    const bool online = RemoteRef::parse(entry.remote).isValid();
    const bool video = ThumbnailCache::kindOf(entry.fileName().isEmpty() ? entry.remote : entry.fileName())
                       == ThumbnailCache::Kind::Video;

    QAction *send = menu->addAction(tr("发送"));
    send->setEnabled(local);
    connect(send, &QAction::triggered, this, [this, id] { emit sendRequested(id); });

    QAction *open = menu->addAction(video ? tr("在视频播放器中播放") : tr("打开"));
    open->setEnabled(local || (video && online));
    connect(open, &QAction::triggered, this, [this, id] {
        for (int i = 0; i < m_items->count(); ++i) {
            if (m_items->item(i)->data(FileBrowserDelegate::kIdRole).toString() == id) {
                activate(m_items->item(i));
                return;
            }
        }
    });

    if (online && entry.remoteGone && local) {
        QAction *upload = menu->addAction(tr("上传回云端"));
        upload->setEnabled(!m_updating.contains(id));
        connect(upload, &QAction::triggered, this, [this, id] { uploadBack(id); });
    } else if (online && local && entry.localCopyModified()) {
        // 本机副本改过：同步到在线位置，或者放弃修改重新下载
        QAction *upload = menu->addAction(entry.syncState == FileEntry::SyncState::Failed
                                              ? tr("重试同步") : tr("同步到在线位置"));
        upload->setObjectName(QStringLiteral("syncToRemote"));
        upload->setEnabled(!m_updating.contains(id));
        connect(upload, &QAction::triggered, this, [this, id] { uploadBack(id); });
        QAction *revert = menu->addAction(tr("放弃本机修改…"));
        revert->setEnabled(!m_updating.contains(id));
        connect(revert, &QAction::triggered, this, [this, id] {
            const int at = m_store->indexOf(id);
            if (at < 0)
                return;
            if (QMessageBox::question(this, tr("放弃本机修改"),
                                      tr("重新从在线位置下载「%1」，覆盖本机副本中的修改？").arg(m_store->at(at).name))
                == QMessageBox::Yes)
                updateFromRemote(id);
        });
    } else if (online) {
        QAction *save = menu->addAction(local ? tr("释放本机副本") : tr("保存到本机"));
        save->setEnabled(!m_updating.contains(id));
        connect(save, &QAction::triggered, this, [this, id, local] {
            if (local)
                releaseLocalCopy(id);
            else
                updateFromRemote(id);
        });
    }

    connect(menu->addAction(entry.favorite ? tr("取消收藏") : tr("收藏")), &QAction::triggered, this,
            [this, id, favorite = entry.favorite] { m_store->setFavorite(id, !favorite); });
    QAction *editAction = menu->addAction(tr("修改…"));
    editAction->setObjectName(QStringLiteral("editFile"));
    connect(editAction, &QAction::triggered, this, [this, id] { edit(id); });

    QAction *reveal = menu->addAction(tr("在系统文件管理器中显示"));
    reveal->setEnabled(local);
    connect(reveal, &QAction::triggered, this, [path = entry.path] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    });
    connect(menu->addAction(tr("校验文件…")), &QAction::triggered, this, [this, id] { checksumFiles({id}); });

    menu->addSeparator();
    const FileAreaOps::Kind kind = m_areaOps->fileKind(id);
    if (kind == FileAreaOps::Kind::Loose) {
        if (m_areaOps->folderKind(entry.folder) == FileAreaOps::Kind::Online && local) {
            QAction *upload = menu->addAction(tr("上传到在线位置"));
            upload->setObjectName(QStringLiteral("uploadLooseFile"));
            connect(upload, &QAction::triggered, this, [this, id] { uploadLooseFile(id); });
        }
        connect(menu->addAction(tr("从文件区移除…")), &QAction::triggered, this, [this, id] { remove(id); });
        return;
    }
    // 关联文件夹、在线文件夹里的文件：重命名、删除都改真实文件
    QAction *rename = menu->addAction(tr("重命名…"));
    rename->setObjectName(QStringLiteral("renameSourceFile"));
    rename->setEnabled(!m_updating.contains(id));
    connect(rename, &QAction::triggered, this, [this, id] { renameSourceFile(id); });
    QAction *removeAction = menu->addAction(tr("删除…"));
    removeAction->setObjectName(QStringLiteral("deleteSourceFile"));
    removeAction->setEnabled(!m_updating.contains(id));
    connect(removeAction, &QAction::triggered, this, [this, id] { deleteFiles({id}); });
}

void FilePanel::showContextMenu(const QPoint &pos)
{
    QListWidgetItem *item = m_items->itemAt(m_items->viewport()->mapFrom(m_items, pos));
    QMenu menu(this);
    if (item) {
        const QString id = item->data(FileBrowserDelegate::kIdRole).toString();
        const int count = int(m_items->selectedItems().size());
        if (count > 1 && item->isSelected()) {
            menu.addAction(tr("移动到…"), this, &FilePanel::moveSelected);
            menu.addAction(tr("校验…"), this, &FilePanel::checksumSelected);
            menu.addAction(tr("删除 %1 个").arg(count), this, &FilePanel::deleteSelected);
            menu.addSeparator();
            menu.addAction(tr("退出多选"), this, [this] { setSelecting(false); });
            menu.exec(m_items->mapToGlobal(pos));
            return;
        }
        if (id.isEmpty()) {
            fillFolderMenu(&menu, item->data(FileBrowserDelegate::kFolderRole).toString(), true);
            menu.exec(m_items->mapToGlobal(pos));
            return;
        }
        m_items->setCurrentItem(item);
        fillFileMenu(&menu, id);
        menu.exec(m_items->mapToGlobal(pos));
        return;
    }

    fillAreaMenu(&menu, false);
    menu.exec(m_items->mapToGlobal(pos));
}

void FilePanel::fillAreaMenu(QMenu *menu, bool includeFolderActions)
{
    const QString targetFolder = !m_search->text().trimmed().isEmpty() || m_favoritesOnly ? QString() : m_folder;
    if (includeFolderActions && !targetFolder.isEmpty()) {
        fillFolderMenu(menu, targetFolder, false);
    } else {
#ifdef Q_OS_MACOS
        connect(menu->addAction(tr("添加文件或文件夹…")), &QAction::triggered, this,
                [this, targetFolder] { addFilesOrFolders(targetFolder); });
#else
        connect(menu->addAction(tr("添加文件…")), &QAction::triggered, this, [this, targetFolder] { addFile(targetFolder); });
        connect(menu->addAction(tr("添加文件夹…")), &QAction::triggered, this,
                [this, targetFolder] { addLocalFolder(targetFolder); });
#endif
        if (!isSourceFolder(targetFolder)) {  // 关联 / 在线文件夹里不再关联别的目录或在线位置
            QAction *fromRemote = menu->addAction(tr("从在线位置添加…"));
            fromRemote->setObjectName(QStringLiteral("addFromRemote"));
            connect(fromRemote, &QAction::triggered, this, [this, targetFolder] { openRemote(targetFolder); });
            QAction *link = menu->addAction(tr("关联本机文件夹…"));
            link->setObjectName(QStringLiteral("linkLocalFolderHere"));
            connect(link, &QAction::triggered, this, [this, targetFolder] { linkLocalFolder(targetFolder); });
        }
        menu->addSeparator();
        QAction *create = menu->addAction(targetFolder.isEmpty() ? tr("新建文件夹…") : tr("新建子文件夹…"));
        create->setObjectName(QStringLiteral("newAreaFolder"));
        connect(create, &QAction::triggered, this, [this, targetFolder] { newFolder(targetFolder); });
        if (m_store->isLinkedFolder(targetFolder))
            connect(menu->addAction(tr("刷新当前文件夹")), &QAction::triggered, this,
                    [this, targetFolder] { refreshLinkedFolder(targetFolder, true); });
        if (!targetFolder.isEmpty() && !m_store->folderRemote(targetFolder).isEmpty()) {
            QAction *sync = menu->addAction(m_syncingFolders.contains(targetFolder) ? tr("正在读取…") : tr("刷新当前文件夹"));
            sync->setEnabled(!m_syncingFolders.contains(targetFolder));
            connect(sync, &QAction::triggered, this, [this, targetFolder] { refreshRemoteFolder(targetFolder, true); });
        }
    }
    menu->addSeparator();
    menu->addAction(tr("查看失效文件…"), this, &FilePanel::showMissingFiles)->setObjectName("showMissingFiles");
    menu->addSeparator();
    fillSortMenu(menu->addMenu(tr("排序方式")));
    QAction *grid = menu->addAction(tr("方格视图"));
    grid->setCheckable(true);
    grid->setChecked(m_view == View::Grid);
    connect(grid, &QAction::triggered, this, [this] { setView(View::Grid); });
    QAction *list = menu->addAction(tr("列表视图"));
    list->setCheckable(true);
    list->setChecked(m_view == View::List);
    connect(list, &QAction::triggered, this, [this] { setView(View::List); });
    if (m_items->count() > 0 || m_selecting) {
        menu->addSeparator();
        QAction *select = menu->addAction(m_selecting ? tr("退出多选") : tr("多选…"));
        select->setObjectName(QStringLiteral("selectFiles"));
        connect(select, &QAction::triggered, this, [this] { setSelecting(!m_selecting); });
    }
}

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
                for (QLabel *label : findChildren<QLabel *>(QStringLiteral("editFileInfo"))) {
                    if (QFileInfo(label->property("filePath").toString()).absoluteFilePath() != key)
                        continue;
                    FileEntry probe;
                    probe.path = label->property("filePath").toString();
                    bool gone = false;
                    label->setText(fileInfoText(probe, &gone));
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
    return QStringLiteral("%1 · %2 · CRC32 %3").arg(info.fileName(), QLocale().formattedDataSize(size), crcText);
}

bool FilePanel::hasDropUrls(const QMimeData *mime) const
{
    const QList<QUrl> urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &url) {
        return url.isLocalFile() && (QFileInfo(url.toLocalFile()).isFile() || QFileInfo(url.toLocalFile()).isDir());
    });
}

bool FilePanel::canDropInto(const QString &targetFolder, const QMimeData *mime) const
{
    // 关联文件夹、在线文件夹：电脑上的文件拖进来是复制 / 上传；文件区里的文件拖进来也是(用它在本机的文件)；
    // 文件区的文件夹不能拖进去
    if (isSourceFolder(targetFolder)) {
        if (mime->hasFormat(QLatin1String(kFolderMime)))
            return false;
        if (mime->hasFormat(QLatin1String(kFileMime))) {
            const QStringList ids =
                QString::fromUtf8(mime->data(QLatin1String(kFileMime))).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            return std::any_of(ids.cbegin(), ids.cend(), [this, &targetFolder](const QString &id) {
                const int idx = m_store->indexOf(id);
                return idx >= 0 && m_store->at(idx).folder != targetFolder && QFileInfo(m_store->at(idx).path).isFile();
            });
        }
        return hasDropUrls(mime);
    }
    if (mime->hasFormat(QLatin1String(kFolderMime))) {
        const QString dragged = QString::fromUtf8(mime->data(QLatin1String(kFolderMime)));
        if (dragged.isEmpty())
            return false;
        if (m_store->isSourceFolder(dragged) && !m_store->isSourceRoot(dragged))
            return false;  // 关联 / 在线文件夹的子文件夹跟着真实位置走
        // 文件夹不能拖进自己、自己的子文件夹、或自己原本就在的父文件夹
        return targetFolder != dragged && !targetFolder.startsWith(dragged + QLatin1Char('/'))
               && targetFolder != FileStore::folderParent(dragged);
    }
    if (mime->hasFormat(QLatin1String(kFileMime))) {
        const QStringList ids =
            QString::fromUtf8(mime->data(QLatin1String(kFileMime))).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        return std::any_of(ids.cbegin(), ids.cend(), [this, &targetFolder](const QString &id) {
            const int idx = m_store->indexOf(id);
            return idx >= 0 && m_store->at(idx).folder != targetFolder && m_store->canMoveTo(m_store->at(idx), targetFolder);
        });
    }
    return hasDropUrls(mime);
}

void FilePanel::setDropHighlightItem(QListWidgetItem *item)
{
    if (m_dropItem == item)
        return;
    if (m_dropItem)
        m_dropItem->setData(FileBrowserDelegate::kDropTargetRole, false);
    m_dropItem = item;
    if (m_dropItem)
        m_dropItem->setData(FileBrowserDelegate::kDropTargetRole, true);
    m_items->viewport()->update();
}

void FilePanel::clearAllDropHighlights()
{
    for (int i = 0; i < m_items->count(); ++i)
        m_items->item(i)->setData(FileBrowserDelegate::kDropTargetRole, false);
    m_dropItem = nullptr;
    m_items->viewport()->update();
}

void FilePanel::afterDrag(std::function<void()> action)
{
    if (m_dragging)
        m_afterDrag.append(std::move(action));
    else
        QTimer::singleShot(0, this, std::move(action));
}

void FilePanel::dropInto(const QMimeData *mime, const QString &folder)
{
    if (mime->hasFormat(QLatin1String(kFolderMime))) {
        const QString dragged = QString::fromUtf8(mime->data(QLatin1String(kFolderMime)));
        afterDrag([this, dragged, folder] {
            if (!m_store->moveFolder(dragged, folder)) {
                QMessageBox::warning(this, tr("未移动"),
                                     tr("那里已经有一个叫「%1」的文件夹了").arg(FileStore::folderName(dragged)));
            } else {
                const QString name = FileStore::folderName(dragged);
                remapFolderViews(dragged, folder.isEmpty() ? name : folder + QLatin1Char('/') + name);
            }
        });
        return;
    }
    if (mime->hasFormat(QLatin1String(kFileMime))) {
        const QStringList ids =
            QString::fromUtf8(mime->data(QLatin1String(kFileMime))).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        afterDrag([this, ids, folder] {
            if (isSourceFolder(folder)) {
                // 复制 / 上传它们在本机的文件；导入的零散文件随之移出文件区(相当于挪过去)
                QStringList paths;
                QStringList looseIds;
                for (const QString &id : ids) {
                    const int idx = m_store->indexOf(id);
                    if (idx < 0 || m_store->at(idx).folder == folder || !QFileInfo(m_store->at(idx).path).isFile())
                        continue;
                    paths.append(m_store->at(idx).path);
                    if (m_areaOps->fileKind(id) == FileAreaOps::Kind::Loose)
                        looseIds.append(id);
                }
                if (addToSource(paths, folder) && !looseIds.isEmpty())
                    m_store->removeFiles(looseIds);
                return;
            }
            for (const QString &id : ids)
                m_store->moveToFolder(id, folder);
        });
        return;
    }
    QStringList paths;
    for (const QUrl &url : mime->urls()) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    QTimer::singleShot(0, this, [this, paths, folder] { addPaths(paths, folder); });
}

bool FilePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_search) {
        if (event->type() == QEvent::Resize) {
            m_addButton->setFixedHeight(m_search->height());
            m_remoteButton->setFixedHeight(m_search->height());
        }
        return QWidget::eventFilter(watched, event);
    }

    if (watched == m_items->viewport()) {
        switch (event->type()) {
        case QEvent::Wheel:
            if (m_view == View::Grid) {
                auto *wheel = static_cast<QWheelEvent *>(event);
                if (wheel->modifiers() & Qt::ControlModifier) {
                    setThumbSize(m_thumbSize + (wheel->angleDelta().y() > 0 ? 16 : -16));
                    return true;
                }
            }
            break;

        case QEvent::MouseButtonPress: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            QListWidgetItem *item = m_items->itemAt(mouse->position().toPoint());
            if (item && mouse->button() == Qt::LeftButton) {
                const int save = item->data(FileBrowserDelegate::kSaveRole).toInt();
                if (save != Save::NotOnline
                    && FileBrowserDelegate::saveIconRect(m_view, m_items->visualItemRect(item))
                           .contains(mouse->position().toPoint())) {
                    m_pressItem = nullptr;
                    saveAction(item->data(FileBrowserDelegate::kIdRole).toString(), save);
                    return true;
                }
                m_pressItem = item;
                m_pressPos = mouse->globalPosition().toPoint();
            }
            break;
        }

        case QEvent::MouseButtonDblClick: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            QListWidgetItem *item = m_items->itemAt(mouse->position().toPoint());
            if (item && mouse->button() == Qt::LeftButton) {
                const int save = item->data(FileBrowserDelegate::kSaveRole).toInt();
                if (save != Save::NotOnline
                    && FileBrowserDelegate::saveIconRect(m_view, m_items->visualItemRect(item))
                           .contains(mouse->position().toPoint())) {
                    return true;
                }
            }
            break;
        }

        case QEvent::MouseMove: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (!m_pressItem || !(mouse->buttons() & Qt::LeftButton) || m_selecting)
                break;
            if ((mouse->globalPosition().toPoint() - m_pressPos).manhattanLength() < QApplication::startDragDistance())
                break;

            QListWidgetItem *item = m_pressItem;
            m_pressItem = nullptr;
            const QString id = item->data(FileBrowserDelegate::kIdRole).toString();
            const QString folder = item->data(FileBrowserDelegate::kFolderRole).toString();
            if (id.isEmpty() && folder.isEmpty())
                break;

            auto *mime = new QMimeData;
            if (id.isEmpty()) {
                mime->setData(QLatin1String(kFolderMime), folder.toUtf8());
            } else {
                QStringList ids = selectedFileIds();
                if (!ids.contains(id))
                    ids = {id};
                mime->setData(QLatin1String(kFileMime), ids.join(QLatin1Char('\n')).toUtf8());
            }

            const QRect itemRect = m_items->visualItemRect(item).intersected(m_items->viewport()->rect());
            QPixmap image = itemRect.isEmpty() ? QPixmap() : m_items->viewport()->grab(itemRect);
            auto *drag = new QDrag(this);
            drag->setMimeData(mime);
            if (!image.isNull()) {
                QPixmap faded(image.size());
                faded.setDevicePixelRatio(image.devicePixelRatio());
                faded.fill(Qt::transparent);
                QPainter painter(&faded);
                painter.setOpacity(0.7);
                painter.drawPixmap(0, 0, image);
                painter.end();
                drag->setPixmap(faded);
                drag->setHotSpot(m_items->viewport()->mapFromGlobal(m_pressPos) - itemRect.topLeft());
            }
            m_dragging = true;
            drag->exec(Qt::MoveAction);
            m_dragging = false;
            drag->deleteLater();

            clearAllDropHighlights();
            m_path->setDropDepth(-1);
            setDropHighlight(m_up, false);
            const auto pending = std::exchange(m_afterDrag, {});
            const bool dirty = m_dirty;
            QTimer::singleShot(0, this, [this, pending, dirty] {
                for (const auto &action : pending)
                    action();
                if (dirty && m_dirty)
                    refresh();
            });
            return true;
        }

        case QEvent::MouseButtonRelease: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            m_pressItem = nullptr;
            if (mouse->button() == Qt::LeftButton && !m_selecting && (mouse->modifiers() & Qt::ControlModifier)) {
                QListWidgetItem *item = m_items->itemAt(mouse->position().toPoint());
                if (item) {
                    item->setSelected(true);
                    setSelecting(true);
                }
            }
            break;
        }

        case QEvent::DragEnter:
        case QEvent::DragMove: {
            auto *drag = static_cast<QDragMoveEvent *>(event);
            QListWidgetItem *over = m_items->itemAt(drag->position().toPoint());
            const bool overFolder = over && over->data(FileBrowserDelegate::kIdRole).toString().isEmpty();
            if (overFolder) {
                const QString target = over->data(FileBrowserDelegate::kFolderRole).toString();
                if (!canDropInto(target, drag->mimeData())) {
                    setDropHighlightItem(nullptr);
                    drag->ignore();
                    return true;
                }
                setDropHighlightItem(over);
            } else {
                setDropHighlightItem(nullptr);
                if (!hasDropUrls(drag->mimeData())) {
                    drag->ignore();
                    return true;
                }
            }
            const bool external = !drag->mimeData()->hasFormat(QLatin1String(kFileMime))
                                  && !drag->mimeData()->hasFormat(QLatin1String(kFolderMime));
            drag->setDropAction(external ? Qt::CopyAction : Qt::MoveAction);
            drag->accept();
            return true;
        }

        case QEvent::DragLeave:
            setDropHighlightItem(nullptr);
            break;

        case QEvent::Drop: {
            auto *dropEvent = static_cast<QDropEvent *>(event);
            QListWidgetItem *over = m_items->itemAt(dropEvent->position().toPoint());
            setDropHighlightItem(nullptr);
            const bool overFolder = over && over->data(FileBrowserDelegate::kIdRole).toString().isEmpty();
            const bool flat = !m_search->text().trimmed().isEmpty() || m_favoritesOnly;
            if (overFolder) {
                const QString target = over->data(FileBrowserDelegate::kFolderRole).toString();
                if (!canDropInto(target, dropEvent->mimeData()))
                    return false;
                dropEvent->acceptProposedAction();
                dropInto(dropEvent->mimeData(), target);
                return true;
            }
            if (hasDropUrls(dropEvent->mimeData())) {
                dropEvent->acceptProposedAction();
                dropInto(dropEvent->mimeData(), flat ? QString() : m_folder);
                return true;
            }
            return false;
        }

        default:
            break;
        }
        return QWidget::eventFilter(watched, event);
    }

    if (watched == m_items && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Backspace && !m_folder.isEmpty() && m_search->text().trimmed().isEmpty() && !m_favoritesOnly) {
            openFolder(FileStore::folderParent(m_folder));
            return true;
        }
        if (key->key() == Qt::Key_Escape && (m_selecting || !m_items->selectedItems().isEmpty())) {
            setSelecting(false);
            return true;
        }
    }

    // 路径面包屑各段接受拖放：可把文件或子文件夹拖到任一上层目录
    if (watched == m_path) {
        auto folderAtDepth = [this](int depth) {
            const QStringList parts = m_folder.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            return parts.mid(0, depth).join(QLatin1Char('/'));
        };
        switch (event->type()) {
        case QEvent::DragEnter:
        case QEvent::DragMove: {
            auto *drag = static_cast<QDragMoveEvent *>(event);
            const int depth = m_path->depthAt(drag->position().toPoint());
            if (depth >= 0 && canDropInto(folderAtDepth(depth), drag->mimeData())) {
                m_path->setDropDepth(depth);
                const bool external = !drag->mimeData()->hasFormat(QLatin1String(kFileMime))
                                      && !drag->mimeData()->hasFormat(QLatin1String(kFolderMime));
                drag->setDropAction(external ? Qt::CopyAction : Qt::MoveAction);
                drag->accept();
                return true;
            }
            m_path->setDropDepth(-1);
            drag->ignore();
            return true;
        }
        case QEvent::DragLeave:
            m_path->setDropDepth(-1);
            break;
        case QEvent::Drop: {
            auto *dropEvent = static_cast<QDropEvent *>(event);
            const int depth = m_path->depthAt(dropEvent->position().toPoint());
            m_path->setDropDepth(-1);
            if (depth >= 0 && canDropInto(folderAtDepth(depth), dropEvent->mimeData())) {
                dropEvent->acceptProposedAction();
                dropInto(dropEvent->mimeData(), folderAtDepth(depth));
                return true;
            }
            return false;
        }
        default:
            break;
        }
        return QWidget::eventFilter(watched, event);
    }

    // 「↑ 上一级」按钮和空白提示框也接受拖放
    if (watched == m_up || watched == m_hint) {
        auto *widget = static_cast<QWidget *>(watched);
        const QString target = watched == m_up ? FileStore::folderParent(m_folder) : QString();
        const bool enabled = watched == m_hint || m_up->isEnabled();
        switch (event->type()) {
        case QEvent::DragEnter:
        case QEvent::DragMove: {
            auto *drag = static_cast<QDragMoveEvent *>(event);
            const bool external = !drag->mimeData()->hasFormat(QLatin1String(kFileMime))
                                  && !drag->mimeData()->hasFormat(QLatin1String(kFolderMime));
            const bool ok = enabled && (watched == m_up ? canDropInto(target, drag->mimeData()) : hasDropUrls(drag->mimeData()));
            setDropHighlight(widget, ok);
            if (ok) {
                drag->setDropAction(external ? Qt::CopyAction : Qt::MoveAction);
                drag->accept();
                return true;
            }
            drag->ignore();
            return true;
        }
        case QEvent::DragLeave:
            setDropHighlight(widget, false);
            break;
        case QEvent::Drop: {
            auto *dropEvent = static_cast<QDropEvent *>(event);
            setDropHighlight(widget, false);
            const bool ok = enabled && (watched == m_up ? canDropInto(target, dropEvent->mimeData()) : hasDropUrls(dropEvent->mimeData()));
            if (ok) {
                dropEvent->acceptProposedAction();
                dropInto(dropEvent->mimeData(), target);
                return true;
            }
            return false;
        }
        default:
            break;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void FilePanel::addPaths(const QStringList &paths, const QString &folder)
{
    if (addToSource(paths, folder))
        return;
    QStringList files;
    QStringList dirs;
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
        edit(QString(), files.first(), folder);
        return;
    }
    for (const QString &path : std::as_const(files)) {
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

void FilePanel::addFile(const QString &folder)
{
    QSettings settings;
    const QString path = QFileDialog::getOpenFileName(this, isSourceFolder(folder) ? tr("选择要添加的文件") : tr("选择要发送的文件"),
                                                      settings.value("files/lastDir").toString());
    if (path.isEmpty())
        return;
    settings.setValue("files/lastDir", QFileInfo(path).absolutePath());
    if (addToSource({path}, folder))
        return;
    edit(QString(), path, folder);
}

void FilePanel::addLocalFolder(const QString &folder)
{
    QSettings settings;
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择要添加的文件夹"), settings.value("files/lastDir").toString());
    if (dir.isEmpty())
        return;
    settings.setValue("files/lastDir", dir);
    if (addToSource({dir}, folder))
        return;
    const int added = importDirectory(dir, folder);
    if (added == 0)
        QMessageBox::information(this, tr("添加文件夹"), tr("「%1」中没有可添加的新文件").arg(QFileInfo(dir).fileName()));
}

int FilePanel::importDirectory(const QString &dir, const QString &folder)
{
    const QDir root(dir);
    if (!root.exists())
        return 0;
    {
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
    if (rootName.isEmpty())
        rootName = QDir::toNativeSeparators(root.absolutePath()).remove(QLatin1Char(':')).remove(QLatin1Char('\\')).remove(QLatin1Char('/'));
    if (rootName.isEmpty())
        rootName = tr("文件夹");
    rootName.replace(QLatin1Char('/'), QLatin1Char('_'));
    auto ensureFolder = [this](const QString &name, const QString &parent) {
        const QString created = m_store->addFolder(name, parent);
        return created.isEmpty() ? (parent.isEmpty() ? name : parent + QLatin1Char('/') + name) : created;
    };
    QSet<QString> known;
    for (int i = 0; i < m_store->count(); ++i)
        known.insert(QDir::cleanPath(m_store->at(i).path));
    const QString top = ensureFolder(rootName, folder);
    QHash<QString, QString> folderOf;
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
                    hidden = true;
                walked = walked.isEmpty() ? part : walked + QLatin1Char('/') + part;
                if (!folderOf.contains(walked) && !hidden)
                    folderOf.insert(walked, ensureFolder(part, parent));
                parent = folderOf.value(walked);
            }
            if (hidden) {
                folderOf.insert(key, QString());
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
    return added;
}

void FilePanel::newFolder(const QString &parent)
{
    if (newSourceFolder(parent))
        return;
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
}

void FilePanel::cancelRemoteSyncs(const QString &folder)
{
    const QString prefix = folder + QLatin1Char('/');
    auto matches = [&](const QString &f) { return f == folder || f.startsWith(prefix); };

    for (auto it = m_activeSyncs.begin(); it != m_activeSyncs.end();) {
        if (matches(it.key())) {
            const QString f = it.key();
            RemoteFolderSync *sync = it.value().data();
            it = m_activeSyncs.erase(it);
            m_syncingFolders.remove(f);
            m_syncNotes.remove(f);
            m_syncErrors.remove(f);
            m_lastRefresh.remove(f);
            if (sync) {
                sync->disconnect(this);
                sync->cancel();
                if (QObject *owner = sync->parent(); owner && owner != this)
                    owner->deleteLater();
            }
        } else {
            ++it;
        }
    }
    for (auto it = m_folderSaving.begin(); it != m_folderSaving.end();) {
        if (matches(it.key())) {
            const QString f = it.key();
            FolderSaveJob job = it.value();
            it = m_folderSaving.erase(it);
            m_syncNotes.remove(f);
            m_syncErrors.remove(f);
            if (RemoteFolderSync *sync = job.sync.data()) {
                sync->disconnect(this);
                sync->cancel();
                if (QObject *owner = sync->parent(); owner && owner != this)
                    owner->deleteLater();
            }
        } else {
            ++it;
        }
    }
}

void FilePanel::renameFolder(const QString &folder)
{
    if (renameSourceFolder(folder))
        return;
    bool ok = false;
    const QString oldName = FileStore::folderName(folder);
    const QString name = QInputDialog::getText(this, tr("重命名文件夹"), tr("新名称："), QLineEdit::Normal, oldName, &ok).trimmed();
    if (!ok || name.isEmpty() || name == oldName)
        return;
    if (name.contains(QLatin1Char('/'))) {
        QMessageBox::warning(this, tr("未重命名"), tr("文件夹名字里不能有 /"));
        return;
    }
    const QString parent = FileStore::folderParent(folder);
    const QString renamed = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
    if (!m_store->renameFolder(folder, name)) {
        QMessageBox::warning(this, tr("未重命名"), tr("这里已经有文件夹「%1」了").arg(name));
        return;
    }
    cancelRemoteSyncs(folder);
    followFolderRename(folder, renamed);
}

void FilePanel::followFolderRename(const QString &folder, const QString &renamed)
{
    remapFolderViews(folder, renamed);
    const QString oldPrefix = folder + QLatin1Char('/');
    QList<QPair<QString, qint64>> movedRefresh;
    for (auto it = m_lastRefresh.begin(); it != m_lastRefresh.end();) {
        if (it.key() == folder || it.key().startsWith(oldPrefix)) {
            movedRefresh.append({renamed + it.key().mid(folder.size()), it.value()});
            it = m_lastRefresh.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &item : std::as_const(movedRefresh))
        m_lastRefresh.insert(item.first, item.second);

    if (m_folder == folder || m_folder.startsWith(oldPrefix)) {
        m_folder = renamed + m_folder.mid(folder.size());
        refresh();
    }
}

void FilePanel::removeFolder(const QString &folder)
{
    if (removeSourceFolder(folder))
        return;
    removeAreaItems({folder}, {});
}

void FilePanel::removeAreaItems(const QStringList &folders, const QStringList &ids)
{
    QStringList fileIds = ids;
    QStringList caches;
    int saved = 0;
    int modified = 0;
    for (int i = 0; i < m_store->count(); ++i) {
        const FileEntry &entry = m_store->at(i);
        if (!inSelection(entry.folder, folders))
            continue;
        fileIds.append(entry.id);
        if (!entry.remote.isEmpty()) {
            const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
            if (!cache.isEmpty() && QFileInfo(entry.path).isFile()
                && QFileInfo(entry.path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath()) {
                caches.append(cache);
                ++saved;
                if (entry.remoteGone || entry.localCopyModified())
                    ++modified;
            }
        }
    }
    QStringList nested;
    for (const QString &f : m_store->folders())
        if (inSelection(f, folders))
            nested.append(f);

    const auto folder = folders.first();
    QString text;
    if (folders.size() > 1 || !ids.isEmpty() || isSourceFolder(folder)) {
        text = tr("从文件区移除选中的 %1 个文件夹和 %2 个文件？含子目录共 %3 个文件。关联和在线目录将断开，电脑和云端的原文件不受影响。")
                   .arg(folders.size()).arg(ids.size()).arg(fileIds.size());
    } else if (!fileIds.isEmpty()) {
        text = tr("删除文件夹「%1」？\n文件夹及其中 %n 个文件将从文件区移除，电脑上的原文件不受影响。", nullptr,
                  int(fileIds.size()))
                   .arg(FileStore::folderName(folder));
    } else if (nested.size() > 1) {
        text = tr("删除文件夹「%1」及其 %n 个子文件夹？", nullptr, int(nested.size() - 1))
                   .arg(FileStore::folderName(folder));
    } else {
        text = tr("删除文件夹「%1」？").arg(FileStore::folderName(folder));
    }
    if (saved > 0)
        text += QLatin1Char('\n') + tr("已保存到本机的 %n 个副本将一并删除。", nullptr, saved);
    if (modified > 0)
        text += QLatin1Char('\n') + tr("其中 %n 个本机副本有修改且未上传，修改将丢失。", nullptr, modified);

    QMessageBox box(QMessageBox::Question, tr("删除文件夹"), text, QMessageBox::Cancel, this);
    QPushButton *confirm = box.addButton(tr("删除"), QMessageBox::AcceptRole);
    confirm->setProperty("role", "danger");
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != confirm)
        return;

    for (const auto &root : folders)
        cancelRemoteSyncs(root);
    std::sort(nested.begin(), nested.end(), [](const QString &a, const QString &b) {
        return FileStore::folderDepth(a) > FileStore::folderDepth(b);
    });
    {
        const QSignalBlocker blocker(m_store);
        m_store->removeFiles(fileIds);
        for (const QString &f : std::as_const(nested)) {
            m_store->setFolderRemote(f, QString());
            m_store->removeFolder(f);
            m_lastRefresh.remove(f);
        }
    }
    for (const auto &root : folders)
        remapFolderViews(root);
    if (inSelection(m_folder, folders))
        m_folder = FileStore::folderParent(folder);
    m_store->notifyListingChanged();
    for (const QString &cache : std::as_const(caches)) {
        bool stillUsed = false;
        for (int i = 0; i < m_store->count() && !stillUsed; ++i)
            stillUsed = QFileInfo(m_store->at(i).path).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
        if (!stillUsed)
            QFile::remove(cache);
    }
}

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

    cancelRemoteSyncs(folder);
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
            m_store->removeFolder(f);
            m_lastRefresh.remove(f);
        }
    }
    remapFolderViews(folder);
    m_store->notifyListingChanged();
    for (const QString &cache : std::as_const(caches)) {
        bool stillUsed = false;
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
        entry.name = QFileInfo(newPath).completeBaseName();
    }

    QDialog dialog(this);
    dialog.setWindowTitle(index >= 0 ? tr("修改文件") : tr("添加文件"));

    auto *name = new QLineEdit(entry.name, &dialog);
    name->setPlaceholderText(tr("例如 固件"));
    auto *folder = new QComboBox(&dialog);
    folder->setEditable(true);
    folder->setInsertPolicy(QComboBox::NoInsert);
    // 关联 / 在线文件夹里的是真实文件：位置和路径跟着真实文件走，这里不能改；导入的文件也不能挪进那两种文件夹
    const bool source = index >= 0 && m_areaOps->fileKind(id) != FileAreaOps::Kind::Loose;
    for (const QString &existing : m_store->folders()) {
        if (!existing.isEmpty() && (source || !m_store->isSourceFolder(existing)))
            folder->addItem(existing);
    }
    folder->setCurrentText(entry.folder);
    folder->setEnabled(!source);
    folder->lineEdit()->setPlaceholderText(tr("可以不填；选一个，或者打个新名字"));
    // 真实文件的名称就是文件名：改了就改电脑上 / 在线位置的文件名
    const bool onlineFile = source && m_areaOps->fileKind(id) == FileAreaOps::Kind::Online;
    const QString realName = !source ? QString()
                             : onlineFile ? entry.remote.section(QLatin1Char('/'), -1) : QFileInfo(entry.path).fileName();
    if (source) {
        name->setText(realName);
        name->setToolTip(onlineFile ? tr("修改后在线位置中的文件将一并重命名") : tr("修改后电脑上的文件将一并重命名"));
    }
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
    path->setReadOnly(source);
    browse->setEnabled(!source);
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(path, 1);
    pathRow->addWidget(browse);

    auto *info = new QLabel(&dialog);
    info->setObjectName(QStringLiteral("editFileInfo"));
    info->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *tagError = new QLabel(&dialog);
    tagError->setProperty("role", "hintError");
    tagError->setWordWrap(true);

    auto refreshDialog = [&] {
        FileEntry probe;
        probe.path = path->text().trimmed();
        bool missing = false;
        info->setProperty("filePath", probe.path);
        info->setText(probe.path.isEmpty() ? tr("选择文件") : fileInfoText(probe, &missing));
        missing = missing || probe.path.isEmpty();
        info->setProperty("role", missing ? "hintError" : "commandContent");
        Theme::repolish(info);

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
    connect(path, &QLineEdit::textChanged, &dialog, refreshDialog);
    connect(tags, &QLineEdit::textChanged, &dialog, refreshDialog);
    refreshDialog();

    auto *form = new QFormLayout(&dialog);
    form->addRow(source ? tr("文件名") : tr("名称"), name);
    form->addRow(tr("文件夹"), folder);
    form->addRow(tr("标签"), tags);
    form->addRow(QString(), tagError);
    form->addRow(tr("文件"), pathRow);
    form->addRow(QString(), info);
    form->addRow(buttons);
    form->setSizeConstraint(QLayout::SetFixedSize);

    if (dialog.exec() != QDialog::Accepted)
        return;
    if (source) {
        // 标签照常改；名称改了就重命名真实文件(成功后文件区跟着改)，位置和路径不动
        entry.tags = FileStore::parseTags(tags->text());
        const int at = m_store->indexOf(id);
        if (at >= 0)
            m_store->update(at, entry);
        const QString newName = name->text().trimmed();
        if (!newName.isEmpty() && newName != realName) {
            QPointer<FilePanel> self = this;
            m_areaOps->renameFile(id, newName, [self](const QString &error) {
                if (self && !error.isEmpty())
                    QMessageBox::warning(self, tr("未重命名"), error);
            });
        }
        return;
    }
    entry.path = path->text().trimmed();
    entry.name = name->text().trimmed().isEmpty() ? QFileInfo(entry.path).fileName() : name->text().trimmed();
    entry.tags = FileStore::parseTags(tags->text());
    entry.folder = folder->currentText().trimmed();
    if (index >= 0)
        m_store->update(index, entry);
    else
        m_store->add(entry);
}

void FilePanel::openRemote(const QString &folderArg)
{
    const QString folder = placeTarget(folderArg);
    RemoteBrowserDialog dialog(m_remote, m_store, folder, this);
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

    for (int i = 0; i < m_items->count(); ++i) {
        QListWidgetItem *item = m_items->item(i);
        if (!item->data(FileBrowserDelegate::kIdRole).toString().isEmpty()
            || item->data(FileBrowserDelegate::kFolderRole).toString() != folder)
            continue;
        item->setData(FileBrowserDelegate::kSyncErrorRole, !error.isEmpty());
        if (!note.isEmpty()) {
            item->setData(FileBrowserDelegate::kMetaRole, note);
        } else {
            int count = 0;
            for (const QString &f : m_store->folders())
                count += !f.isEmpty() && FileStore::folderParent(f) == folder ? 1 : 0;
            for (int k = 0; k < m_store->count(); ++k)
                count += m_store->at(k).folder == folder ? 1 : 0;
            item->setData(FileBrowserDelegate::kMetaRole,
                          count == 0 && !m_lastRefresh.contains(folder) ? QString() : tr("%n 项", nullptr, count));
        }
        QString tip = m_store->folderRemote(folder).isEmpty() ? folder : tr("%1(在线文件夹)").arg(folder);
        if (!error.isEmpty())
            tip += QLatin1Char('\n') + tr("在线文件夹读取失败：%1\n可在右键菜单中单击「刷新」重试").arg(error);
        item->setToolTip(tip);
        break;
    }

    if (folder == m_folder) {
        updateFolderBar();
        updateStatus();
    }
}

// 在线文件夹里刚上传、新建、删除过：不受「30 秒内不重复读取」限制，马上重新读；正在读的等读完再读一次
void FilePanel::rereadAfterChange(const QString &changed)
{
    QString folder = changed;
    while (!folder.isEmpty() && m_store->folderRemote(folder).isEmpty())
        folder = FileStore::folderParent(folder);
    if (folder.isEmpty() || !m_store->folders().contains(folder))
        return;
    m_lastRefresh.remove(folder);
    if (m_syncingFolders.contains(folder)) {
        m_resyncAfter.insert(folder);
        return;
    }
    refreshRemoteFolder(folder, false);
}

void FilePanel::checksumFiles(const QStringList &ids)
{
    downloadForChecksum(ids, 0, [this, ids] { emit checksumFilesRequested(ids); });
}

void FilePanel::downloadForChecksum(const QStringList &ids, int index, std::function<void()> done)
{
    while (index < ids.size()) {
        const int at = m_store->indexOf(ids.at(index));
        if (at < 0) {
            ++index;
            continue;
        }
        const FileEntry entry = m_store->at(at);
        if (entry.remote.isEmpty() || QFileInfo(entry.path).isFile()) {
            ++index;
            continue;
        }
        showMessage(tr("正在下载在线文件以校验：%1").arg(entry.name));
        updateFromRemote(entry.id, [this, ids, index, done](const QString &error) {
            if (!error.isEmpty())
                showMessage(tr("在线文件下载失败：%1").arg(error), true);
            downloadForChecksum(ids, index + 1, done);
        });
        return;
    }
    done();
}

void FilePanel::checksumFolder(const QString &folder)
{
    auto finish = [this, folder] {
        QStringList ids;
        const QString prefix = folder + QLatin1Char('/');
        for (int i = 0; i < m_store->count(); ++i) {
            const FileEntry &entry = m_store->at(i);
            if (folder.isEmpty() || entry.folder == folder || entry.folder.startsWith(prefix))
                ids << entry.id;
        }
        downloadForChecksum(ids, 0, [this, folder] { emit checksumFolderRequested(folder); });
    };

    prepareChecksumFolders({folder}, finish);
}

void FilePanel::checksumSelected()
{
    const auto ids = selectedFileIds();
    const auto roots = selectedFolders();
    if (roots.isEmpty()) {
        if (!ids.isEmpty())
            checksumFiles(ids);
        return;
    }
    QStringList online;
    for (const auto &root : roots)
        if (m_store->isOnlineFolder(root))
            online.append(root);
    for (const auto &folder : m_store->folders())
        if (inSelection(folder, roots) && m_store->isSourceRoot(folder) && m_store->isOnlineFolder(folder)
            && !online.contains(folder))
            online.append(folder);
    if (!online.isEmpty() && QMessageBox::question(this, tr("校验…"),
            tr("校验会下载所选目录及其子目录中尚未缓存的在线文件，继续吗？"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    prepareChecksumFolders(online, [this, ids, roots] {
        QStringList files = ids;
        for (int i = 0; i < m_store->count(); ++i) {
            const auto &entry = m_store->at(i);
            if (inSelection(entry.folder, roots))
                files.append(entry.id);
        }
        files.removeDuplicates();
        if (files.isEmpty())
            showMessage(tr("所选文件夹中没有可校验的文件"));
        else
            checksumFiles(files);
    });
}

void FilePanel::prepareChecksumFolders(QStringList folders, std::function<void()> done)
{
    while (!folders.isEmpty() && !m_store->isOnlineFolder(folders.first()))
        folders.removeFirst();
    if (folders.isEmpty()) {
        done();
        return;
    }
    const auto folder = folders.takeFirst();
    const auto finish = [this, folders, done] { prepareChecksumFolders(folders, done); };

    // 子文件夹本身不直接记在线位置，用 onlineFolderRef 拼出它对应的在线路径
    const RemoteRef ref = RemoteRef::parse(m_store->onlineFolderRef(folder));
    QString error;
    // live=false：递归读取整个目录树，连同所有子文件夹
    RemoteFolderSync *sync = RemoteFolderSync::create(m_remote, ref, m_store, folder, this, &error, false);
    if (!sync) {
        showMessage(tr("无法读取在线文件夹：%1").arg(error), true);
        finish();
        return;
    }
    showMessage(tr("正在读取在线文件夹，完成后开始校验…"));
    connect(sync, &RemoteFolderSync::done, this,
            [this, finish](int, const QString &error, bool truncated) {
        if (!error.isEmpty())
            showMessage(tr("在线文件夹读取失败：%1").arg(error), true);
        else if (truncated)
            showMessage(tr("在线文件夹文件过多，只校验已读取的部分"), true);
        finish();
    });
    sync->start();
}

RemoteFolderSync *FilePanel::refreshRemoteFolder(const QString &folder, bool manual,
                                                std::function<void(const QString &)> done)
{
    const RemoteRef ref = RemoteRef::parse(m_store->onlineFolderRef(folder));
    if (!ref.isValid() || m_syncingFolders.contains(folder)) {
        if (done)
            done(!ref.isValid() ? tr("此文件夹没有关联在线位置") : tr("此文件夹正在刷新"));
        return nullptr;
    }
    constexpr qint64 kFreshMs = 30000;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!manual && m_lastRefresh.contains(folder) && now - m_lastRefresh.value(folder) < kFreshMs)
        return nullptr;
    QString error;
    // 手动刷新读取整棵目录树；自动 / 打开文件夹仍只读当前层，避免每次打开都拉整个网盘
    RemoteFolderSync *sync = RemoteFolderSync::create(m_remote, ref, m_store, folder, this, &error, !manual);
    if (!sync) {
        if (done)
            done(error);
        else if (manual)
            QMessageBox::warning(this, tr("无法读取"), error);
        else
            setSyncNote(folder, tr("无法读取"), error);
        return nullptr;
    }
    m_syncingFolders.insert(folder);
    m_activeSyncs.insert(folder, sync);
    setSyncNote(folder, tr("正在读取…"));
    connect(sync, &RemoteFolderSync::done, this,
            [this, sync, folder, manual, done](int added, const QString &error, bool truncated) {
        m_syncingFolders.remove(folder);
        if (m_activeSyncs.value(folder) == sync)
            m_activeSyncs.remove(folder);
        if (m_resyncAfter.remove(folder))
            QTimer::singleShot(0, this, [this, folder] { rereadAfterChange(folder); });
        if (error.isEmpty()) {
            const bool firstRead = !m_lastRefresh.contains(folder);
            m_lastRefresh.insert(folder, QDateTime::currentMSecsSinceEpoch());
            if (firstRead && m_folder == FileStore::folderParent(folder) && m_store->folders().contains(folder))
                scheduleRefresh();
        }
        const int removed = sync->removed();
        if (!error.isEmpty()) {
            setSyncNote(folder, tr("无法连接"), error);
            if (manual && !done)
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
        if (done)
            done(truncated && error.isEmpty() ? tr("文件过多，只刷新了已读取的部分") : error);
    });
    sync->start();
    return sync;
}

void FilePanel::updateFromRemote(const QString &id, std::function<void(const QString &)> done)
{
    auto fail = [this, done](const QString &error) {
        if (done)
            done(error);
        else
            QMessageBox::warning(this, tr("无法保存到本机"), error);
    };
    const int index = m_store->indexOf(id);
    if (index < 0 || m_updating.contains(id)) {
        if (done)
            done(index < 0 ? tr("文件区中没有此文件") : tr("此文件正在下载"));
        return;
    }
    const QString remote = m_store->at(index).remote;
    const RemoteRef ref = RemoteRef::parse(remote);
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
            [this, cid = connection->id](const QString &secret) { m_remote->updatePassword(cid, secret); });
    m_updating.insert(id);
    m_speed.remove(id);
    m_store->setProgress(id, {});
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

    auto *watchdog = new QTimer(fs);
    watchdog->setSingleShot(true);
    watchdog->setInterval(kDownloadStallMs);
    connect(fs, &RemoteFs::downloadProgress, watchdog, qOverload<>(&QTimer::start));
    connect(watchdog, &QTimer::timeout, fs, [fs] {
        emit fs->downloaded(QString(), QString(),
                            tr("连接中断：%1 秒内没有收到数据，在线位置可能已关闭或网络已断开").arg(kDownloadStallMs / 1000));
        fs->cancel();
    });
    watchdog->start();

    connect(fs, &RemoteFs::downloaded, this, [this, fs, id, remote, done](const QString &, const QString &localFile, const QString &error) {
        disconnect(fs, &RemoteFs::downloaded, this, nullptr);
        fs->deleteLater();
        m_updating.remove(id);
        if (m_pendingSync.contains(id) && !m_syncTimer->isActive())
            m_syncTimer->start();
        m_speed.remove(id);
        m_store->clearProgress(id);
        const int at = m_store->indexOf(id);
        QString result = error;
        if (result.isEmpty() && (at < 0 || m_store->at(at).remote != remote))
            result = tr("下载期间文件区中的在线文件已变化");
        if (result.isEmpty() && !QFileInfo(localFile).isFile())
            result = tr("下载完成，但找不到本机副本");
        if (result.isEmpty()) {
            FileEntry entry = m_store->at(at);
            entry.path = localFile;
            entry.markSaved();
            entry.remoteGone = false;
            m_store->update(at, entry);
            m_store->setSyncState(id, FileEntry::SyncState::Idle);
        } else {
            scheduleRefresh();
        }
        if (done)
            done(result);
        else if (!result.isEmpty())
            QMessageBox::warning(this, tr("无法保存到本机"), tr("下载失败：%1").arg(result));
    });
    fs->download(ref.path, RemoteConnectionStore::cachePath(ref));
}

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
    if (m_folderSaving.contains(folder)) {
        FolderSaveJob &job = m_folderSaving[folder];
        if (RemoteFolderSync *sync = job.sync.data()) {
            sync->disconnect(this);
            sync->cancel();
            if (QObject *owner = sync->parent(); owner && owner != this)
                owner->deleteLater();
            m_folderSaving.remove(folder);
            setSyncNote(folder, tr("已停止"));
            QTimer::singleShot(6000, this, [this, folder] {
                if (!m_folderSaving.contains(folder) && !m_syncingFolders.contains(folder) && !m_syncErrors.contains(folder))
                    setSyncNote(folder, QString());
            });
            updateFolderBar();
            return;
        }
        job.cancelled = true;
        setSyncNote(folder, tr("正在停止…"));
        return;
    }
    const RemoteRef ref = RemoteRef::parse(m_store->folderRemote(folder));
    if (!ref.isValid())
        return;
    QString error;
    RemoteFolderSync *sync = RemoteFolderSync::create(m_remote, ref, m_store, folder, this, &error);
    if (!sync) {
        QMessageBox::warning(this, tr("无法保存到本机"), error);
        return;
    }
    m_folderSaving.insert(folder, {});
    m_folderSaving[folder].sync = sync;
    setSyncNote(folder, tr("正在读取文件夹…"));
    updateFolderBar();
    connect(sync, &RemoteFolderSync::progress, this, [this, folder](int, int files) {
        if (m_folderSaving.contains(folder))
            setSyncNote(folder, tr("正在读取文件夹… 已找到 %n 个文件", nullptr, files));
    });
    connect(sync, &RemoteFolderSync::done, this, [this, folder](int, const QString &error, bool truncated) {
        if (!m_folderSaving.contains(folder))
            return;
        FolderSaveJob &job = m_folderSaving[folder];
        job.sync = nullptr;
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
            if (!m_folderSaving.contains(folder) && !m_syncingFolders.contains(folder) && !m_syncErrors.contains(folder))
                setSyncNote(folder, QString());
        });
        updateFolderBar();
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
        QTimer::singleShot(0, this, [this, folder] {
            if (m_folderSaving.contains(folder))
                saveNextInFolder(folder);
        });
    });
}

void FilePanel::releaseFolderLocally(const QString &folder)
{
    const FolderSaveState state = folderSaveState(folder);
    if (state.saved == 0)
        return;
    if (QMessageBox::question(this, tr("释放本机副本"),
                              tr("释放文件夹「%1」中已同步的本机副本？\n有本机修改或正在传输的文件会保留。")
                                  .arg(FileStore::folderName(folder)))
        != QMessageBox::Yes)
        return;
    const QString prefix = folder + QLatin1Char('/');
    int failed = 0;
    {
        const QSignalBlocker blocker(m_store);
        for (int i = 0; i < m_store->count(); ++i) {
            const FileEntry entry = m_store->at(i);
            if (entry.remote.isEmpty() || entry.remoteGone || (entry.folder != folder && !entry.folder.startsWith(prefix)))
                continue;
            if (m_updating.contains(entry.id) || m_ops->busy(entry.id) || entry.localCopyModified())
                continue;
            const QString cache = RemoteConnectionStore::cachePath(RemoteRef::parse(entry.remote));
            if (!QFileInfo(entry.path).isFile() || QFileInfo(entry.path).absoluteFilePath() != QFileInfo(cache).absoluteFilePath())
                continue;
            if (QFile::remove(cache)) {
                FileEntry released = entry;
                released.savedAt = 0;
                m_store->update(i, released);
            } else {
                ++failed;
            }
        }
    }
    m_store->notifyListingChanged();
    if (failed > 0)
        QMessageBox::warning(this, tr("释放本机副本"), tr("%n 个文件无法删除", nullptr, failed));
}

void FilePanel::releaseLocalCopy(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const FileEntry entry = m_store->at(index);
    if (m_updating.contains(id) || m_ops->busy(id) || entry.localCopyModified())
        return;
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
    m_store->update(index, released);
}

void FilePanel::uploadBack(const QString &id, bool quiet)
{
    const int index = m_store->indexOf(id);
    if (index < 0 || m_updating.contains(id) || m_ops->busy(id))
        return;
    FileEntry started = m_store->at(index);
    started.markSaved();
    m_pendingSync.remove(id);
    m_updating.insert(id);
    m_store->setSyncState(id, FileEntry::SyncState::Uploading);
    if (!quiet)
        showMessage(tr("正在上传…"), false);
    m_ops->upload(id, [this, id, quiet, started](const QString &error) {
        m_updating.remove(id);
        const int at = m_store->indexOf(id);
        if (at < 0)
            return;
        const FileEntry current = m_store->at(at);
        if (current.path != started.path || current.remote != started.remote)
            return;
        if (!current.remoteGone && started.localCopyModified()) {
            queueSync(id);
            return;
        }
        m_pendingSync.remove(id);
        m_store->setSyncState(id, error.isEmpty() ? FileEntry::SyncState::Idle : FileEntry::SyncState::Failed);
        const QString name = current.name;
        if (error.isEmpty())
            showMessage(tr("已同步「%1」到在线位置").arg(name), false);
        else if (quiet)
            showMessage(tr("「%1」同步到在线位置失败：%2").arg(name, error), true);
        else
            QMessageBox::warning(this, tr("无法上传"), tr("上传失败：%1").arg(error));
    });
}

void FilePanel::syncFolderToRemote(const QString &folder)
{
    const QString prefix = folder + QLatin1Char('/');
    for (int i = 0; i < m_store->count(); ++i) {
        const FileEntry &e = m_store->at(i);
        if ((e.folder == folder || e.folder.startsWith(prefix)) && RemoteRef::parse(e.remote).isValid() && !e.remoteGone
            && e.localCopyModified())
            uploadBack(e.id, true);
    }
}

void FilePanel::updateWatchedCopies()
{
    QStringList wanted;
    for (int i = 0; i < m_store->count() && wanted.size() < 2000; ++i) {
        const FileEntry &e = m_store->at(i);
        if (RemoteRef::parse(e.remote).isValid() && QFileInfo(e.path).isFile())
            wanted.append(e.path);
    }
    const QStringList watched = m_watcher->files();
    QStringList stale;
    for (const QString &path : watched)
        if (!wanted.contains(path)) stale.append(path);
    if (!stale.isEmpty())
        m_watcher->removePaths(stale);
    QStringList fresh;
    for (const QString &path : std::as_const(wanted))
        if (!watched.contains(path)) fresh.append(path);
    if (!fresh.isEmpty())
        m_watcher->addPaths(fresh);
}

void FilePanel::queueSync(const QString &id)
{
    m_pendingSync.insert(id);
    if (!m_updating.contains(id))
        m_store->setSyncState(id, FileEntry::SyncState::Pending);
    m_syncTimer->start();
}

void FilePanel::localCopyChanged(const QString &path)
{
    // 有的编辑器保存时先删再建：文件还在就重新盯上
    if (QFileInfo(path).isFile() && !m_watcher->files().contains(path))
        m_watcher->addPath(path);
    for (int i = 0; i < m_store->count(); ++i) {
        const FileEntry &e = m_store->at(i);
        if (e.path == path && RemoteRef::parse(e.remote).isValid() && !e.remoteGone && e.localCopyModified())
            queueSync(e.id);
    }
    scheduleRefresh();
}

void FilePanel::remove(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    if (m_areaOps->fileKind(id) != FileAreaOps::Kind::Loose) {
        deleteFiles({id});
        return;
    }
    const FileEntry entry = m_store->at(index);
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

void FilePanel::showMissingFiles()
{
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("查看失效文件"));
    dialog->resize(680, 400);
    auto *layout = new QVBoxLayout(dialog);
    auto *status = new QLabel(dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *list = new QTreeWidget(dialog);
    list->setObjectName("missingFileList");
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setHeaderLabels({tr("文件名"), tr("所在文件夹"), tr("原路径")});
    list->setColumnWidth(0, 180);
    list->setColumnWidth(1, 140);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setTextElideMode(Qt::ElideMiddle);
    layout->addWidget(list);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto *all = buttons->addButton(tr("全选"), QDialogButtonBox::ActionRole);
    auto *find = buttons->addButton(tr("在文件夹中查找…"), QDialogButtonBox::ActionRole);
    find->setObjectName("findMissingFiles");
    auto *remove = buttons->addButton(tr("移除所选记录…"), QDialogButtonBox::ActionRole);
    remove->setObjectName("removeMissingFiles");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    connect(all, &QPushButton::clicked, list, &QTreeWidget::selectAll);
    const auto updateButtons = [=] {
        const bool selected = !list->selectedItems().isEmpty();
        find->setEnabled(selected);
        remove->setEnabled(selected);
        all->setEnabled(list->topLevelItemCount() > 0);
    };
    connect(list, &QTreeWidget::itemSelectionChanged, dialog, updateButtons);

    // 只管理普通本地引用。关联目录由同步维护，在线文件没有缓存也仍然有效。
    const auto missing = [this](const FileEntry &entry) {
        return entry.remote.isEmpty() && !m_store->isSourceFolder(entry.folder) && !QFileInfo(entry.path).isFile();
    };
    const auto refresh = [=] {
        list->clear();
        for (int i = 0; i < m_store->count(); ++i) {
            const auto &entry = m_store->at(i);
            if (!missing(entry))
                continue;
            auto *row = new QTreeWidgetItem(list, {entry.name.isEmpty() ? entry.fileName() : entry.name,
                                                  entry.folder.isEmpty() ? tr("文件区") : entry.folder,
                                                  QDir::toNativeSeparators(entry.path)});
            row->setData(0, Qt::UserRole, entry.id);
            row->setData(2, Qt::UserRole, entry.path);
            for (int col = 0; col < 3; ++col)
                row->setToolTip(col, row->text(col));
        }
        status->setText(list->topLevelItemCount() == 0 ? tr("没有失效文件")
                        : tr("共 %1 个失效文件。选中后可查找新位置或移除记录。").arg(list->topLevelItemCount()));
        updateButtons();
    };
    const auto selection = [list] {
        QList<FileEntry> entries;
        for (auto *row : list->selectedItems()) {
            FileEntry entry;
            entry.id = row->data(0, Qt::UserRole).toString();
            entry.path = row->data(2, Qt::UserRole).toString();
            entries.append(entry);
        }
        return entries;
    };
    // 选择目录、查找和确认期间，原文件可能已经恢复，文件区也可能已切换。
    const auto stillMissing = [this, missing](const FileEntry &old) {
        const int index = m_store->indexOf(old.id);
        return index >= 0 && m_store->at(index).path == old.path && missing(m_store->at(index)) ? index : -1;
    };
    connect(remove, &QPushButton::clicked, dialog, [=] {
        const auto entries = selection();
        if (QMessageBox::question(dialog, tr("移除失效记录"),
                tr("从文件区移除选中的 %1 条记录？不会删除磁盘文件。记录的标签将丢失，引用这些记录的流程可能失效。")
                    .arg(entries.size()), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        QStringList ids;
        for (const auto &entry : entries)
            if (stillMissing(entry) >= 0)
                ids.append(entry.id);
        m_store->removeFiles(ids);
        refresh();
    });
    connect(find, &QPushButton::clicked, dialog, [=] {
        const auto entries = selection();
        const auto folder = QFileDialog::getExistingDirectory(dialog, tr("选择查找目录"), QDir::homePath());
        if (folder.isEmpty())
            return;
        list->setEnabled(false);
        buttons->setEnabled(false);
        status->setText(tr("正在查找…"));
        auto *watcher = new QFutureWatcher<FileStore::Relink>(dialog);
        connect(watcher, &QFutureWatcherBase::finished, dialog, [=] {
            const auto result = watcher->result();
            watcher->deleteLater();
            list->setEnabled(true);
            buttons->setEnabled(true);
            int count = 0;
            if (!result.stopped) {
                const QSignalBlocker blocker(m_store);
                for (const auto &[row, path] : result.found) {
                    const int index = stillMissing(entries.at(row));
                    if (index < 0 || !QFileInfo(path).isFile())
                        continue;
                    FileEntry entry = m_store->at(index);
                    entry.path = path;
                    m_store->update(index, entry);
                    ++count;
                }
            }
            if (count)
                m_store->notifyListingChanged();
            refresh();
            status->setText(result.stopped ? tr("查找范围过大，未更改关联。请选择更小的文件夹。")
                            : tr("已重新关联 %1 个文件，%2 个同名文件无法确定位置。未找回的文件仍在列表中。")
                                  .arg(count).arg(result.ambiguous.size()));
        });
        watcher->setFuture(QtConcurrent::run([entries, folder] {
            FileStore snapshot;
            snapshot.addMany(entries);
            return snapshot.findMissingIn(folder);
        }));
    });
    refresh();
    dialog->open();
}

QStringList FilePanel::selectedFileIds() const
{
    QStringList ids;
    for (QListWidgetItem *item : m_items->selectedItems()) {
        const QString id = item->data(FileBrowserDelegate::kIdRole).toString();
        if (!id.isEmpty())
            ids.append(id);
    }
    return ids;
}

QStringList FilePanel::selectedFolders() const
{
    QStringList folders;
    for (auto *item : m_items->selectedItems()) {
        const auto path = item->data(FileBrowserDelegate::kFolderRole).toString();
        if (!path.isEmpty())
            folders.append(path);
    }
    return folders;
}

void FilePanel::setSelecting(bool on)
{
    if (m_selecting == on) {
        if (!on && !m_items->selectedItems().isEmpty()) {
            m_items->clearSelection();
            refreshSelection();
        }
        return;
    }
    m_selecting = on;
    m_items->setSelectionMode(on ? QAbstractItemView::MultiSelection : QAbstractItemView::ExtendedSelection);
    if (!on)
        m_items->clearSelection();
    refreshSelection();
}

void FilePanel::refreshSelection()
{
    const int count = int(m_items->selectedItems().size());
    const bool showBar = m_selecting || count > 1;
    m_normalBar->setVisible(!showBar);
    m_selectBar->setVisible(showBar);

    const bool allVisibleSelected = count > 0 && count == m_items->count();
    m_selectAll->setText(allVisibleSelected ? tr("全不选") : tr("全选"));
    m_selectAll->setEnabled(m_items->count() > 0);
    m_checksumSelected->setEnabled(count > 0);
    m_moveSelected->setEnabled(count > 0);
    m_deleteSelected->setEnabled(count > 0);
    m_deleteSelected->setText(count > 0 ? tr("删除 %1 个").arg(count) : tr("删除"));
}

bool FilePanel::populateMoveMenu(QMenu *menu)
{
    if (!menu)
        return false;
    const QStringList ids = selectedFileIds();
    const QStringList roots = selectedFolders();
    if (ids.isEmpty() && roots.isEmpty())
        return false;
    for (const auto &root : roots) {
        if (isSourceFolder(root) && !m_store->isSourceRoot(root)) {
            QMessageBox::information(this, tr("移动到"), tr("关联或在线目录中的子文件夹不能在文件区中移动。"));
            return false;
        }
    }
    // 只有导入的零散文件能挪，且只能挪进普通文件夹(关联 / 在线文件夹里是真实文件)
    if (std::any_of(ids.cbegin(), ids.cend(), [this](const QString &id) { return m_areaOps->fileKind(id) != FileAreaOps::Kind::Loose; })) {
        QMessageBox::information(this, tr("移动到"), tr("关联文件夹、在线文件夹中的文件是真实文件，不能在文件区中移动。"
                                                        "请只选择导入的文件"));
        return false;
    }
    QStringList folders = m_store->folders();
    folders.removeAll(QString());
    folders.erase(std::remove_if(folders.begin(), folders.end(), [this, &roots](const QString &f) { return m_store->isSourceFolder(f) || inSelection(f, roots); }),
                  folders.end());
    auto addTarget = [this, menu](const QString &text, const QString &target) {
        QAction *action = menu->addAction(text, this, [this, target] { moveSelectionTo(target); });
        action->setData(target);
    };
    for (const QString &folder : std::as_const(folders)) {
        const QString shown = QString(FileStore::folderDepth(folder) * 2, QLatin1Char(' ')) + FileStore::folderName(folder);
        addTarget(shown, folder);
    }
    if (!folders.isEmpty())
        menu->addSeparator();
    addTarget(tr("未分类"), QString());
    addTarget(tr("新建文件夹…"), QStringLiteral("\n"));
    return true;
}

void FilePanel::moveSelected()
{
    QMenu menu(this);
    if (!populateMoveMenu(&menu))
        return;
    menu.exec(m_moveSelected->mapToGlobal(QPoint(0, m_moveSelected->height())));
}

void FilePanel::moveSelectionTo(QString target)
{
    const QStringList ids = selectedFileIds();
    const QStringList roots = selectedFolders();
    if (ids.isEmpty() && roots.isEmpty())
        return;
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
    // 先检查整批目标，避免出现同名冲突时只移走了一部分。
    const auto existing = m_store->folders();
    if (isSourceFolder(target) || (!target.isEmpty() && !existing.contains(target)))
        return;
    for (const auto &root : roots) {
        const auto name = FileStore::folderName(root);
        const auto dest = target.isEmpty() ? name : target + '/' + name;
        if (!existing.contains(root) || (isSourceFolder(root) && !m_store->isSourceRoot(root)))
            return;
        if (dest != root && existing.contains(dest)) {
            QMessageBox::warning(this, tr("未移动"), tr("那里已经有一个叫「%1」的文件夹了").arg(name));
            return;
        }
    }
    {
        const QSignalBlocker blocker(m_store);
        for (const auto &root : roots) {
            if (FileStore::folderParent(root) == target)
                continue;
            const auto name = FileStore::folderName(root);
            cancelRemoteSyncs(root);
            if (m_store->moveFolder(root, target))
                followFolderRename(root, target.isEmpty() ? name : target + '/' + name);
        }
        for (const auto &id : ids)
            m_store->moveToFolder(id, target);
    }
    setSelecting(false);
    m_store->notifyListingChanged();
}

void FilePanel::deleteSelected()
{
    const auto ids = selectedFileIds();
    const auto roots = selectedFolders();
    if (roots.isEmpty() && ids.isEmpty())
        return;
    if (roots.isEmpty() || isSourceFolder(FileStore::folderParent(roots.first())))
        deleteFiles(ids, roots);
    else
        removeAreaItems(roots, ids);
    setSelecting(false);
}
