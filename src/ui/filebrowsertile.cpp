#include "ui/filebrowsertile.h"

#include "ui/breadcrumb.h"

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
#include <QPainter>
#include <QPainterPath>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "data/filestore.h"
#include "ui/theme.h"
#include "ui/thumbnailcache.h"

namespace {

constexpr int kMinThumb = 88;
constexpr int kMaxThumb = 260;
constexpr int kListRow = 36;

// 一项怎么画：方格是缩略图在上、名字在下的小卡片；列表是一行，左边小缩略图
class FileBrowserDelegate : public QStyledItemDelegate
{
public:
    explicit FileBrowserDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

    FileBrowserTile::View view = FileBrowserTile::View::Grid;
    int thumb = 132;

    int imageHeight() const { return thumb * 2 / 3; }

    // 列表视图一行右边的在线按钮(云 / 绿色勾 / 上传)，点击判断也用它
    static QRect saveIconRect(const QRect &row)
    {
        return QRect(row.right() - 30, row.center().y() - 10, 20, 20);
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        if (view == FileBrowserTile::View::List)
            return {0, kListRow};
        return {thumb, imageHeight() + option.fontMetrics.height() + 16};
    }

    // 缩略图按「铺满」画进 rect(多出的裁掉)，圆角
    static void drawCover(QPainter *painter, const QRectF &rect, const QImage &image, qreal radius)
    {
        const QSizeF scaled = QSizeF(image.size()).scaled(rect.size(), Qt::KeepAspectRatioByExpanding);
        const QRectF target(rect.center().x() - scaled.width() / 2, rect.center().y() - scaled.height() / 2,
                            scaled.width(), scaled.height());
        QPainterPath clip;
        clip.addRoundedRect(rect, radius, radius);
        painter->save();
        painter->setClipPath(clip);
        painter->drawImage(target, image);
        painter->restore();
    }

    // 细进度条：底是输入框色，进度是强调色；fraction < 0(不知道总大小)只画底
    static void drawProgressBar(QPainter *painter, const QRectF &bar, double fraction)
    {
        painter->save();
        painter->setPen(Qt::NoPen);
        painter->setBrush(Theme::color(QStringLiteral("inputBg")));
        painter->drawRoundedRect(bar, bar.height() / 2, bar.height() / 2);
        if (fraction >= 0) {
            painter->setBrush(Theme::color(QStringLiteral("accent")));
            painter->drawRoundedRect(QRectF(bar.left(), bar.top(), bar.width() * qBound(0.0, fraction, 1.0), bar.height()),
                                     bar.height() / 2, bar.height() / 2);
        }
        painter->restore();
    }

    static void drawIcon(QPainter *painter, const QString &name, const QString &color, int size, const QPointF &center)
    {
        const QPixmap pixmap = Theme::icon(name, color, size).pixmap(QSize(size, size), painter->device()->devicePixelRatioF());
        painter->drawPixmap(QPointF(center.x() - size / 2.0, center.y() - size / 2.0), pixmap);
    }

    // 圆形小底座上放一个图标(收藏的星、视频的播放标记)
    static void drawBadge(QPainter *painter, const QString &icon, const QString &color, const QPointF &center, int size)
    {
        painter->save();
        painter->setPen(Qt::NoPen);
        QColor base = Theme::color(QStringLiteral("tileBg"));
        base.setAlphaF(0.82);
        painter->setBrush(base);
        painter->drawEllipse(center, size / 2.0 + 4, size / 2.0 + 4);
        painter->restore();
        drawIcon(painter, icon, color, size, center);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        const bool folder = index.data(FileBrowserTile::kIdRole).toString().isEmpty();
        const bool selected = option.state & QStyle::State_Selected;
        const bool hover = option.state & QStyle::State_MouseOver;
        const bool missing = index.data(FileBrowserTile::kMissingRole).toBool();
        const bool favorite = index.data(FileBrowserTile::kFavoriteRole).toBool();
        const QString path = index.data(FileBrowserTile::kPathRole).toString();
        const QString remote = index.data(FileBrowserTile::kRemoteRole).toString();
        const QString name = index.data().toString();
        const QString meta = index.data(FileBrowserTile::kMetaRole).toString();
        const auto kind = folder ? ThumbnailCache::Kind::None
                                 : ThumbnailCache::kindOf(path.isEmpty() ? remote : path);
        QImage image;
        if (!folder && !missing)
            image = ThumbnailCache::instance()->thumbnail(path, remote);

        QRectF card = QRectF(option.rect).adjusted(view == FileBrowserTile::View::Grid ? 4 : 0, 2,
                                                   view == FileBrowserTile::View::Grid ? -4 : -2, -2);
        card.adjust(0.5, 0.5, -0.5, -0.5);
        painter->setPen(QPen(Theme::color(selected || hover ? QStringLiteral("accent") : QStringLiteral("buttonBorder")), 1));
        painter->setBrush(Theme::color(selected ? QStringLiteral("accentSoft") : QStringLiteral("buttonBg")));
        painter->drawRoundedRect(card, 7, 7);
        if (missing)
            painter->setOpacity(0.45);

        QFont nameFont = option.font;
        nameFont.setWeight(QFont::Medium);
        QFont metaFont = option.font;
        metaFont.setPointSizeF(option.font.pointSizeF() * 0.88);
        const QString extension = QFileInfo(path.isEmpty() ? remote : path).suffix().toUpper();

        if (view == FileBrowserTile::View::Grid) {
            const QRectF thumbRect(card.left() + 6, card.top() + 6, card.width() - 12, imageHeight() - 4);
            if (!image.isNull()) {
                drawCover(painter, thumbRect, image, 5);
            } else {
                painter->setPen(Qt::NoPen);
                painter->setBrush(Theme::color(QStringLiteral("inputBg")));
                painter->drawRoundedRect(thumbRect, 5, 5);
                if (folder) {
                    drawIcon(painter, QStringLiteral("folder"), QStringLiteral("accent"), 40, thumbRect.center());
                } else {
                    drawIcon(painter, QStringLiteral("file"), QStringLiteral("mutedText"), 28,
                             thumbRect.center() - QPointF(0, extension.isEmpty() ? 0 : 8));
                    if (!extension.isEmpty()) {
                        painter->setFont(metaFont);
                        painter->setPen(Theme::color(QStringLiteral("mutedText")));
                        painter->drawText(QRectF(thumbRect.left(), thumbRect.center().y() + 10, thumbRect.width(), 18),
                                          Qt::AlignHCenter | Qt::AlignTop, extension);
                    }
                }
            }
            if (kind == ThumbnailCache::Kind::Video)
                drawBadge(painter, QStringLiteral("video-play"), QStringLiteral("text"),
                          QPointF(thumbRect.left() + 14, thumbRect.bottom() - 14), 10);
            if (favorite)
                drawBadge(painter, QStringLiteral("star-filled"), QStringLiteral("warning"),
                          QPointF(thumbRect.right() - 14, thumbRect.top() + 14), 11);
            if (const QVariant progress = index.data(FileBrowserTile::kProgressRole); progress.isValid()) {
                // 保存到本机的进度：缩略图底部一条进度条，上面一行小字(百分比、大小、速度)
                QColor shade = Theme::color(QStringLiteral("tileBg"));
                shade.setAlphaF(0.82);
                painter->setPen(Qt::NoPen);
                painter->setBrush(shade);
                painter->drawRoundedRect(QRectF(thumbRect.left(), thumbRect.bottom() - 34, thumbRect.width(), 34), 5, 5);
                drawProgressBar(painter, QRectF(thumbRect.left() + 6, thumbRect.bottom() - 9, thumbRect.width() - 12, 4),
                                progress.toDouble());
                painter->setFont(metaFont);
                painter->setPen(Theme::color(QStringLiteral("text")));
                const QRectF label(thumbRect.left() + 4, thumbRect.bottom() - 30, thumbRect.width() - 8, 18);
                painter->drawText(label, Qt::AlignHCenter | Qt::AlignVCenter,
                                  QFontMetrics(metaFont).elidedText(meta, Qt::ElideRight, int(label.width())));
            }
            const QRectF textRect(card.left() + 8, thumbRect.bottom() + 4, card.width() - 16,
                                  card.bottom() - thumbRect.bottom() - 6);
            painter->setFont(nameFont);
            painter->setPen(Theme::color(QStringLiteral("text")));
            painter->drawText(textRect, Qt::AlignHCenter | Qt::AlignVCenter,
                              QFontMetrics(nameFont).elidedText(name, Qt::ElideMiddle, int(textRect.width())));
        } else {
            const QRectF thumbRect(card.left() + 6, card.top() + 4, 44, card.height() - 8);
            if (!image.isNull()) {
                drawCover(painter, thumbRect, image, 4);
            } else {
                drawIcon(painter, folder ? QStringLiteral("folder") : QStringLiteral("file"),
                         folder ? QStringLiteral("accent") : QStringLiteral("mutedText"), 18, thumbRect.center());
            }
            if (kind == ThumbnailCache::Kind::Video && !image.isNull())
                drawBadge(painter, QStringLiteral("video-play"), QStringLiteral("text"), thumbRect.center(), 7);
            QRectF text(thumbRect.right() + 10, card.top(), card.right() - thumbRect.right() - 20, card.height());
            if (const QVariant progress = index.data(FileBrowserTile::kProgressRole); progress.isValid())
                drawProgressBar(painter, QRectF(text.left(), card.bottom() - 5, text.width(), 3), progress.toDouble());
            // 在线文件：最右边是保存到本机的按钮(跟侧边栏文件区一样)
            if (const int save = index.data(FileBrowserTile::kSaveRole).toInt(); save != FileBrowserTile::NotOnline) {
                const QRect button = saveIconRect(option.rect);
                const bool overButton = hover && button.contains(option.widget ? option.widget->mapFromGlobal(QCursor::pos()) : QPoint());
                const QString icon = save == FileBrowserTile::Saved      ? QStringLiteral("check")
                                     : save == FileBrowserTile::Unsaved ? QStringLiteral("cloud")
                                                                        : QStringLiteral("arrow-up");
                const QString color = save == FileBrowserTile::Saved      ? QStringLiteral("success")
                                      : save == FileBrowserTile::RemoteGone ? QStringLiteral("accent")
                                      : overButton                       ? QStringLiteral("text")
                                                                         : QStringLiteral("mutedText");
                drawIcon(painter, icon, color, 14, QRectF(button).center());
                text.setRight(button.left() - 8);
            }
            painter->setFont(metaFont);
            const int metaWidth = QFontMetrics(metaFont).horizontalAdvance(meta);
            painter->setPen(Theme::color(QStringLiteral("mutedText")));
            painter->drawText(text, Qt::AlignRight | Qt::AlignVCenter, meta);
            text.setRight(text.right() - metaWidth - 10);
            if (favorite) {
                drawIcon(painter, QStringLiteral("star-filled"), QStringLiteral("warning"), 12,
                         QPointF(text.right() - 6, text.center().y()));
                text.setRight(text.right() - 18);
            }
            painter->setFont(nameFont);
            painter->setPen(Theme::color(QStringLiteral("text")));
            painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                              QFontMetrics(nameFont).elidedText(name, Qt::ElideMiddle, int(text.width())));
        }
        painter->restore();
    }
};

} // namespace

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
    layout->addLayout(bar);
    layout->addWidget(m_items, 1);
    layout->addWidget(m_status);
    setContent(content);

    // 缩略图生成好了：重画看得见的部分就行
    connect(ThumbnailCache::instance(), &ThumbnailCache::ready, m_items->viewport(), [this] { m_items->viewport()->update(); });
    if (m_files) {
        connect(m_files, &FileStore::changed, this, &FileBrowserTile::refresh);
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
    delegate->view = m_view;
    delegate->thumb = m_thumbSize;
    m_grid->setChecked(m_view == View::Grid);
    m_list->setChecked(m_view == View::List);
    if (m_view == View::Grid) {
        m_items->setViewMode(QListView::IconMode);
        m_items->setFlow(QListView::LeftToRight);
        m_items->setWrapping(true);
        m_items->setResizeMode(QListView::Adjust);
        m_items->setMovement(QListView::Static);
        m_items->setSpacing(0);
        m_items->setGridSize(QSize(m_thumbSize, m_thumbSize * 2 / 3 + m_items->fontMetrics().height() + 16));
    } else {
        m_items->setViewMode(QListView::ListMode);
        m_items->setFlow(QListView::TopToBottom);
        m_items->setWrapping(false);
        m_items->setGridSize(QSize());
        m_items->setSpacing(0);
    }
    m_items->doItemsLayout();
    m_items->viewport()->update();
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
    size = qBound(kMinThumb, size, kMaxThumb);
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

void FileBrowserTile::refresh()
{
    const QString selectedId = m_items->currentItem() ? m_items->currentItem()->data(kIdRole).toString() : QString();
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
            item->setData(kMetaRole, count == 0 && !remote.isEmpty() ? QString() : tr("%n 项", nullptr, count));
            item->setToolTip(remote.isEmpty() ? folder : tr("%1(在线文件夹)").arg(folder));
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
        if (local)
            meta = QLocale().formattedDataSize(info.size(), 1, QLocale::DataSizeTraditionalFormat);
        else if (!entry.remote.isEmpty())
            meta = tr("在线");
        else
            meta = tr("缺失");
        if (flat && !entry.folder.isEmpty())
            meta = FileStore::folderName(entry.folder) + QStringLiteral(" · ") + meta;
        auto *item = new QListWidgetItem(entry.name.isEmpty() ? entry.fileName() : entry.name, m_items);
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
                                 : local                     ? Saved
                                                             : Unsaved);
        QString tip = entry.fileName().isEmpty() ? entry.name : entry.fileName();
        tip += QLatin1Char('\n') + meta;
        if (!entry.tags.isEmpty())
            tip += tr("\n标签：%1").arg(entry.tags.join(QStringLiteral(", ")));
        item->setToolTip(tip);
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
    } else if (state == RemoteGone) {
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
                                                                    : tr("上传回云端"));
                connect(saveItem, &QAction::triggered, this, [this, id, save] { saveAction(id, save); });
            }
            QAction *reveal = menu->addAction(tr("在系统文件管理器中显示"));
            reveal->setEnabled(local);
            connect(reveal, &QAction::triggered, this, [path = entry.path] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
            });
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
    // 列表视图：点在线文件右边的按钮(云 / 勾 / 上传)
    if (watched == m_items->viewport() && m_view == View::List
        && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick)) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        QListWidgetItem *item = m_items->itemAt(mouse->position().toPoint());
        if (item && mouse->button() == Qt::LeftButton) {
            const int save = item->data(kSaveRole).toInt();
            if (save != NotOnline
                && FileBrowserDelegate::saveIconRect(m_items->visualItemRect(item)).contains(mouse->position().toPoint())) {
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
    m_thumbSize = qBound(kMinThumb, settings.value("thumb").toInt(m_thumbSize), kMaxThumb);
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
