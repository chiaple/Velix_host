#include "ui/filebrowserdelegate.h"

#include <QCoreApplication>
#include <QCursor>
#include <QFileInfo>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>

#include "ui/theme.h"
#include "ui/thumbnailcache.h"

static QString syncStateText(FileEntry::SyncState state)
{
    using Sync = FileEntry::SyncState;
    switch (state) {
    case Sync::Pending: return QCoreApplication::translate("FilePanel", "待同步");
    case Sync::Uploading: return QCoreApplication::translate("FilePanel", "正在同步…");
    case Sync::Failed: return QCoreApplication::translate("FilePanel", "同步失败，点击重试");
    case Sync::Idle: return {};
    }
    return {};
}

void FileBrowserDelegate::setItemTags(QListWidgetItem *item, const QStringList &tags)
{
    item->setData(kTagsRole, tags);
    updateFileToolTip(item);
}

void FileBrowserDelegate::setItemSyncState(QListWidgetItem *item, FileEntry::SyncState state)
{
    item->setData(kSyncStateRole, int(state));
    updateFileToolTip(item);
}

void FileBrowserDelegate::updateFileToolTip(QListWidgetItem *item)
{
    QString toolTip = item->data(kFileToolTipRole).toString();
    const QString status = syncStateText(FileEntry::SyncState(item->data(kSyncStateRole).toInt()));
    if (!status.isEmpty())
        toolTip += QLatin1Char('\n') + status;
    const QStringList tags = item->data(kTagsRole).toStringList();
    if (!tags.isEmpty())
        toolTip += QCoreApplication::translate("FilePanel", "\n标签：%1").arg(tags.join(QStringLiteral(", ")));
    item->setToolTip(toolTip);
}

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

void drawMissing(QPainter *painter, const QPointF &center, int size)
{
    painter->save();
    painter->setOpacity(1);
    painter->translate(center);
    painter->scale(size / 20.0, size / 20.0);
    painter->setPen(QPen(Theme::color(QStringLiteral("danger")), 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPolygon(QPolygonF{{0, -9}, {9, 7}, {-9, 7}});
    painter->drawLine(QPointF(0, -3), QPointF(0, 1));
    painter->drawPoint(QPointF(0, 4));
    painter->restore();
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

// 在 area 里从左往右(rightAlign 时贴右边)排标签小方块，放不下的折成「+N」；返回实际占用的宽度
qreal drawTags(QPainter *painter, const QRectF &area, const QStringList &tags, const QFont &font,
               bool rightAlign, bool overlay, bool onAccent)
{
    if (tags.isEmpty() || area.width() < 18)
        return 0;
    const QFontMetricsF metrics(font);
    const qreal height = qMin(area.height(), metrics.height() + 3);
    const qreal padding = 5, gap = 4;
    auto chipWidth = [&](const QString &text) { return metrics.horizontalAdvance(text) + padding * 2; };
    const qreal maxChip = qMin(area.width(), qMax<qreal>(48.0, area.width() * 0.7));

    QStringList shown;
    QList<qreal> widths;
    qreal used = 0;
    for (int i = 0; i < tags.size(); ++i) {
        const int rest = int(tags.size()) - i - 1;
        const qreal moreWidth = rest > 0 ? chipWidth(QStringLiteral("+%1").arg(rest)) + gap : 0;
        QString text = tags.at(i);
        qreal width = chipWidth(text);
        if (width > maxChip) {
            text = metrics.elidedText(text, Qt::ElideRight, maxChip - padding * 2);
            width = chipWidth(text);
        }
        const qreal need = (shown.isEmpty() ? 0 : gap) + width;
        if (used + need + moreWidth > area.width()) {
            const int hidden = int(tags.size()) - i;
            const QString more = QStringLiteral("+%1").arg(hidden);
            const qreal w = chipWidth(more) + (shown.isEmpty() ? 0 : gap);
            if (used + w <= area.width()) {
                shown.append(more);
                widths.append(chipWidth(more));
                used += w;
            }
            break;
        }
        shown.append(text);
        widths.append(width);
        used += need;
    }
    if (shown.isEmpty())
        return 0;

    painter->save();
    painter->setFont(font);
    QColor background = Theme::color(onAccent ? QStringLiteral("tileBg") : QStringLiteral("accentSoft"));
    if (overlay)
        background.setAlphaF(0.92);
    QColor border = Theme::color(QStringLiteral("accent"));
    border.setAlphaF(0.35);
    qreal x = rightAlign ? area.right() - used : area.left();
    const qreal y = area.center().y() - height / 2;
    for (int i = 0; i < shown.size(); ++i) {
        const QRectF chip(x, y, widths.at(i), height);
        painter->setPen(QPen(border, 1));
        painter->setBrush(background);
        painter->drawRoundedRect(chip, 4, 4);
        painter->setPen(Theme::color(QStringLiteral("text")));
        painter->drawText(chip, Qt::AlignCenter, shown.at(i));
        x += widths.at(i) + gap;
    }
    painter->restore();
    return used;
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
        list->setUniformItemSizes(true);
        list->setSpacing(0);
        list->setGridSize(QSize(thumb, thumb * 2 / 3 + list->fontMetrics().height() + 16));
    } else {
        list->setViewMode(QListView::ListMode);
        list->setFlow(QListView::TopToBottom);
        list->setWrapping(false);
        list->setUniformItemSizes(true);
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
    const bool linkedFolder = folder && index.data(kLinkedFolderRole).toBool();
    const bool syncError = folder && index.data(kSyncErrorRole).toBool();
    const bool dropTarget = index.data(kDropTargetRole).toBool();
    const int save = index.data(kSaveRole).toInt();
    const auto sync = FileEntry::SyncState(index.data(kSyncStateRole).toInt());
    const QString syncStatus = syncStateText(sync);
    const bool uploadFailed = sync == FileEntry::SyncState::Failed;
    const QString path = index.data(kPathRole).toString();
    const QString remote = index.data(kRemoteRole).toString();
    const QString name = index.data().toString();
    const QString meta = syncStatus.isEmpty() ? index.data(kMetaRole).toString() : syncStatus;
    const QStringList tags = folder ? QStringList() : index.data(kTagsRole).toStringList();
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
    auto saveColorFor = [uploadFailed](int state, bool over) {
        return uploadFailed        ? QStringLiteral("danger")
             : state == Saved      ? QStringLiteral("success")
             : state == RemoteGone || state == Modified ? QStringLiteral("accent")
             : over                ? QStringLiteral("text")
                                   : QStringLiteral("mutedText");
    };

    if (view == View::Grid) {
        const QRectF thumbRect(card.left() + 6, card.top() + 6, card.width() - 12, imageHeight() - 4);
        const QVariant progress = index.data(kProgressRole);
        const bool showGridTags = !tags.isEmpty() && !progress.isValid() && syncStatus.isEmpty();
        const qreal chipHeight = QFontMetricsF(metaFont).height() + 2;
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
                const QRectF iconArea = showGridTags ? thumbRect.adjusted(0, 0, 0, -(chipHeight + 8)) : thumbRect;
                const bool showExt = !extension.isEmpty() && iconArea.height() >= 44;
                const int iconSize = iconArea.height() < 44 ? 22 : (showGridTags ? 24 : 28);
                const auto center = iconArea.center() - QPointF(0, showExt ? 7 : 0);
                if (missing)
                    drawMissing(painter, center, iconSize);
                else
                    drawIcon(painter, QStringLiteral("file"), QStringLiteral("mutedText"), iconSize, center);
                if (showExt) {
                    painter->setFont(metaFont);
                    painter->setPen(Theme::color(QStringLiteral("mutedText")));
                    painter->drawText(QRectF(iconArea.left(), iconArea.center().y() + 8, iconArea.width(), 16),
                                      Qt::AlignHCenter | Qt::AlignTop, extension);
                }
            }
        }
        if (onlineFolder || linkedFolder) {
            drawBadge(painter, onlineFolder ? QStringLiteral("cloud") : QStringLiteral("link"),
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
        if (showGridTags) {
            const qreal left = thumbRect.left() + (kind == ThumbnailCache::Kind::Video ? 30 : 6);
            drawTags(painter, QRectF(left, thumbRect.bottom() - 6 - chipHeight, thumbRect.right() - 6 - left, chipHeight),
                     tags, metaFont, false, true, false);
        }
        if (save != NotOnline) {
            const QRect saveRect = saveIconRect(View::Grid, option.rect);
            const bool overSave = hover && saveRect.contains(cursorLocal);
            drawBadge(painter, saveIconFor(save), saveColorFor(save, overSave), QRectF(saveRect).center(), 12);
        }
        if (progress.isValid() || !syncStatus.isEmpty()) {
            QColor shade = Theme::color(QStringLiteral("tileBg"));
            shade.setAlphaF(0.82);
            painter->setPen(Qt::NoPen);
            painter->setBrush(shade);
            painter->drawRoundedRect(QRectF(thumbRect.left(), thumbRect.bottom() - 34, thumbRect.width(), 34), 5, 5);
            if (progress.isValid())
                drawProgressBar(painter, QRectF(thumbRect.left() + 6, thumbRect.bottom() - 9, thumbRect.width() - 12, 4),
                                progress.toDouble());
            painter->setFont(metaFont);
            painter->setPen(Theme::color(uploadFailed ? QStringLiteral("danger") : QStringLiteral("text")));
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
        const qreal thumbWidth = image.isNull() ? 26 : 44;
        const QRectF thumbRect(card.left() + 6, card.top() + 4, thumbWidth, card.height() - 8);
        if (!image.isNull()) {
            drawCover(painter, thumbRect, image, 4);
        } else if (missing) {
            drawMissing(painter, thumbRect.center(), 18);
        } else {
            drawIcon(painter, folder ? QStringLiteral("folder") : QStringLiteral("file"),
                     folder ? QStringLiteral("accent") : QStringLiteral("mutedText"), 18, thumbRect.center());
        }
        if (onlineFolder || linkedFolder) {
            drawBadge(painter, onlineFolder ? QStringLiteral("cloud") : QStringLiteral("link"),
                      syncError ? QStringLiteral("danger") : QStringLiteral("mutedText"),
                      QPointF(thumbRect.right() - 6, thumbRect.bottom() - 6), 9);
        }
        if (kind == ThumbnailCache::Kind::Video && !image.isNull())
            drawBadge(painter, QStringLiteral("video-play"), QStringLiteral("text"), thumbRect.center(), 7);
        QRectF text(thumbRect.right() + 8, card.top(), card.right() - thumbRect.right() - 18, card.height());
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
        painter->setPen(Theme::color(syncError || uploadFailed || save == RemoteGone ? QStringLiteral("danger") : QStringLiteral("mutedText")));
        painter->drawText(text, Qt::AlignRight | Qt::AlignVCenter, meta);
        text.setRight(text.right() - metaWidth - 10);
        if (favorite) {
            drawIcon(painter, QStringLiteral("star-filled"), QStringLiteral("warning"), 12,
                     QPointF(text.right() - 6, text.center().y()));
            text.setRight(text.right() - 18);
        }
        const QFontMetricsF nameMetrics(nameFont);
        const qreal fullNameWidth = nameMetrics.horizontalAdvance(name);
        if (!tags.isEmpty() && text.width() > 40) {
            const qreal minName = qMin(fullNameWidth, qMax<qreal>(48.0, text.width() * 0.42));
            const qreal maxTagWidth = text.width() - minName - 6;
            if (maxTagWidth >= 20) {
                const QRectF tagArea(text.right() - maxTagWidth, text.top(), maxTagWidth, text.height());
                const qreal used = drawTags(painter, tagArea, tags, metaFont, true, false, selected || dropTarget);
                if (used > 0)
                    text.setRight(text.right() - used - 6);
            }
        }
        painter->setFont(nameFont);
        painter->setPen(Theme::color(save == RemoteGone ? QStringLiteral("danger") : QStringLiteral("text")));
        painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(nameFont).elidedText(name, Qt::ElideMiddle, int(text.width())));
    }
    painter->restore();
}
