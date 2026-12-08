#include "ui/filegrid.h"

#include <QFileInfo>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>

#include "data/remoteconnections.h"
#include "ui/theme.h"
#include "ui/thumbnailcache.h"

namespace {

constexpr int kTextHeight = 24;  // 名字那一行

QPixmap themedIcon(const QString &name, const QString &color, int size, qreal ratio)
{
    return Theme::icon(name, color, size).pixmap(QSize(size, size), ratio);
}

}  // namespace

FileTile::FileTile(const QString &name, const QString &path, const QString &remote, QWidget *parent)
    : QWidget(parent), m_name(name), m_path(path), m_remote(remote)
{
    setAttribute(Qt::WA_Hover);
    m_key = ThumbnailCache::keyOf(path, remote);
    // 缩略图生成好了重画(列表重建时卡片跟着删，连接自动断开)
    connect(ThumbnailCache::instance(), &ThumbnailCache::ready, this, [this](const QString &key) {
        if (key == m_key)
            update();
    });
    connect(Theme::notifier(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
}

void FileTile::setFavorite(bool on) { m_favorite = on; update(); }
void FileTile::setMissing(bool on)
{
    m_missing = on;
    update();
}
void FileTile::setSelected(bool on) { m_selected = on; update(); }
void FileTile::setWarning(bool on) { m_warning = on; update(); }
void FileTile::setProgress(double fraction, const QString &text)
{
    m_saving = true;
    m_fraction = fraction;
    m_progressText = text;
    update();
}

void FileTile::setCornerButton(QToolButton *button)
{
    m_corner = button;
    button->setParent(this);
    button->setFixedSize(24, 24);  // 正方形，底座才是圆的
    button->raise();
    button->show();
    resizeEvent(nullptr);
}

int FileTile::heightFor(int width)
{
    return (width - 12) * 2 / 3 + 6 + kTextHeight + 4;
}

void FileTile::resizeEvent(QResizeEvent *)
{
    if (m_corner) {
        const QSize size = m_corner->sizeHint();
        m_corner->setGeometry(width() - size.width() - 10, 10, size.width(), size.height());
    }
}

void FileTile::enterEvent(QEnterEvent *) { m_hover = true; update(); }
void FileTile::leaveEvent(QEvent *) { m_hover = false; update(); }

void FileTile::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const qreal ratio = devicePixelRatioF();

    QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(QPen(Theme::color(m_selected || m_hover ? QStringLiteral("accent") : QStringLiteral("buttonBorder")), 1));
    painter.setBrush(Theme::color(m_selected ? QStringLiteral("accentSoft") : QStringLiteral("buttonBg")));
    painter.drawRoundedRect(card, 7, 7);
    if (m_missing)
        painter.setOpacity(0.45);

    const QRectF thumb(card.left() + 6, card.top() + 6, card.width() - 12, (card.width() - 12) * 2 / 3);
    // 在线文件没保存时缩略图缓存按在线来源取(视频在线解一帧)；本机文件按路径
    const QImage image = ThumbnailCache::instance()->thumbnail(m_path, m_remote);
    if (!image.isNull()) {
        const QSizeF scaled = QSizeF(image.size()).scaled(thumb.size(), Qt::KeepAspectRatioByExpanding);
        const QRectF target(thumb.center().x() - scaled.width() / 2, thumb.center().y() - scaled.height() / 2,
                            scaled.width(), scaled.height());
        QPainterPath clip;
        clip.addRoundedRect(thumb, 5, 5);
        painter.save();
        painter.setClipPath(clip);
        painter.drawImage(target, image);
        painter.restore();
    } else {
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::color(QStringLiteral("inputBg")));
        painter.drawRoundedRect(thumb, 5, 5);
        const QString suffix = QFileInfo(m_remote.isEmpty() ? m_path : RemoteRef::parse(m_remote).path).suffix().toUpper();
        const QPixmap icon = themedIcon(QStringLiteral("file"), QStringLiteral("mutedText"), 26, ratio);
        const QPointF iconCenter = thumb.center() - QPointF(0, suffix.isEmpty() ? 0 : 8);
        painter.drawPixmap(QPointF(iconCenter.x() - 13, iconCenter.y() - 13), icon);
        if (!suffix.isEmpty()) {
            QFont small = font();
            small.setPointSizeF(font().pointSizeF() * 0.85);
            painter.setFont(small);
            painter.setPen(Theme::color(QStringLiteral("mutedText")));
            painter.drawText(QRectF(thumb.left(), thumb.center().y() + 8, thumb.width(), 18), Qt::AlignHCenter | Qt::AlignTop,
                             suffix);
        }
    }
    // 圆形小底座上放图标：左下视频标记，左上收藏的星
    auto badge = [&](const QString &icon, const QString &color, const QPointF &center, int size) {
        painter.save();
        painter.setPen(Qt::NoPen);
        QColor base = Theme::color(QStringLiteral("tileBg"));
        base.setAlphaF(0.82);
        painter.setBrush(base);
        painter.drawEllipse(center, size / 2.0 + 4, size / 2.0 + 4);
        painter.restore();
        painter.drawPixmap(QPointF(center.x() - size / 2.0, center.y() - size / 2.0), themedIcon(icon, color, size, ratio));
    };
    if (ThumbnailCache::kindOf(m_remote.isEmpty() ? m_path : RemoteRef::parse(m_remote).path) == ThumbnailCache::Kind::Video)
        badge(QStringLiteral("video-play"), QStringLiteral("text"), QPointF(thumb.left() + 13, thumb.bottom() - 13), 9);
    if (m_favorite)
        badge(QStringLiteral("star-filled"), QStringLiteral("warning"), QPointF(thumb.left() + 13, thumb.top() + 13), 10);

    if (m_saving) {  // 保存到本机的进度：缩略图底部一条进度条，上面一行小字
        const QRectF bar(thumb.left() + 6, thumb.bottom() - 9, thumb.width() - 12, 4);
        const QRectF label(thumb.left(), thumb.bottom() - 30, thumb.width(), 18);
        QColor shade = Theme::color(QStringLiteral("tileBg"));
        shade.setAlphaF(0.82);
        painter.setPen(Qt::NoPen);
        painter.setBrush(shade);
        painter.drawRoundedRect(QRectF(thumb.left(), thumb.bottom() - 34, thumb.width(), 34), 5, 5);
        painter.setBrush(Theme::color(QStringLiteral("inputBg")));
        painter.drawRoundedRect(bar, 2, 2);
        if (m_fraction >= 0) {
            painter.setBrush(Theme::color(QStringLiteral("accent")));
            painter.drawRoundedRect(QRectF(bar.left(), bar.top(), bar.width() * qBound(0.0, m_fraction, 1.0), bar.height()), 2, 2);
        }
        QFont small = font();
        small.setPointSizeF(font().pointSizeF() * 0.8);
        painter.setFont(small);
        painter.setPen(Theme::color(QStringLiteral("text")));
        painter.drawText(label, Qt::AlignHCenter | Qt::AlignVCenter,
                         QFontMetrics(small).elidedText(m_progressText, Qt::ElideRight, int(label.width()) - 8));
    }
    if (m_corner) {  // 右上角按钮的圆形底座：缩略图颜色杂时也看得清
        painter.setOpacity(1);
        painter.setPen(Qt::NoPen);
        QColor base = Theme::color(QStringLiteral("tileBg"));
        base.setAlphaF(0.82);
        painter.setBrush(base);
        const QRectF corner = QRectF(m_corner->geometry());
        painter.drawEllipse(corner.center(), corner.width() / 2.0, corner.height() / 2.0);
        if (m_missing)
            painter.setOpacity(0.45);
    }

    QFont nameFont = font();
    nameFont.setWeight(QFont::Medium);
    painter.setFont(nameFont);
    painter.setPen(Theme::color(m_warning ? QStringLiteral("danger") : QStringLiteral("text")));
    const QRectF text(card.left() + 8, thumb.bottom() + 4, card.width() - 16, kTextHeight);
    painter.drawText(text, Qt::AlignHCenter | Qt::AlignVCenter,
                     QFontMetrics(nameFont).elidedText(m_name, Qt::ElideMiddle, int(text.width())));
}

FileGrid::FileGrid(QWidget *parent) : QWidget(parent)
{
    QSizePolicy policy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
}

void FileGrid::addTile(FileTile *tile)
{
    tile->setParent(this);
    m_tiles.append(tile);
    tile->show();
    updateGeometry();
    layoutTiles();
}

int FileGrid::columnsFor(int width) const
{
    return qMax(1, (width + kGap) / (kMinTileWidth + kGap));
}

int FileGrid::heightForWidth(int width) const
{
    if (m_tiles.isEmpty())
        return 0;
    const int columns = columnsFor(width);
    const int tileWidth = (width - (columns - 1) * kGap) / columns;
    const int rows = int((m_tiles.size() + columns - 1) / columns);
    return rows * FileTile::heightFor(tileWidth) + (rows - 1) * kGap + kGap;
}

QSize FileGrid::sizeHint() const
{
    // 宽度不提要求(跟着侧边栏)，免得把列表撑宽
    return {kMinTileWidth, heightForWidth(kMinTileWidth * 2 + kGap)};
}

QSize FileGrid::minimumSizeHint() const
{
    return {kMinTileWidth, 0};
}

void FileGrid::resizeEvent(QResizeEvent *)
{
    layoutTiles();
}

void FileGrid::layoutTiles()
{
    const int columns = columnsFor(width());
    const int tileWidth = (width() - (columns - 1) * kGap) / columns;
    const int tileHeight = FileTile::heightFor(tileWidth);
    for (int i = 0; i < m_tiles.size(); ++i) {
        const int row = i / columns;
        const int column = i % columns;
        m_tiles[i]->setGeometry(column * (tileWidth + kGap), kGap / 2 + row * (tileHeight + kGap), tileWidth, tileHeight);
    }
}
