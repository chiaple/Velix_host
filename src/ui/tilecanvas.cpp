#include "ui/tilecanvas.h"

#include <QMouseEvent>
#include <QPainter>

#include <cmath>

#include "data/gridplacement.h"
#include "ui/theme.h"
#include "ui/tile.h"

namespace {

constexpr int kExtraRows = 6;  // 拖动时画布底下多留几行空白，方便把控件往下拖

// 颜色从当前外观里现取(见 Theme::color)
QColor hintColor() { return Theme::color(QStringLiteral("disabledText")); }
QColor gridDotColor() { return Theme::color(QStringLiteral("border")); }
QColor previewOkColor() { return Theme::color(QStringLiteral("accent")); }
QColor previewBlockedColor() { return Theme::color(QStringLiteral("danger")); }

} // namespace

TileCanvas::TileCanvas(QWidget *parent)
    : QWidget(parent)
{
    setMinimumWidth(kColumns * 12);
}

double TileCanvas::columnWidth() const
{
    return (width() - (kColumns - 1) * kGap) / double(kColumns);
}

// 格子 -> 像素：第 c 列的左边 = c × (列宽 + 间距)
QRect TileCanvas::cellsToPixels(const QRect &cells) const
{
    const double column = columnWidth();
    const int x = int(std::round(cells.x() * (column + kGap)));
    const int y = cells.y() * (kRowHeight + kGap);
    const int w = int(std::round(cells.width() * column + (cells.width() - 1) * kGap));
    const int h = cells.height() * kRowHeight + (cells.height() - 1) * kGap;
    return {x, y, w, h};
}

QPoint TileCanvas::cellAt(const QPoint &pos) const
{
    return {qBound(0, int(pos.x() / (columnWidth() + kGap)), kColumns - 1),
            qMax(0, pos.y() / (kRowHeight + kGap))};
}

QList<QRect> TileCanvas::occupiedExcept(const Tile *tile) const
{
    QList<QRect> occupied;
    for (const Tile *other : m_tiles) {
        if (other != tile)
            occupied.append(other->gridRect());
    }
    return occupied;
}

void TileCanvas::addTile(Tile *tile, QRect cells)
{
    if (cells.isEmpty())
        cells = QRect(QPoint(0, 0), tile->defaultGridSize());

    const QList<QRect> occupied = occupiedExcept(nullptr);
    if (!GridPlacement::isFree(cells, occupied, kColumns))
        cells.moveTopLeft(GridPlacement::findFreeSpot(cells.size(), occupied, kColumns));

    tile->setParent(this);
    tile->setGridRect(cells);
    tile->installEventFilter(this);                 // 标题栏拖动
    tile->resizeGrip()->installEventFilter(this);   // 右下角缩放
    connect(tile, &Tile::minimumGridSizeChanged, this, [this, tile] { growToMinimum(tile); });
    m_tiles.append(tile);

    layoutTiles();
    tile->show();
}

void TileCanvas::removeTile(Tile *tile)
{
    m_tiles.removeOne(tile);
    layoutTiles();
    update();
}

// 按每个控件的格子算出像素位置，摆好；画布高度跟着最下面的控件变
void TileCanvas::layoutTiles()
{
    for (Tile *tile : m_tiles) {
        if (tile != m_dragTile)  // 正在拖的那个跟着鼠标走，不归这里摆
            tile->setGeometry(cellsToPixels(tile->gridRect()));
    }

    // 平时刚好放下所有控件；拖动时多留几行，才能往下拖到新的一行
    int rows = GridPlacement::bottomRow(occupiedExcept(nullptr));
    if (m_dragMode != DragMode::None)
        rows += kExtraRows;
    setMinimumHeight(rows * (kRowHeight + kGap));
    placeEmptyWidget();
}

void TileCanvas::setEmptyWidget(QWidget *widget)
{
    m_emptyWidget = widget;
    widget->setParent(this);
    placeEmptyWidget();
}

void TileCanvas::placeEmptyWidget()
{
    if (!m_emptyWidget)
        return;
    m_emptyWidget->setVisible(m_tiles.isEmpty());
    m_emptyWidget->adjustSize();  // 按内容算出合适的大小
    QRect area(QPoint(0, 0), m_emptyWidget->size());
    area.moveCenter(rect().center());
    m_emptyWidget->setGeometry(area);
}

// 控件需要的最小尺寸变大了：往右、往下拉大到最小尺寸。那里被别的控件占着就不动，让用户自己挪
void TileCanvas::growToMinimum(Tile *tile)
{
    if (!m_tiles.contains(tile))
        return;
    const QRect cells = tile->gridRect();
    const QRect grown(cells.topLeft(), cells.size().expandedTo(tile->minimumGridSize()));
    if (grown == cells || !GridPlacement::isFree(grown, occupiedExcept(tile), kColumns))
        return;
    tile->setGridRect(grown);
    layoutTiles();
}

void TileCanvas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    layoutTiles();  // 列宽跟着画布宽度变
}

void TileCanvas::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (m_tiles.isEmpty()) {
        if (m_emptyWidget)
            return;  // 说明文字在 m_emptyWidget 里
        painter.setPen(hintColor());
        painter.drawText(rect(), Qt::AlignCenter, tr("空白页面\n右键空白处，或者点上面的「＋ 添加」放控件"));
        return;
    }

    if (m_dragMode == DragMode::None)
        return;

    // 拖动时：画出所有格子的位置(小点)，再画松手后的落点
    painter.setPen(Qt::NoPen);
    painter.setBrush(gridDotColor());
    const int rows = height() / (kRowHeight + kGap) + 1;
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < kColumns; ++column) {
            const QRect cell = cellsToPixels(QRect(column, row, 1, 1));
            painter.drawEllipse(QPointF(cell.center()), 1.5, 1.5);
        }
    }

    const QColor color = m_previewFree ? previewOkColor() : previewBlockedColor();
    QColor fill = color;
    fill.setAlpha(40);
    painter.setPen(QPen(color, 1.5, Qt::DashLine));
    painter.setBrush(fill);
    painter.drawRoundedRect(QRectF(cellsToPixels(m_preview)).adjusted(1, 1, -1, -1), 8, 8);
}

// 控件和它的缩放把手收到的鼠标事件都先到这里
bool TileCanvas::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type type = event->type();
    if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove && type != QEvent::MouseButtonRelease)
        return QWidget::eventFilter(watched, event);

    auto *mouse = static_cast<QMouseEvent *>(event);
    const QPoint global = mouse->globalPosition().toPoint();

    if (type == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
        for (Tile *tile : m_tiles) {
            if (watched == tile->resizeGrip()) {
                beginDrag(tile, DragMode::Resize, global);
                return true;
            }
            if (watched == tile && tile->isInHeader(mouse->position().toPoint())) {
                beginDrag(tile, DragMode::Move, global);
                return true;
            }
        }
    } else if (type == QEvent::MouseMove && m_dragMode != DragMode::None) {
        updateDrag(global);
        return true;
    } else if (type == QEvent::MouseButtonRelease && m_dragMode != DragMode::None) {
        endDrag();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void TileCanvas::beginDrag(Tile *tile, DragMode mode, const QPoint &globalPos)
{
    m_dragMode = mode;
    m_dragTile = tile;
    m_dragStartMouse = globalPos;
    m_dragStartGeometry = tile->geometry();
    m_preview = tile->gridRect();
    m_previewFree = true;

    tile->raise();  // 拖动的控件放到最上层
    if (mode == DragMode::Move)
        setCursor(Qt::ClosedHandCursor);
    layoutTiles();  // 画布底下多留几行
    update();
}

void TileCanvas::updateDrag(const QPoint &globalPos)
{
    const QPoint delta = globalPos - m_dragStartMouse;
    const double columnStride = columnWidth() + kGap;
    const int rowStride = kRowHeight + kGap;
    const QRect start = m_dragTile->gridRect();

    if (m_dragMode == DragMode::Move) {
        // 控件跟着鼠标走；落点 = 离控件左上角最近的格子
        const QRect moved = m_dragStartGeometry.translated(delta);
        m_dragTile->move(moved.topLeft());

        const int column = qBound(0, int(std::round(moved.x() / columnStride)), kColumns - start.width());
        const int row = qMax(0, int(std::round(double(moved.y()) / rowStride)));
        m_preview = QRect(QPoint(column, row), start.size());
    } else {
        // 控件跟着鼠标变大变小；格数 = 离像素尺寸最近的整格数，不小于最小尺寸、不超出右边界
        const QSize size = m_dragStartGeometry.size() + QSize(delta.x(), delta.y());
        m_dragTile->resize(size.expandedTo(QSize(40, 40)));

        const QSize minimum = m_dragTile->minimumGridSize();
        const int columns = qBound(minimum.width(), int(std::round((size.width() + kGap) / columnStride)),
                                   kColumns - start.x());
        const int rows = qMax(minimum.height(), int(std::round(double(size.height() + kGap) / rowStride)));
        m_preview = QRect(start.topLeft(), QSize(columns, rows));
    }

    m_previewFree = GridPlacement::isFree(m_preview, occupiedExcept(m_dragTile), kColumns);
    update();
}

void TileCanvas::endDrag()
{
    if (m_previewFree)
        m_dragTile->setGridRect(m_preview);  // 落点空着：放下；被占了：什么都不改，下面会弹回原位

    m_dragMode = DragMode::None;
    m_dragTile = nullptr;
    unsetCursor();
    layoutTiles();
    update();
}
