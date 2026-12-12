#include "ui/filebrowsertile.h"

#include "ui/breadcrumb.h"

#include <QDir>
#include <QApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "data/filestore.h"
#include "ui/theme.h"
#include "ui/thumbnailcache.h"

FileBrowserTile::FileBrowserTile(const QString &title, FileStore *files, QWidget *parent)
    : Tile(title, parent), m_files(files), m_up(new QToolButton(this)), m_path(new Breadcrumb(this)),
      m_search(new QLineEdit(this)), m_favorites(new QToolButton(this)), m_grid(new QToolButton(this)),
      m_list(new QToolButton(this)), m_items(new QListWidget(this)), m_status(new QLabel(this)),
      m_messageTimer(new QTimer(this))
{
    Theme::setButtonIcon(m_up, QStringLiteral("arrow-up"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    m_up->setToolTip(tr("上一级文件夹"));
    m_up->setAutoRaise(true);
    connect(m_up, &QToolButton::clicked, this, [this] { openFolder(FileStore::folderParent(m_folder)); });
    // 点路径里的哪一段就到哪一层
    connect(m_path, &Breadcrumb::activated, this, [this](int depth) {
        const QStringList parts = m_folder.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        openFolder(parts.mid(0, depth).join(QLatin1Char('/')));
    });

    m_search->setPlaceholderText(tr("搜索文件"));
    m_search->setClearButtonEnabled(true);
    m_search->setToolTip(tr("按名称、标签或文件名搜索整个文件区"));
    m_search->setMaximumWidth(180);
    connect(m_search, &QLineEdit::textChanged, this, &FileBrowserTile::refresh);

    m_favorites->setCheckable(true);
    m_favorites->setAutoRaise(true);
    m_favorites->setToolTip(tr("仅显示收藏的文件"));
    m_favorites->setIconSize(QSize(14, 14));
    connect(m_favorites, &QToolButton::toggled, this, [this](bool on) {
        m_favoritesOnly = on;
        updateFavoritesIcon();
        refresh();
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &FileBrowserTile::updateFavoritesIcon);
    updateFavoritesIcon();

    for (QToolButton *button : {m_grid, m_list}) {
        button->setCheckable(true);
        button->setAutoRaise(true);
    }
    Theme::setButtonIcon(m_grid, QStringLiteral("view-grid"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    Theme::setButtonIcon(m_list, QStringLiteral("view-list"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    m_grid->setToolTip(tr("方格视图(按住 Ctrl 滚动滚轮调整大小)"));
    m_list->setToolTip(tr("列表视图"));
    connect(m_grid, &QToolButton::clicked, this, [this] { setView(View::Grid); });
    connect(m_list, &QToolButton::clicked, this, [this] { setView(View::List); });

    // 跟侧边栏文件区一样的两个按钮：添加电脑上的文件 / 文件夹(弹菜单)、在线位置。
    // 界面里头一个框式的按钮(底色、边框都在 theme.qss 里按这个 objectName 定义)
    auto makeBoxButton = [this](const QString &icon, const QString &tip) {
        auto *button = new QToolButton(this);
        button->setToolTip(tip);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setFixedHeight(m_search->sizeHint().height());
        Theme::setButtonIcon(button, icon, QStringLiteral("iconText"), 14, QStringLiteral("accent"));
        return button;
    };
    m_add = makeBoxButton(QStringLiteral("plus"),
                          tr("添加电脑上的文件或文件夹(固件、配置文件……添加后终端和流程均可选用)"));
    m_add->setObjectName(QStringLiteral("addFiles"));
    m_add->setPopupMode(QToolButton::InstantPopup);
    auto *addMenu = new QMenu(m_add);
#ifdef Q_OS_MACOS
    connect(addMenu->addAction(tr("添加文件或文件夹…")), &QAction::triggered, this,
            [this] { emit addFilesRequested(m_folder); });
#else
    connect(addMenu->addAction(tr("添加文件…")), &QAction::triggered, this,
            [this] { emit addFilesRequested(m_folder); });
    connect(addMenu->addAction(tr("添加文件夹…")), &QAction::triggered, this,
            [this] { emit addFolderRequested(m_folder); });
#endif
    addMenu->addSeparator();
    QAction *linkAction = addMenu->addAction(tr("关联本机文件夹…"));
    linkAction->setObjectName(QStringLiteral("linkLocalFolder"));
    linkAction->setToolTip(tr("文件区中的文件夹跟随电脑上的目录：新增、删除的文件自动同步"));
    connect(linkAction, &QAction::triggered, this, [this] { emit linkFolderRequested(m_folder); });
    // 关联 / 在线文件夹里只能添加真实文件，不能再关联别的目录(三种文件不混放)
    connect(addMenu, &QMenu::aboutToShow, this,
            [this, linkAction] { linkAction->setVisible(!m_files->isSourceFolder(m_folder)); });
    m_add->setMenu(addMenu);
    m_remote = makeBoxButton(QStringLiteral("cloud"),
                             tr("在线位置：连接 WebDAV 等在线位置，将其中的文件添加到文件区"));
    m_remote->setObjectName(QStringLiteral("remoteLocations"));
    connect(m_remote, &QToolButton::clicked, this, [this] { emit remoteRequested(m_folder); });

    m_items->setObjectName(QStringLiteral("fileBrowserList"));
    m_items->setItemDelegate(new FileBrowserDelegate(m_items));
    m_items->setFrameShape(QFrame::NoFrame);
    m_items->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_items->setMouseTracking(true);
    m_items->viewport()->setAttribute(Qt::WA_Hover);
    m_items->setSelectionMode(QAbstractItemView::SingleSelection);
    m_items->setUniformItemSizes(true);
    m_items->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_items->viewport()->installEventFilter(this);
    m_items->installEventFilter(this);
    connect(m_items, &QListWidget::itemActivated, this, &FileBrowserTile::activate);

    m_status->setProperty("role", "note");
    m_messageTimer->setSingleShot(true);
    connect(m_messageTimer, &QTimer::timeout, this, [this] {
        m_message.clear();
        updateStatus();
    });

    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(6);
    auto *bar = new QHBoxLayout;
    bar->setSpacing(4);
    bar->addWidget(m_up);
    bar->addWidget(m_path, 1);
    bar->addWidget(m_search);
    bar->addWidget(m_favorites);
    bar->addWidget(m_grid);
    bar->addWidget(m_list);
    bar->addWidget(m_add);
    bar->addWidget(m_remote);
    // 右上角是控件的 ✕(鼠标移上来才显示，浮在内容上面)：给它留出位置，最后一个按钮不压在它底下
    bar->addSpacing(30);
    layout->addLayout(bar);
    layout->addWidget(m_items, 1);
    layout->addWidget(m_status);
    setContent(content);

    m_refreshCooldown = new QTimer(this);
    m_refreshCooldown->setSingleShot(true);
    m_refreshCooldown->setInterval(50);
    connect(m_refreshCooldown, &QTimer::timeout, this, [this] {
        if (m_dirty) {
            refresh();
            m_refreshCooldown->start();
        }
    });
    // 缩略图生成好了：重画看得见的部分就行
    connect(ThumbnailCache::instance(), &ThumbnailCache::ready, m_items->viewport(), [this] { m_items->viewport()->update(); });
    if (m_files) {
        connect(m_files, &FileStore::listingChanged, this, &FileBrowserTile::scheduleRefresh);
        connect(m_files, &FileStore::tagsChanged, this, [this](const QString &id, const QStringList &tags) {
            auto *item = m_fileItems.value(id);
            const QString search = m_search->text().trimmed();
            if (!search.isEmpty()) {
                const int index = m_files->indexOf(id);
                const bool matches = index >= 0 && (!m_favoritesOnly || m_files->at(index).favorite)
                                     && FileStore::matches(m_files->at(index), search);
                if (matches != (item != nullptr)) {
                    scheduleRefresh();
                    return;
                }
            }
            if (item)
                FileBrowserDelegate::setItemTags(item, tags);
        });
        connect(m_files, &FileStore::syncStateChanged, this, [this](const QString &id, FileEntry::SyncState state) {
            if (auto *item = m_fileItems.value(id))
                FileBrowserDelegate::setItemSyncState(item, state);
        });
        // 保存到本机的进度：只改那一项(不重新列)；保存完 / 失败了重新列，换回大小和图标
        connect(m_files, &FileStore::progressChanged, this, [this](const QString &id) {
            if (!m_files->hasProgress(id)) {
                refresh();
                return;
            }
            for (int i = 0; i < m_items->count(); ++i) {
                QListWidgetItem *item = m_items->item(i);
                if (item->data(kIdRole).toString() != id)
                    continue;
                const FileStore::Progress progress = m_files->progress(id);
                item->setData(kProgressRole, progress.total > 0 ? double(progress.received) / double(progress.total) : -1.0);
                item->setData(kMetaRole, m_files->progressText(id));
            }
        });
        // 收藏只改那一项的星标；只看收藏时才要重新列
        connect(m_files, &FileStore::favoriteChanged, this, [this](const QString &id, bool favorite) {
            if (m_favoritesOnly) {
                refresh();
                return;
            }
            for (int i = 0; i < m_items->count(); ++i) {
                if (m_items->item(i)->data(kIdRole).toString() == id) {
                    m_items->item(i)->setData(kFavoriteRole, favorite);
                    break;
                }
            }
        });
    }
    applyView();
    refresh();
}

void FileBrowserTile::setView(View view)
{
    m_view = view;
    applyView();
}

void FileBrowserTile::applyView()
{
    auto *delegate = static_cast<FileBrowserDelegate *>(m_items->itemDelegate());
    m_grid->setChecked(m_view == View::Grid);
    m_list->setChecked(m_view == View::List);
    FileBrowserDelegate::applyView(m_items, delegate, m_view, m_thumbSize);
}

// 「只看收藏」打开时是实心的星
void FileBrowserTile::updateFavoritesIcon()
{
    m_favorites->setIcon(Theme::icon(m_favoritesOnly ? QStringLiteral("star-filled") : QStringLiteral("star"),
                                     m_favoritesOnly ? QStringLiteral("warning") : QStringLiteral("mutedText"), 14,
                                     QStringLiteral("warning")));
}

void FileBrowserTile::setThumbSize(int size)
{
    size = qBound(FileBrowserDelegate::kMinThumb, size, FileBrowserDelegate::kMaxThumb);
    if (size == m_thumbSize)
        return;
    m_thumbSize = size;
    applyView();
}

void FileBrowserTile::openFolder(const QString &folder)
{
    m_folder = folder;
    if (!m_search->text().isEmpty()) {
        const QSignalBlocker block(m_search);
        m_search->clear();
    }
    refresh();
    if (!m_folder.isEmpty() && m_files && !m_files->folderRemote(m_folder).isEmpty())
        emit folderOpened(m_folder);
}

void FileBrowserTile::scheduleRefresh()
{
    if (!m_folder.isEmpty() && m_files) {
        const QStringList folders = m_files->folders();
        while (!m_folder.isEmpty() && !folders.contains(m_folder))
            m_folder = FileStore::folderParent(m_folder);
    }
    if (m_refreshCooldown && m_refreshCooldown->isActive()) {
        m_dirty = true;
        return;
    }
    refresh();
    if (m_refreshCooldown)
        m_refreshCooldown->start();
}

void FileBrowserTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    if (m_dirty)
        refresh();
}

void FileBrowserTile::refresh()
{
    m_dirty = false;
    const QString selectedId = m_items->currentItem() ? m_items->currentItem()->data(kIdRole).toString() : QString();
    m_fileItems.clear();
    m_items->clear();
    if (!m_files) {
        updateStatus();
        return;
    }
    // 当前文件夹删掉了(或改了名)：退到还在的那一层
    const QStringList folders = m_files->folders();
    while (!m_folder.isEmpty() && !folders.contains(m_folder))
        m_folder = FileStore::folderParent(m_folder);

    const QString search = m_search->text().trimmed();
    const bool flat = !search.isEmpty() || m_favoritesOnly;  // 搜索、只看收藏时不分文件夹
    m_up->setEnabled(!flat && !m_folder.isEmpty());
    if (!search.isEmpty())
        m_path->setText(tr("搜索「%1」").arg(search));
    else if (m_favoritesOnly)
        m_path->setText(tr("收藏的文件"));
    else
        m_path->setPath(tr("文件区"), m_folder.split(QLatin1Char('/'), Qt::SkipEmptyParts));

    // 文件夹在前
    if (!flat) {
        QStringList children;
        for (const QString &folder : folders) {
            if (!folder.isEmpty() && FileStore::folderParent(folder) == m_folder)
                children.append(folder);
        }
        for (const QString &folder : std::as_const(children)) {
            // 里面直接有几项(子文件夹 + 文件)，跟侧边栏文件区一致。在线文件夹是展开时才读的，
            // 下面几层的文件不一定读过，所以不往下数；还没读过(什么都没有)的不写数
            int count = 0;
            for (const QString &f : folders)
                count += !f.isEmpty() && FileStore::folderParent(f) == folder ? 1 : 0;
            for (int i = 0; i < m_files->count(); ++i)
                count += m_files->at(i).folder == folder ? 1 : 0;
            const QString remote = m_files->folderRemote(folder);
            auto *item = new QListWidgetItem(FileStore::folderName(folder), m_items);
            item->setData(kFolderRole, folder);
            item->setData(FileBrowserDelegate::kOnlineFolderRole, !remote.isEmpty());
            item->setData(kMetaRole, count == 0 && !remote.isEmpty() ? QString() : tr("%n 项", nullptr, count));
            const QString localDir = m_files->folderLocalPath(folder);
            item->setData(FileBrowserDelegate::kLinkedFolderRole, !localDir.isEmpty());
            item->setToolTip(!localDir.isEmpty() ? tr("%1\n关联本机目录：%2").arg(folder, QDir::toNativeSeparators(localDir))
                             : remote.isEmpty()  ? folder
                                                 : tr("%1(在线文件夹)").arg(folder));
        }
    }

    QList<int> files;
    for (int i = 0; i < m_files->count(); ++i) {
        const FileEntry &entry = m_files->at(i);
        if (m_favoritesOnly && !entry.favorite)
            continue;
        if (!search.isEmpty() ? !FileStore::matches(entry, search) : (!flat && entry.folder != m_folder))
            continue;
        files.append(i);
    }
    std::stable_sort(files.begin(), files.end(), [this](int a, int b) {
        const FileEntry &x = m_files->at(a);
        const FileEntry &y = m_files->at(b);
        return FileStore::naturalCompare(x.name.isEmpty() ? x.fileName() : x.name,
                                         y.name.isEmpty() ? y.fileName() : y.name) < 0;
    });
    QListWidgetItem *reselect = nullptr;
    for (int index : std::as_const(files)) {
        const FileEntry &entry = m_files->at(index);
        const QFileInfo info(entry.path);
        const bool local = info.exists();
        QString meta;
        const bool modified = local && !entry.remote.isEmpty() && !entry.remoteGone && entry.localCopyModified();
        if (entry.remoteGone && local)
            meta = tr("云端已删除");
        else if (modified)
            meta = tr("本机已修改");
        else if (local)
            meta = QLocale().formattedDataSize(info.size(), 1, QLocale::DataSizeTraditionalFormat);
        else if (!entry.remote.isEmpty())
            meta = tr("在线");
        else
            meta = tr("缺失");
        if (flat && !entry.folder.isEmpty())
            meta = FileStore::folderName(entry.folder) + QStringLiteral(" · ") + meta;
        auto *item = new QListWidgetItem(entry.name.isEmpty() ? entry.fileName() : entry.name, m_items);
        m_fileItems.insert(entry.id, item);
        item->setData(kIdRole, entry.id);
        item->setData(kMetaRole, meta);
        item->setData(kFavoriteRole, entry.favorite);
        item->setData(kPathRole, entry.path);
        item->setData(kRemoteRole, entry.remote);
        item->setData(kMissingRole, !local && entry.remote.isEmpty());
        if (m_files->hasProgress(entry.id)) {
            const FileStore::Progress progress = m_files->progress(entry.id);
            item->setData(kProgressRole, progress.total > 0 ? double(progress.received) / double(progress.total) : -1.0);
            item->setData(kMetaRole, m_files->progressText(entry.id));
        }
        item->setData(kSaveRole, entry.remote.isEmpty() ? NotOnline
                                 : entry.remoteGone && local ? RemoteGone
                                 : modified                  ? Modified
                                 : local                     ? Saved
                                                             : Unsaved);
        QString tip = entry.fileName().isEmpty() ? entry.name : entry.fileName();
        tip += QLatin1Char('\n') + meta;
        item->setData(FileBrowserDelegate::kFileToolTipRole, tip);
        FileBrowserDelegate::setItemTags(item, entry.tags);
        if (entry.syncState != FileEntry::SyncState::Idle)
            FileBrowserDelegate::setItemSyncState(item, entry.syncState);
        if (entry.id == selectedId)
            reselect = item;
    }
    if (reselect)
        m_items->setCurrentItem(reselect);
    updateStatus();
}

void FileBrowserTile::updateStatus()
{
    if (!m_message.isEmpty()) {
        m_status->setText(m_message);
        m_status->setProperty("role", m_messageError ? "hintError" : "note");
    } else {
        const int count = m_items->count();
        m_status->setText(count == 0 ? (m_files && m_files->count() == 0 ? tr("文件区中还没有文件，可在侧边栏「文件」中添加")
                                                                           : tr("没有符合条件的文件"))
                                     : tr("%n 个项目", nullptr, count));
        m_status->setProperty("role", "note");
    }
    Theme::repolish(m_status);
}

void FileBrowserTile::showMessage(const QString &text, bool error)
{
    m_message = text;
    m_messageError = error;
    m_messageTimer->start(error ? 5000 : 3000);
    updateStatus();
}

void FileBrowserTile::activate(QListWidgetItem *item)
{
    if (!item || !m_files)
        return;
    const QString id = item->data(kIdRole).toString();
    if (id.isEmpty()) {
        openFolder(item->data(kFolderRole).toString());
        return;
    }
    const int index = m_files->indexOf(id);
    if (index < 0)
        return;
    const FileEntry &entry = m_files->at(index);
    const bool local = QFileInfo::exists(entry.path);
    if (ThumbnailCache::kindOf(entry.fileName().isEmpty() ? entry.remote : entry.fileName()) == ThumbnailCache::Kind::Video
        && (local || !entry.remote.isEmpty())) {
        emit playRequested(id);
        return;
    }
    if (local) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(entry.path));
    } else if (!entry.remote.isEmpty()) {
        showMessage(tr("在线文件需先保存到本机才能打开：单击右侧的云图标，或右键选择「保存到本机」"), true);
    } else {
        showMessage(tr("文件「%1」不存在，可在侧边栏「文件」中使用「在文件夹中查找…」找回").arg(item->text()), true);
    }
}

void FileBrowserTile::saveAction(const QString &id, int state)
{
    if (state == Unsaved) {
        showMessage(tr("正在保存到本机…"), false);
        emit saveRequested(id);
    } else if (state == Saved) {
        emit releaseRequested(id);
    } else if (state == RemoteGone || state == Modified) {
        emit uploadBackRequested(id);
    }
}

void FileBrowserTile::fillContextMenu(QMenu *menu)
{
    // 右键点在某一项上：先放这一项的操作
    QListWidgetItem *item = m_items->itemAt(m_items->viewport()->mapFromGlobal(QCursor::pos()));
    if (item && m_files) {
        m_items->setCurrentItem(item);
        const QString id = item->data(kIdRole).toString();
        if (id.isEmpty()) {
            connect(menu->addAction(tr("打开文件夹")), &QAction::triggered, this, [this, item] { activate(item); });
            connect(menu->addAction(tr("批量校验文件夹…")), &QAction::triggered, this,
                    [this, folder = item->data(kFolderRole).toString()] { emit checksumFolderRequested(folder); });
        } else if (const int index = m_files->indexOf(id); index >= 0) {
            const FileEntry entry = m_files->at(index);
            const bool video = ThumbnailCache::kindOf(entry.fileName().isEmpty() ? entry.remote : entry.fileName())
                               == ThumbnailCache::Kind::Video;
            const bool local = QFileInfo::exists(entry.path);
            QAction *open = menu->addAction(video ? tr("在视频播放器中播放") : tr("打开"));
            open->setEnabled(local || (video && !entry.remote.isEmpty()));
            connect(open, &QAction::triggered, this, [this, item] { activate(item); });
            connect(menu->addAction(entry.favorite ? tr("取消收藏") : tr("收藏")), &QAction::triggered, this,
                    [this, id, favorite = entry.favorite] { m_files->setFavorite(id, !favorite); });
            const int save = item->data(kSaveRole).toInt();
            if (save != NotOnline) {
                QAction *saveItem = menu->addAction(save == Unsaved ? tr("保存到本机")
                                                    : save == Saved ? tr("释放本机副本")
                                                    : entry.syncState == FileEntry::SyncState::Failed ? tr("重试同步")
                                                                    : tr("上传回云端"));
                saveItem->setEnabled(entry.syncState != FileEntry::SyncState::Uploading);
                connect(saveItem, &QAction::triggered, this, [this, id, save] { saveAction(id, save); });
            }
            QAction *reveal = menu->addAction(tr("在系统文件管理器中显示"));
            reveal->setEnabled(local);
            connect(reveal, &QAction::triggered, this, [path = entry.path] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
            });
            connect(menu->addAction(tr("校验文件…")), &QAction::triggered, this, [this, id] { emit checksumFilesRequested({id}); });
        }
        menu->addSeparator();
    }
    QAction *grid = menu->addAction(tr("方格视图"));
    grid->setCheckable(true);
    grid->setChecked(m_view == View::Grid);
    connect(grid, &QAction::triggered, this, [this] { setView(View::Grid); });
    QAction *list = menu->addAction(tr("列表视图"));
    list->setCheckable(true);
    list->setChecked(m_view == View::List);
    connect(list, &QAction::triggered, this, [this] { setView(View::List); });
    menu->addSeparator();
}

bool FileBrowserTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_items->viewport() && event->type() == QEvent::Wheel && m_view == View::Grid) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        if (wheel->modifiers() & Qt::ControlModifier) {  // Ctrl + 滚轮：缩略图变大 / 变小
            setThumbSize(m_thumbSize + (wheel->angleDelta().y() > 0 ? 16 : -16));
            return true;
        }
    }
    // 点在线文件的按钮(列表在最右边，方格在缩略图右上角：云 / 勾 / 上传)
    if (watched == m_items->viewport()
        && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick)) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        QListWidgetItem *item = m_items->itemAt(mouse->position().toPoint());
        if (item && mouse->button() == Qt::LeftButton) {
            const int save = item->data(kSaveRole).toInt();
            if (save != NotOnline
                && FileBrowserDelegate::saveIconRect(m_view, m_items->visualItemRect(item))
                       .contains(mouse->position().toPoint())) {
                if (event->type() == QEvent::MouseButtonPress)
                    saveAction(item->data(kIdRole).toString(), save);
                return true;
            }
        }
    }
    if (watched == m_items && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Backspace && !m_folder.isEmpty() && m_search->text().isEmpty() && !m_favoritesOnly) {
            openFolder(FileStore::folderParent(m_folder));  // 退格回上一级
            return true;
        }
    }
    return Tile::eventFilter(watched, event);
}

bool FileBrowserTile::isInHeader(const QPoint &pos) const
{
    if (Tile::isInHeader(pos))
        return true;
    // 位置那一行(文字和它周围的空白)也能按住拖动；布局锁定时 Tile::isInHeader 已经说了不行
    if (isLayoutLocked())
        return false;
    const QRect path(m_path->mapTo(this, QPoint(0, 0)), m_path->size());
    return path.adjusted(0, -4, 0, 4).contains(pos);
}

QJsonObject FileBrowserTile::saveSettings() const
{
    QJsonObject settings{{"view", m_view == View::List ? "list" : "grid"}, {"thumb", m_thumbSize}};
    if (!m_folder.isEmpty())
        settings.insert("folder", m_folder);
    if (m_favoritesOnly)
        settings.insert("favoritesOnly", true);
    return settings;
}

void FileBrowserTile::loadSettings(const QJsonObject &settings)
{
    m_view = settings.value("view").toString() == QLatin1String("list") ? View::List : View::Grid;
    m_thumbSize = qBound(FileBrowserDelegate::kMinThumb, settings.value("thumb").toInt(m_thumbSize), FileBrowserDelegate::kMaxThumb);
    m_folder = settings.value("folder").toString();
    {
        const QSignalBlocker block(m_favorites);
        m_favorites->setChecked(settings.value("favoritesOnly").toBool());
    }
    m_favoritesOnly = m_favorites->isChecked();
    updateFavoritesIcon();
    applyView();
    refresh();
}
