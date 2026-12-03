#include "ui/tilecanvas.h"

#include <QEasingCurve>
#include <QMouseEvent>
#include <QLayout>
#include <QPainter>
#include <QPropertyAnimation>
#include <QSet>
#include <QUndoStack>
#include <QStyle>
#include <QUndoCommand>
#include <functional>

#include <cmath>

#include "ui/theme.h"
#include "ui/tile.h"

namespace {

// 命令模式：每次编辑记住正向操作和反向操作，撤销时只恢复涉及的控件。
class LayoutCommand : public QUndoCommand
{
public:
    LayoutCommand(TileCanvas *canvas, const QString &text, std::function<void()> forward, std::function<void()> backward,
                  std::function<void()> cleanup = {}, bool alreadyApplied = false)
        : QUndoCommand(text), m_canvas(canvas), m_forward(std::move(forward)), m_backward(std::move(backward)),
          m_cleanup(std::move(cleanup)), m_skipFirst(alreadyApplied) {}
    ~LayoutCommand() override { if (m_cleanup) m_cleanup(); }
    void redo() override {
        if (m_skipFirst) { m_skipFirst = false; return; }
        if (m_canvas) { emit m_canvas->historyActivated(); if (m_canvas) m_forward(); }
    }
    void undo() override { if (m_canvas) { emit m_canvas->historyActivated(); if (m_canvas) m_backward(); } }
private:
    QPointer<TileCanvas> m_canvas;
    std::function<void()> m_forward, m_backward, m_cleanup;
    bool m_skipFirst;
};

constexpr double kSnapPixels = 12;  // 边离邻居的边不到这么多像素就吸过去对齐
constexpr int kSettleMs = 200;      // 松手后滑到位的时间
// 适应内容比例(视频打开时)：变化幅度大，慢一点、两头缓，看得出是在平滑变形而不是跳过去
constexpr int kFitMs = 420;

// 颜色从当前外观里现取(见 Theme::color)
QColor hintColor() { return Theme::color(QStringLiteral("disabledText")); }
QColor previewOkColor() { return Theme::color(QStringLiteral("accent")); }

} // namespace

TileCanvas::TileCanvas(QWidget *parent, QUndoStack *history)
    : QWidget(parent)
    , m_undoStack(history ? history : new QUndoStack(this))
{
    if (!history) m_undoStack->setUndoLimit(100);
    setMinimumWidth(300);
}

double TileCanvas::columnWidth() const
{
    return width() / double(kColumns);
}

// 格子 -> 像素：先算出格子占的那块，再四周各缩进半个间距
QRect TileCanvas::cellsToPixels(const QRect &cells) const
{
    const double column = columnWidth();
    const int left = int(std::round(cells.x() * column));
    const int right = int(std::round((cells.x() + cells.width()) * column));
    const QRect area(left, cells.y() * kRowHeight, right - left, cells.height() * kRowHeight);
    return area.adjusted(kGap / 2, kGap / 2, -kGap / 2, -kGap / 2);
}

QPoint TileCanvas::cellAt(const QPoint &pos) const
{
    return {qBound(0, int(pos.x() / columnWidth()), kColumns - 1), qMax(0, pos.y() / kRowHeight)};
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

void TileCanvas::addTile(Tile *tile, QRect cells, bool record)
{
    if (cells.isEmpty())
        cells = QRect(QPoint(0, 0), tile->defaultGridSize());

    const QList<QRect> occupied = occupiedExcept(nullptr);
    if (!GridPlacement::isFree(cells, occupied, kColumns))
        cells.moveTopLeft(GridPlacement::findFreeSpot(cells.size(), occupied, kColumns));

    tile->setParent(this);
    if (record) {
        const QPointer<Tile> guarded(tile);
        m_undoStack->push(new LayoutCommand(this, tr("添加控件"), [this, guarded, cells] {
            if (guarded) addTile(guarded, cells);
        }, [this, guarded] {
            if (guarded) { removeTile(guarded); guarded->hide(); }
        }, [lifetime = retainTile(tile)] {
            Q_UNUSED(lifetime);
        }));
        return;
    }
    tile->setLayoutLocked(m_layoutLocked);
    tile->setGridRect(cells);
    tile->installEventFilter(this);                 // 标题栏拖动
    tile->resizeGrip()->installEventFilter(this);   // 右下角缩放
    connect(tile, &Tile::minimumGridSizeChanged, this, [this, tile] { growToMinimum(tile); });
    connect(tile, &Tile::aspectRatioRequested, this, [this, tile](double ratio) { fitAspectRatio(tile, ratio); });
    // 按住按钮这种拖动把手移动：鼠标事件被按钮接住了，上面的事件过滤器收不到，由控件转告这里
    connect(tile, &Tile::handleDragStarted, this, [this](Tile *dragged, const QPoint &start) {
        beginDrag(dragged, DragMode::Move, start);
    });
    connect(tile, &Tile::handleDragMoved, this, [this](const QPoint &pos) {
        if (m_dragMode != DragMode::None)
            updateDrag(pos);
    });
    connect(tile, &Tile::handleDragFinished, this, [this] {
        if (m_dragMode != DragMode::None)
            endDrag();
    });
    m_tiles.append(tile);

    layoutTiles();
    tile->show();
}

void TileCanvas::removeTile(Tile *tile)
{
    tile->removeEventFilter(this);
    tile->resizeGrip()->removeEventFilter(this);
    disconnect(tile, nullptr, this, nullptr);
    if (QPropertyAnimation *animation = m_settling.take(tile))
        animation->stop();  // DeleteWhenStopped：停下就删
    m_tiles.removeOne(tile);
    layoutTiles();
    update();
}

void TileCanvas::closeTile(Tile *tile)
{
    if (m_layoutLocked || !m_tiles.contains(tile))
        return;
    const QPointer<Tile> guarded(tile);
    const QRect cells = tile->gridRect();
    m_undoStack->push(new LayoutCommand(this, tr("关闭控件"), [this, guarded] {
        if (guarded) { removeTile(guarded); guarded->hide(); }
    }, [this, guarded, cells] {
        if (guarded) addTile(guarded, cells);
    }, [lifetime = retainTile(tile)] {
        Q_UNUSED(lifetime);
    }));
}

std::shared_ptr<Tile> TileCanvas::retainTile(Tile *tile)
{
    // 多个历史命令可能指向同一控件；最后一条引用释放时才回收关闭的控件。
    // QPointer 防止页面已销毁时再次删除，deleteLater 避免在鼠标回调里释放。
    for (auto it = m_historyTiles.begin(); it != m_historyTiles.end();) {
        if (it.value().expired()) it = m_historyTiles.erase(it); else ++it;
    }
    auto lifetime = m_historyTiles.value(tile).lock();
    if (!lifetime) {
        lifetime = std::shared_ptr<Tile>(tile, [guarded = QPointer<Tile>(tile)](Tile *) {
            if (guarded && guarded->isHidden()) guarded->deleteLater();
        });
        m_historyTiles.insert(tile, lifetime);
    }
    return lifetime;
}

void TileCanvas::restoreGeometry(Tile *tile, const QRect &cells)
{
    if (!tile || !m_tiles.contains(tile))
        return;
    if (QPropertyAnimation *animation = m_settling.take(tile))
        animation->stop();
    tile->setGridRect(cells);
    layoutTiles();
    update();
}

bool TileCanvas::moveTile(Tile *tile, QRect cells, bool record)
{
    if (m_layoutLocked || !tile || !m_tiles.contains(tile))
        return false;
    const QSize minimum = tile->minimumGridSize();
    const int w = qBound(minimum.width(), cells.width() > 0 ? cells.width() : tile->gridRect().width(), kColumns);
    const int h = qMax(minimum.height(), cells.height() > 0 ? cells.height() : tile->gridRect().height());
    QRect target(qBound(0, cells.x(), kColumns - w), qMax(0, cells.y()), w, h);
    const QList<QRect> occupied = occupiedExcept(tile);
    const QSizeF weight(columnWidth() > 0 ? columnWidth() : 4.0, double(kRowHeight));
    if (!GridPlacement::isFree(target, occupied, kColumns))
        target = GridPlacement::nearestFree(target, occupied, kColumns, weight);

    const QRect before = tile->gridRect();
    if (before == target)
        return true;

    if (QPropertyAnimation *animation = m_settling.take(tile))
        animation->stop();
    tile->setGridRect(target);
    settle(tile);
    layoutTiles();
    update();

    if (record) {
        const QPointer<Tile> guarded(tile);
        m_undoStack->push(new LayoutCommand(
            this, tr("移动控件"),
            [this, guarded, target] { restoreGeometry(guarded, target); },
            [this, guarded, before] { restoreGeometry(guarded, before); },
            [lifetime = retainTile(tile)] { Q_UNUSED(lifetime); }, true));
    }
    return true;
}

bool TileCanvas::arrangeTiles(const QList<QPair<Tile *, QRect>> &placements, bool record)
{
    if (m_layoutLocked)
        return false;

    QSet<const Tile *> targeted;
    for (const auto &item : placements) {
        if (item.first && m_tiles.contains(item.first))
            targeted.insert(item.first);
    }
    QList<QRect> occupied;
    for (const Tile *other : m_tiles) {
        if (!targeted.contains(other))
            occupied.append(other->gridRect());
    }

    struct Change {
        QPointer<Tile> tile;
        QRect before;
        QRect after;
    };
    QList<Change> changes;
    QSet<const Tile *> seen;
    const QSizeF weight(columnWidth() > 0 ? columnWidth() : 4.0, double(kRowHeight));

    for (const auto &[tile, desired] : placements) {
        if (!tile || !m_tiles.contains(tile) || seen.contains(tile))
            continue;
        seen.insert(tile);
        const QSize minimum = tile->minimumGridSize();
        const int w = qBound(minimum.width(), desired.width() > 0 ? desired.width() : tile->gridRect().width(), kColumns);
        const int h = qMax(minimum.height(), desired.height() > 0 ? desired.height() : tile->gridRect().height());
        QRect target(qBound(0, desired.x(), kColumns - w), qMax(0, desired.y()), w, h);
        if (!GridPlacement::isFree(target, occupied, kColumns))
            target = GridPlacement::nearestFree(target, occupied, kColumns, weight);
        occupied.append(target);
        if (tile->gridRect() != target)
            changes.append({tile, tile->gridRect(), target});
    }

    if (changes.isEmpty())
        return true;

    for (const Change &c : changes) {
        if (QPropertyAnimation *animation = m_settling.take(c.tile))
            animation->stop();
        c.tile->setGridRect(c.after);
        settle(c.tile);
    }
    layoutTiles();
    update();

    if (record) {
        QList<std::shared_ptr<Tile>> retained;
        retained.reserve(changes.size());
        for (const Change &c : changes)
            retained.append(retainTile(c.tile));
        m_undoStack->push(new LayoutCommand(
            this, tr("排列控件"),
            [this, changes] {
                for (const Change &c : changes) {
                    if (!c.tile || !m_tiles.contains(c.tile))
                        continue;
                    if (QPropertyAnimation *a = m_settling.take(c.tile))
                        a->stop();
                    c.tile->setGridRect(c.after);
                }
                layoutTiles();
                update();
            },
            [this, changes] {
                for (const Change &c : changes) {
                    if (!c.tile || !m_tiles.contains(c.tile))
                        continue;
                    if (QPropertyAnimation *a = m_settling.take(c.tile))
                        a->stop();
                    c.tile->setGridRect(c.before);
                }
                layoutTiles();
                update();
            },
            [retained = std::move(retained)] { Q_UNUSED(retained); }, true));
    }
    return true;
}

// 按每个控件的格子算出像素位置，摆好；画布高度跟着最下面的控件变
void TileCanvas::layoutTiles()
{
    for (Tile *tile : m_tiles) {
        if (tile == m_dragTile)
            continue;  // 正在拖的那个跟着鼠标走，不归这里摆
        const QRect target = cellsToPixels(tile->gridRect());
        if (QPropertyAnimation *animation = m_settling.value(tile))
            animation->setEndValue(target);  // 正在滑：改终点(比如画布宽度变了)，接着滑
        else
            tile->setGeometry(target);
    }

    // 平时刚好放下所有控件；拖动时还要放得下正在拖的控件和落点框，往下拖到新的一行时画布跟着变高。
    // 以前是一开始拖就多留 150 像素，内容本来快占满时，多出来的高度让滚动区冒出竖直滚动条，
    // 滚动条占掉十几像素宽，画布变窄、所有控件跟着往左缩一点。现在只在真拖到底下时才变高
    int height = GridPlacement::bottomRow(occupiedExcept(nullptr)) * kRowHeight;
    if (m_dragMode != DragMode::None)
        height = qMax(height, m_dragBottom);
    setMinimumHeight(height);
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
    // 先套上样式表再算大小：没套之前字号、按钮内边距还是默认的，算小了，按钮会压住上面的说明(用户截图)
    m_emptyWidget->ensurePolished();
    if (m_emptyWidget->layout())
        m_emptyWidget->layout()->invalidate();
    m_emptyWidget->adjustSize();  // 按内容算出合适的大小
    QRect area(QPoint(0, 0), m_emptyWidget->size());
    area.moveCenter(rect().center());
    m_emptyWidget->setGeometry(area);
}

// 控件需要的最小尺寸变大了：往右、往下拉大到最小尺寸。那里被别的控件占着就不动，让用户自己挪
void TileCanvas::growToMinimum(Tile *tile)
{
    if (m_layoutLocked)
        return;
    if (!m_tiles.contains(tile))
        return;
    const QRect cells = tile->gridRect();
    const QRect grown(cells.topLeft(), cells.size().expandedTo(tile->minimumGridSize()));
    if (grown == cells || !GridPlacement::isFree(grown, occupiedExcept(tile), kColumns))
        return;
    tile->setGridRect(grown);
    layoutTiles();
}

// 保持宽度、按长宽比算高度；往下挡住了别的控件就保持高度、改宽度(变窄总放得下)。左上角不动
void TileCanvas::fitAspectRatio(Tile *tile, double ratio)
{
    if (m_layoutLocked || !m_tiles.contains(tile) || !(ratio > 0.05 && ratio < 20.0))
        return;
    const QRect cells = tile->gridRect();
    const QRect pixels = cellsToPixels(cells);
    // 边框、内边距：控件大小减去放内容的那块
    const QSize content = tile->contentAreaSize();
    const int insetW = qMax(0, tile->width() - content.width());
    const int insetH = qMax(0, tile->height() - content.height());
    const QSize minimum = tile->minimumGridSize();
    const QList<QRect> occupied = occupiedExcept(tile);

    const double wantHeight = (pixels.width() - insetW) / ratio + insetH;
    QRect fitted(cells.topLeft(), QSize(cells.width(), qMax(minimum.height(), int(std::round((wantHeight + kGap) / kRowHeight)))));
    if (!GridPlacement::isFree(fitted, occupied, kColumns)) {
        const double wantWidth = (pixels.height() - insetH) * ratio + insetW;
        const int columns = qBound(minimum.width(), int(std::round((wantWidth + kGap) / columnWidth())), kColumns - cells.x());
        fitted = QRect(cells.topLeft(), QSize(columns, cells.height()));
        if (!GridPlacement::isFree(fitted, occupied, kColumns))
            return;
    }
    if (fitted == cells)
        return;

    const QPointer<Tile> guarded(tile);
    // 滑到新大小(跟拖完松手一样的动画)，不突变
    m_undoStack->push(new LayoutCommand(this, tr("适应内容比例"), [this, guarded, fitted] {
        if (guarded) { guarded->setGridRect(fitted); settle(guarded, kFitMs, QEasingCurve::InOutCubic); layoutTiles(); }
    }, [this, guarded, cells] {
        if (guarded) { guarded->setGridRect(cells); settle(guarded, kFitMs, QEasingCurve::InOutCubic); layoutTiles(); }
    }));
}

void TileCanvas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    layoutTiles();  // 列宽跟着画布宽度变
}

void TileCanvas::setScreen(bool screen)
{
    if (screen == isScreen())
        return;
    setProperty("screen", screen);
    // 样式表按属性选的：属性变了要让这一页上的控件重新套一遍样式；自己画的控件重画一遍换颜色
    const QList<QWidget *> widgets = findChildren<QWidget *>();
    for (QWidget *widget : widgets) {
        style()->unpolish(widget);
        style()->polish(widget);
        widget->update();
    }
    update();
}

void TileCanvas::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    if (isScreen())
        painter.fillRect(rect(), Theme::color(QStringLiteral("screenBg")));  // 不透明：开着毛玻璃也是黑底
    painter.setRenderHint(QPainter::Antialiasing);

    if (m_tiles.isEmpty()) {
        if (m_emptyWidget)
            return;  // 说明文字在 m_emptyWidget 里
        painter.setPen(hintColor());
        painter.drawText(rect(), Qt::AlignCenter, tr("空白页面\n右键空白处，或者点上面的「工作台」菜单放控件"));
        return;
    }

    if (m_dragMode == DragMode::None)
        return;

    // 落点：只在想放的地方被占了、松手后控件会滑到别处时画出来
    const QColor color = previewOkColor();
    if (previewShown()) {
        QColor fill = color;
        fill.setAlpha(40);
        painter.setPen(QPen(color, 1.5, Qt::DashLine));
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF(cellsToPixels(m_preview)).adjusted(1, 1, -1, -1), 8, 8);
    }

    // 对齐参考线：画在格子之间的空隙正中，不会被控件挡住
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    for (const GridPlacement::Guide &guide : std::as_const(m_guides))
        painter.drawRect(guideToPixels(guide));
}

QRect TileCanvas::guideToPixels(const GridPlacement::Guide &guide) const
{
    // 格线正好在两个控件之间的空隙正中(控件四周各缩进半个间距)；最外面的贴着画布边
    const double column = columnWidth();
    if (guide.orientation == Qt::Vertical) {
        const int x = qBound(0, int(std::round(guide.position * column)), width() - 1);
        const int top = guide.from * kRowHeight + kGap / 2;
        return {x, top, 1, guide.to * kRowHeight - kGap / 2 - top};
    }
    const int y = qMax(0, guide.position * kRowHeight);
    const int left = int(std::round(guide.from * column)) + kGap / 2;
    return {left, y, int(std::round(guide.to * column)) - kGap / 2 - left, 1};
}

bool TileCanvas::previewShown() const
{
    if (!m_dragTile)
        return false;
    // 差不到 16 像素(吸附、取整造成的)：控件自己就快在那儿了，不用画框
    const QRect target = cellsToPixels(m_preview);
    const QRect now = m_dragTile->geometry();
    const QPoint offset = target.topLeft() - now.topLeft();
    const QSize grow = target.size() - now.size();
    return offset.manhattanLength() > 16 || qAbs(grow.width()) + qAbs(grow.height()) > 16;
}

QRect TileCanvas::dragOverlayRect() const
{
    QRect area;
    if (previewShown())
        area = cellsToPixels(m_preview).adjusted(-2, -2, 2, 2);
    for (const GridPlacement::Guide &guide : m_guides)
        area |= guideToPixels(guide).adjusted(-1, -1, 1, 1);
    return area;
}

// 控件和它的缩放把手收到的鼠标事件都先到这里
bool TileCanvas::eventFilter(QObject *watched, QEvent *event)
{
    if (m_layoutLocked)
        return QWidget::eventFilter(watched, event);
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
    if (m_layoutLocked)
        return;
    m_dragMode = mode;
    m_dragTile = tile;
    m_dragStartMouse = globalPos;
    m_dragStartGeometry = tile->geometry();
    m_preview = tile->gridRect();
    m_dragBottom = 0;
    m_guides.clear();

    // 上一次松手后还没滑到位：停在半路，从那里接着拖
    if (QPropertyAnimation *animation = m_settling.take(tile)) {
        animation->stop();
        m_dragStartGeometry = tile->geometry();
    }

    tile->raise();  // 拖动的控件放到最上层
    if (mode == DragMode::Move)
        setCursor(Qt::ClosedHandCursor);
    update();
}

void TileCanvas::setLayoutLocked(bool locked)
{
    if (locked && m_dragMode != DragMode::None)
        endDrag();
    m_layoutLocked = locked;
    if (m_emptyWidget)
        m_emptyWidget->setEnabled(!locked);
    for (Tile *tile : std::as_const(m_tiles))
        tile->setLayoutLocked(locked);
}

void TileCanvas::updateDrag(const QPoint &globalPos)
{
    const QPoint delta = globalPos - m_dragStartMouse;
    const double column = columnWidth();
    const QSizeF weight(column, kRowHeight);  // 比远近时按像素算，横竖一格不一样大
    const QSizeF threshold(kSnapPixels / column, kSnapPixels / kRowHeight);  // 吸附距离换算成格
    const QRect start = m_dragTile->gridRect();
    const QList<QRect> occupied = occupiedExcept(m_dragTile);
    const QRect oldOverlay = dragOverlayRect();

    if (m_dragMode == DragMode::Move) {
        // 控件跟着鼠标走(不取整，所以是顺滑的)；落点 = 先跟邻居吸附对齐，再找最近的空位
        const QRect moved = m_dragStartGeometry.translated(delta);
        m_dragTile->move(moved.topLeft());

        // 控件的像素位置往外扩半个间距，就是它格子的位置
        const QPointF desired((moved.x() - kGap / 2) / column, double(moved.y() - kGap / 2) / kRowHeight);
        const QPoint topLeft = GridPlacement::snapMove(desired, start.size(), occupied, kColumns, threshold);
        m_preview = GridPlacement::nearestFree(QRect(topLeft, start.size()), occupied, kColumns, weight);
    } else {
        // 想拉到多大(小数格)；右边、下边先吸到邻居的边上，再在不碰到邻居的范围里取最近的
        QSize mouse = m_dragStartGeometry.size() + QSize(delta.x(), delta.y());
        const double lockedRatio = m_dragTile->aspectLock();
        if (lockedRatio > 0) {
            // 锁定了长宽比：按宽度算高度(内容区保持比例，边框内边距另算)
            const QSize content = m_dragTile->contentAreaSize();
            const int insetW = qMax(0, m_dragTile->width() - content.width());
            const int insetH = qMax(0, m_dragTile->height() - content.height());
            mouse.setHeight(int(std::round((mouse.width() - insetW) / lockedRatio)) + insetH);
        }
        const QSizeF desired((mouse.width() + kGap) / column, double(mouse.height() + kGap) / kRowHeight);
        const QSize minimum = m_dragTile->minimumGridSize();
        // 锁定比例时不吸附到邻居的边上，吸过去比例就不对了
        const QSize snapped = lockedRatio > 0
            ? QSize(qMax(minimum.width(), int(std::round(desired.width()))), qMax(minimum.height(), int(std::round(desired.height()))))
            : GridPlacement::snapResize(start.topLeft(), desired, minimum, occupied, kColumns, threshold);
        const QSize size = GridPlacement::largestFree(start.topLeft(), snapped, minimum, occupied, kColumns, weight);
        m_preview = QRect(start.topLeft(), size);

        // 控件本身跟着鼠标变大变小，但碰到邻居(或者画布右边)就停住，不盖到别人身上：
        // 算出这一行高度下最多能多宽、这个宽度下最多能多高
        const int wantRows = qMax(size.height(), int(std::ceil(desired.height()))) + 1;
        const int maxColumns = GridPlacement::largestFree(start.topLeft(), QSize(kColumns - start.x(), size.height()),
                                                          size, occupied, kColumns, weight).width();
        const int maxRows = GridPlacement::largestFree(start.topLeft(), QSize(size.width(), wantRows),
                                                       size, occupied, kColumns, weight).height();
        const QSize limit = cellsToPixels(QRect(start.topLeft(), QSize(maxColumns, maxRows))).size();
        m_dragTile->resize(mouse.boundedTo(limit).expandedTo(QSize(40, 40)));
    }

    m_guides = GridPlacement::alignmentGuides(m_preview, occupied);

    // 控件或落点框拖到了画布底下：画布加高，放得下才能落到新的一行
    m_dragBottom = qMax(m_dragTile->geometry().bottom(), cellsToPixels(m_preview).bottom()) + kGap;
    if (m_dragBottom > minimumHeight())
        setMinimumHeight(m_dragBottom);
    // 只重画落点框和参考线变了的地方：整块画布重画的话，底下的波形控件也得跟着重画，拖起来会卡
    update(oldOverlay | dragOverlayRect());
}

void TileCanvas::endDrag()
{
    Tile *tile = m_dragTile;
    const QRect before = tile->gridRect();
    const QString operation = m_dragMode == DragMode::Move ? tr("移动控件") : tr("缩放控件");
    // 落点总是空位，直接放下。唯一的例外：控件的最小尺寸比现在大又没地方长(见 growToMinimum)，那就不改
    if (GridPlacement::isFree(m_preview, occupiedExcept(tile), kColumns))
        tile->setGridRect(m_preview);

    m_dragMode = DragMode::None;
    m_dragTile = nullptr;
    m_guides.clear();
    unsetCursor();
    settle(tile);   // 从松手的位置滑过去，不是一下跳过去
    layoutTiles();
    update();
    const QRect after = tile->gridRect();
    if (before != after) {
        const QPointer<Tile> guarded(tile);
        m_undoStack->push(new LayoutCommand(this, operation,
            [this, guarded, after] { restoreGeometry(guarded, after); },
            [this, guarded, before] { restoreGeometry(guarded, before); },
            [lifetime = retainTile(tile)] { Q_UNUSED(lifetime); }, true));
    }
}

void TileCanvas::settle(Tile *tile, int durationMs, QEasingCurve::Type easing)
{
    const QRect target = cellsToPixels(tile->gridRect());
    if (QPropertyAnimation *running = m_settling.take(tile))
        running->stop();  // DeleteWhenStopped：停下就删；下面从现在的位置接着滑
    if (tile->geometry() == target)
        return;
    // QPropertyAnimation：在一段时间里把某个属性(这里是控件的 geometry)从起点一点点改到终点，
    // 每一帧由 Qt 的定时器推动，跟单片机里用定时器中断做斜坡给定一个意思。
    // OutCubic：开始快、快到了慢下来，像 macOS 里东西"落"到位的感觉
    auto *animation = new QPropertyAnimation(tile, "geometry", this);
    animation->setDuration(durationMs);
    animation->setEasingCurve(easing);
    animation->setStartValue(tile->geometry());
    animation->setEndValue(target);
    connect(animation, &QPropertyAnimation::finished, this, [this, tile, animation] {
        if (m_settling.value(tile) == animation)
            m_settling.remove(tile);
    });
    m_settling.insert(tile, animation);
    animation->start(QAbstractAnimation::DeleteWhenStopped);  // 放完自己删掉
}
