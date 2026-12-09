#include "ui/filebrowserdelegate.h"

#include <QCursor>
#include <QFileInfo>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>

#include "ui/theme.h"
#include "ui/thumbnailcache.h"

namespace {

void drawCover(QPainter *painter, const QRectF &rect, const QImage &image, qreal radius)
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

void drawProgressBar(QPainter *painter, const QRectF &bar, double fraction)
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

void drawIcon(QPainter *painter, const QString &name, const QString &color, int size, const QPointF &center)
{
    const QPixmap pixmap = Theme::icon(name, color, size).pixmap(QSize(size, size), painter->device()->devicePixelRatioF());
    painter->drawPixmap(QPointF(center.x() - size / 2.0, center.y() - size / 2.0), pixmap);
}

void drawBadge(QPainter *painter, const QString &icon, const QString &color, const QPointF &center, int size)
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

} // namespace

FileBrowserDelegate::FileBrowserDelegate(QObject *parent)
    : QStyledItemDelegate(parent)
{
}

QRect FileBrowserDelegate::saveIconRect(View view, const QRect &itemRect)
{
    if (view == View::List)
        return QRect(itemRect.right() - 30, itemRect.center().y() - 10, 20, 20);
    return QRect(itemRect.right() - 35, itemRect.top() + 11, 22, 22);
}

void FileBrowserDelegate::applyView(QListWidget *list, FileBrowserDelegate *delegate, View view, int thumb)
{
    delegate->view = view;
    delegate->thumb = thumb;
    if (view == View::Grid) {
        list->setViewMode(QListView::IconMode);
        list->setFlow(QListView::LeftToRight);
        list->setWrapping(true);
        list->setResizeMode(QListView::Adjust);
        list->setMovement(QListView::Static);
        list->setSpacing(0);
        list->setGridSize(QSize(thumb, thumb * 2 / 3 + list->fontMetrics().height() + 16));
    } else {
        list->setViewMode(QListView::ListMode);
        list->setFlow(QListView::TopToBottom);
        list->setWrapping(false);
        list->setGridSize(QSize());
        list->setSpacing(0);
    }
    list->doItemsLayout();
    list->viewport()->update();
}

QSize FileBrowserDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    if (view == View::List)
        return {0, kListRow};
    return {thumb, imageHeight() + option.fontMetrics.height() + 16};
}

void FileBrowserDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    const bool folder = index.data(kIdRole).toString().isEmpty();
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;
    const bool missing = index.data(kMissingRole).toBool();
    const bool favorite = index.data(kFavoriteRole).toBool();
    const bool onlineFolder = folder && index.data(kOnlineFolderRole).toBool();
    const bool syncError = folder && index.data(kSyncErrorRole).toBool();
    const bool dropTarget = index.data(kDropTargetRole).toBool();
    const int save = index.data(kSaveRole).toInt();
    const QString path = index.data(kPathRole).toString();
    const QString remote = index.data(kRemoteRole).toString();
    const QString name = index.data().toString();
    const QString meta = index.data(kMetaRole).toString();
    const auto kind = folder ? ThumbnailCache::Kind::None
                             : ThumbnailCache::kindOf(path.isEmpty() ? remote : path);
    QImage image;
    if (!folder && !missing)
        image = ThumbnailCache::instance()->thumbnail(path, remote);

    QRectF card = QRectF(option.rect).adjusted(view == View::Grid ? 4 : 0, 2,
                                               view == View::Grid ? -4 : -2, -2);
    card.adjust(0.5, 0.5, -0.5, -0.5);
    if (dropTarget)
        painter->setPen(QPen(Theme::color(QStringLiteral("accent")), 1.5, Qt::DashLine));
    else
        painter->setPen(QPen(Theme::color(selected || hover ? QStringLiteral("accent") : QStringLiteral("buttonBorder")), 1));
    painter->setBrush(Theme::color(selected || dropTarget ? QStringLiteral("accentSoft") : QStringLiteral("buttonBg")));
    painter->drawRoundedRect(card, 7, 7);
    if (missing)
        painter->setOpacity(0.45);

    QFont nameFont = option.font;
    nameFont.setWeight(QFont::Medium);
    QFont metaFont = option.font;
    metaFont.setPointSizeF(option.font.pointSizeF() * 0.88);
    const QString extension = QFileInfo(path.isEmpty() ? remote : path).suffix().toUpper();
    const QPoint cursorLocal = option.widget ? option.widget->mapFromGlobal(QCursor::pos()) : QPoint();

    auto saveIconFor = [](int state) {
        return state == Saved ? QStringLiteral("check")
             : state == Unsaved ? QStringLiteral("cloud")
                                : QStringLiteral("arrow-up");
    };
    auto saveColorFor = [](int state, bool over) {
        return state == Saved      ? QStringLiteral("success")
             : state == RemoteGone ? QStringLiteral("accent")
             : over                ? QStringLiteral("text")
                                   : QStringLiteral("mutedText");
    };

    if (view == View::Grid) {
        const QRectF thumbRect(card.left() + 6, card.top() + 6, card.width() - 12, imageHeight() - 4);
        if (!image.isNull()) {
            drawCover(painter, thumbRect, image, 5);
        } else {
            painter->setPen(Qt::NoPen);
            painter->setBrush(Theme::color(QStringLiteral("inputBg")));
            painter->drawRoundedRect(thumbRect, 5, 5);
            if (folder) {
                if (!meta.isEmpty()) {
                    drawIcon(painter, QStringLiteral("folder"), QStringLiteral("accent"), 34,
                             thumbRect.center() - QPointF(0, 8));
                    painter->setFont(metaFont);
                    painter->setPen(Theme::color(syncError ? QStringLiteral("danger") : QStringLiteral("mutedText")));
                    const QRectF metaRect(thumbRect.left() + 4, thumbRect.center().y() + 11, thumbRect.width() - 8, 18);
                    painter->drawText(metaRect, Qt::AlignHCenter | Qt::AlignTop,
                                      QFontMetrics(metaFont).elidedText(meta, Qt::ElideRight, int(metaRect.width())));
                } else {
                    drawIcon(painter, QStringLiteral("folder"), QStringLiteral("accent"), 40, thumbRect.center());
                }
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
        if (onlineFolder) {
            drawBadge(painter, QStringLiteral("cloud"),
                      syncError ? QStringLiteral("danger") : QStringLiteral("mutedText"),
                      QPointF(thumbRect.right() - 14, thumbRect.bottom() - 14), 10);
        }
        if (kind == ThumbnailCache::Kind::Video) {
            drawBadge(painter, QStringLiteral("video-play"), QStringLiteral("text"),
                      QPointF(thumbRect.left() + 14, thumbRect.bottom() - 14), 10);
        }
        if (favorite) {
            drawBadge(painter, QStringLiteral("star-filled"), QStringLiteral("warning"),
                      QPointF(thumbRect.left() + 14, thumbRect.top() + 14), 11);
        }
        if (save != NotOnline) {
            const QRect saveRect = saveIconRect(View::Grid, option.rect);
            const bool overSave = hover && saveRect.contains(cursorLocal);
            drawBadge(painter, saveIconFor(save), saveColorFor(save, overSave), QRectF(saveRect).center(), 12);
        }
        if (const QVariant progress = index.data(kProgressRole); progress.isValid()) {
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
        painter->setPen(Theme::color(save == RemoteGone ? QStringLiteral("danger") : QStringLiteral("text")));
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
        if (onlineFolder) {
            drawBadge(painter, QStringLiteral("cloud"),
                      syncError ? QStringLiteral("danger") : QStringLiteral("mutedText"),
                      QPointF(thumbRect.right() - 8, thumbRect.bottom() - 8), 9);
        }
        if (kind == ThumbnailCache::Kind::Video && !image.isNull())
            drawBadge(painter, QStringLiteral("video-play"), QStringLiteral("text"), thumbRect.center(), 7);
        QRectF text(thumbRect.right() + 10, card.top(), card.right() - thumbRect.right() - 20, card.height());
        if (const QVariant progress = index.data(kProgressRole); progress.isValid())
            drawProgressBar(painter, QRectF(text.left(), card.bottom() - 5, text.width(), 3), progress.toDouble());
        if (save != NotOnline) {
            const QRect button = saveIconRect(View::List, option.rect);
            const bool overButton = hover && button.contains(cursorLocal);
            drawIcon(painter, saveIconFor(save), saveColorFor(save, overButton), 14, QRectF(button).center());
            text.setRight(button.left() - 8);
        }
        painter->setFont(metaFont);
        const int metaWidth = QFontMetrics(metaFont).horizontalAdvance(meta);
        painter->setPen(Theme::color(syncError || save == RemoteGone ? QStringLiteral("danger") : QStringLiteral("mutedText")));
        painter->drawText(text, Qt::AlignRight | Qt::AlignVCenter, meta);
        text.setRight(text.right() - metaWidth - 10);
        if (favorite) {
            drawIcon(painter, QStringLiteral("star-filled"), QStringLiteral("warning"), 12,
                     QPointF(text.right() - 6, text.center().y()));
            text.setRight(text.right() - 18);
        }
        painter->setFont(nameFont);
        painter->setPen(Theme::color(save == RemoteGone ? QStringLiteral("danger") : QStringLiteral("text")));
        painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(nameFont).elidedText(name, Qt::ElideMiddle, int(text.width())));
    }
    painter->restore();
}
