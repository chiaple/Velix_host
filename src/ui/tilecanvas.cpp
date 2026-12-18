#include "ui/tilecanvas.h"

#include <QCloseEvent>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QLabel>
#include <QScreen>

#include <algorithm>
#include <QTimer>
#include <QVBoxLayout>
#include <QMouseEvent>
#include <QResizeEvent>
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
#ifdef Q_OS_WIN
#include "ui/winwindow.h"
#endif
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif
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

// 放控件的独立窗口：没有系统标题栏，画成跟工作台上一样的圆角卡片。
// 按住控件名称挪窗口、右下角把手改大小都由页面(TileCanvas::eventFilter)处理
class FloatingTileWindow : public QWidget
{
public:
    // fitSize：锁定了长宽比时按比例算窗口大小(byHeight：保持高度算宽度)
    using FitSize = std::function<QSize(QSize size, bool byHeight)>;
    FloatingTileWindow(Tile *tile, QWidget *owner, FitSize fitSize)
        : QWidget(owner, Qt::Window | Qt::FramelessWindowHint)
        , m_tile(tile)
        , m_fitSize(std::move(fitSize))
    {
#ifdef Q_OS_WIN
        // Windows：无边框又透明的窗口是分层窗口，每帧 CPU 合成，视频、示波器会卡。不透明，圆角让系统画
        setAttribute(Qt::WA_OpaquePaintEvent);
        WinWindow::setRoundedCorners(this);
#else
        setAttribute(Qt::WA_TranslucentBackground);  // 圆角外面透明(macOS、Linux 由窗口系统合成，不影响速度)
#endif
        setWindowTitle(tile->title());
        connect(tile, &Tile::titleTextChanged, this, &QWidget::setWindowTitle);  // 改名后任务栏 / 调度中心里的名称跟着变
        connect(Theme::notifier(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(tile);
#ifdef Q_OS_MACOS
        // macOS：拖边缘缩放由系统按比例算(见 syncNativeRatio)，松手后再精确校正一次
        m_liveResizeEnd.setInterval(120);
        m_liveResizeEnd.setSingleShot(true);
        connect(&m_liveResizeEnd, &QTimer::timeout, this, [this] {
            if (MacWindow::inLiveResize(this))
                m_liveResizeEnd.start();
            else
                correctRatio(m_lastByHeight);
        });
        // 内容的比例锁定变了(视频点了解除锁定)、按比例滑动的动画放完了：系统那边也跟着变
        m_ratioWatch.setInterval(300);
        connect(&m_ratioWatch, &QTimer::timeout, this, [this] {
            if (!m_tile || MacWindow::inLiveResize(this) || animating())
                return;
            const double ratio = m_tile->aspectLock();
            if (ratio != m_nativeRatio || (ratio > 0 && size() != m_nativeSize))
                syncNativeRatio();
        });
        m_ratioWatch.start();
#endif
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
#ifdef Q_OS_WIN
        painter.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));  // 圆角由系统裁
        painter.setPen(Theme::color(QStringLiteral("cardBorder")));
        painter.drawRect(rect().adjusted(0, 0, -1, -1));
        return;
#endif
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(Theme::color(QStringLiteral("cardBorder")), 1));
        painter.setBrush(Theme::color(QStringLiteral("windowBg")));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    }
    void closeEvent(QCloseEvent *event) override
    {
        event->ignore();  // 系统要关(比如 Alt+F4)：不删控件，跟着主窗口走
    }
    // 窗口大小不管怎么变的(macOS 上无边框窗口也能拖边缘缩放，走的是系统缩放，不经过右下角把手)，
    // 内容锁定了长宽比(视频)就校正回去：宽、高哪个变得多跟哪个。按比例滑过去的动画途中不管
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (m_correcting || !m_tile || !(m_tile->aspectLock() > 0) || !event->oldSize().isValid())
            return;
        if (animating())
            return;
        const QSize delta = event->size() - event->oldSize();
        const bool byHeight = std::abs(delta.height()) * m_tile->aspectLock() > std::abs(delta.width());
#ifdef Q_OS_MACOS
        if (MacWindow::inLiveResize(this)) {
            // 正在拖边缘：系统已经按比例在算，这里再改大小会跟系统抢，窗口就抖。松手后再校正
            m_lastByHeight = byHeight;
            m_liveResizeEnd.start();
            return;
        }
#endif
        correctRatio(byHeight);
    }

private:
    bool animating() const
    {
        for (const QPropertyAnimation *animation : findChildren<QPropertyAnimation *>(Qt::FindDirectChildrenOnly)) {
            if (animation->state() == QAbstractAnimation::Running)
                return true;
        }
        return false;
    }
    void correctRatio(bool byHeight)
    {
        if (m_tile && m_tile->aspectLock() > 0) {
            const QSize want = m_fitSize(size(), byHeight);
            if (std::abs(want.width() - width()) > 1 || std::abs(want.height() - height()) > 1) {
                m_correcting = true;
                resize(want);
                m_correcting = false;
            }
        }
#ifdef Q_OS_MACOS
        syncNativeRatio();
#endif
    }
#ifdef Q_OS_MACOS
    // 系统按整个窗口的宽高比锁定，内容外面那圈边框不随比例变，所以按现在的大小(已经校正过)设：
    // 拖动途中差一两个像素，松手后 correctRatio 补上
    void syncNativeRatio()
    {
        m_nativeRatio = m_tile ? m_tile->aspectLock() : 0.0;
        m_nativeSize = size();
        MacWindow::setAspectRatio(this, m_nativeRatio > 0 ? size() : QSize());
    }
    QTimer m_liveResizeEnd;
    QTimer m_ratioWatch;
    bool m_lastByHeight = false;
    double m_nativeRatio = -1;
    QSize m_nativeSize;
#endif
    QPointer<Tile> m_tile;
    FitSize m_fitSize;
    bool m_correcting = false;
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

TileCanvas::~TileCanvas()
{
    hideGhost();
    // 独立窗口挂在主窗口下面，不随画布删：页面关了，里面的控件连同窗口一起删掉
    const auto windows = m_floating.values();
    m_floating.clear();
    qDeleteAll(windows);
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
    for (Tile *other : m_tiles) {
        if (other != tile)
            occupied.append(other->gridRect());  // 独立窗口里的控件在原处留着占位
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
        if (m_floating.contains(dragged))
            startFloatingMove(dragged, start);
        else
            beginDrag(dragged, DragMode::Move, start);
    });
    connect(tile, &Tile::handleDragMoved, this, [this](const QPoint &pos) {
        if (m_floatingMove) {
            moveFloating(pos);
        } else if (m_dragMode != DragMode::None) {
            updateDrag(pos);
        }
    });
    connect(tile, &Tile::handleDragFinished, this, [this] {
        if (m_floatingMove) {
            finishFloatingMove();
        } else if (m_dragMode != DragMode::None) {
            endDrag();
        }
    });
    connect(tile, &Tile::floatToggleRequested, this, [this](Tile *target) {
        if (isFloating(target))
            dockTile(target);
        else
            floatTile(target);
    });
    m_tiles.append(tile);

    layoutTiles();
    tile->show();
}

void TileCanvas::removeTile(Tile *tile)
{
    if (m_floatingMove == tile) {
        m_floatingMove = nullptr;
        m_floatingPreview = false;
    }
    if (m_floatingResize == tile)
        m_floatingResize = nullptr;
    if (QWidget *window = m_floating.take(tile)) {
        // 在独立窗口里关掉：控件拿回画布(藏着，撤销时照常放回格子)，窗口删掉
        tile->hide();
        tile->setParent(this);
        tile->setFloating(false);
        window->deleteLater();
    }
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

void TileCanvas::syncPosition(Tile *tile, const QRect &cells)
{
    if (!tile || !m_tiles.contains(tile) || tile == m_dragTile)
        return;
    if (m_previewTile == tile) {
        m_previewTile.clear();
        m_previewExpiry.stop();
    }
    tile->setGridRect(cells);
    if (!m_floating.contains(tile) && tile->isVisible())
        settle(tile, 130);
    layoutTiles();
    update();
}

// Drag coordinates are transient. Never feed them to collision detection, undo or persistence.
QJsonObject TileCanvas::dragPreview() const
{
    if (!m_dragTile || !m_dragTile->isVisible() || columnWidth() <= 0) return {};
    const QRect rect = m_dragTile->geometry().adjusted(-kGap/2, -kGap/2, kGap/2, kGap/2);
    return {{"tile", m_tiles.indexOf(m_dragTile)}, {"type", m_dragTile->typeName()},
            {"x", rect.x()/columnWidth()}, {"y", double(rect.y())/kRowHeight},
            {"w", rect.width()/columnWidth()}, {"h", double(rect.height())/kRowHeight}};
}

void TileCanvas::previewRemote(const QJsonObject &preview)
{
    auto *tile = m_tiles.value(preview.value("tile").toInt(-1));
    if (m_previewTile && m_previewTile != tile) {
        auto *old = m_previewTile.data();
        m_previewTile.clear();
        if (old != m_dragTile && m_tiles.contains(old) && !m_floating.contains(old))
            settle(old, 120);
    }
    if (!tile || m_dragTile || m_layoutLocked || !tile->isVisible() || m_floating.contains(tile)
        || tile->typeName() != preview.value("type").toString()) return;
    const double x = preview.value("x").toDouble(), y = preview.value("y").toDouble();
    const double w = preview.value("w").toDouble(), h = preview.value("h").toDouble();
    if (qAbs(x) > kColumns || qAbs(y) > 100000 || w <= 0 || w > kColumns + 1 || h <= 0 || h > 10000) return;
    if (!m_previewExpiry.isSingleShot()) {
        m_previewExpiry.setSingleShot(true);
        connect(&m_previewExpiry, &QTimer::timeout, this, [this] { previewRemote({}); });
    }
    if (m_previewTile != tile) tile->raise();
    m_previewTile = tile;
    m_previewExpiry.start(650);
    const QRect target = QRect(qRound(x*columnWidth()), qRound(y*kRowHeight),
                               qRound(w*columnWidth()), qRound(h*kRowHeight))
                             .adjusted(kGap/2, kGap/2, -kGap/2, -kGap/2);
    if (auto *running = m_settling.value(tile).data(); running && running->endValue().toRect() == target) return;
    if (target.isValid()) animateTo(tile, target, 85, QEasingCurve::OutQuad);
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
    if (!m_floating.contains(tile))
        settle(tile);  // 独立窗口里的只改放回时的格子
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
    for (Tile *other : m_tiles) {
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
        if (!m_floating.contains(c.tile))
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
        if (tile == m_dragTile || tile == m_previewTile || m_floating.contains(tile))
            continue;  // 正在拖的那个跟着鼠标走，独立窗口里的不在画布上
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
    if (!m_tiles.contains(tile) || !(ratio > 0.05 && ratio < 20.0))
        return;
    if (QWidget *floating = m_floating.value(tile)) {
        fitFloatingWindow(tile, floating, ratio, true);  // 独立窗口：保持宽度调高度(不进撤销记录)
        return;
    }
    if (m_layoutLocked)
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

// 独立窗口按内容比例算大小。默认保持宽度算高度(打开视频、点锁定比例时)；
// byHeight：保持高度算宽度(拖右下角时主要是上下拖的)。
// 都不超出所在屏幕的可用区域：超出就按比例缩小(不然系统会把窗口截短，比例就不对了)
QSize TileCanvas::floatingSizeFor(Tile *tile, QSize size, double ratio, bool byHeight) const
{
    const QSize content = tile->contentAreaSize();
    const int insetW = qMax(0, tile->width() - content.width());
    const int insetH = qMax(0, tile->height() - content.height());
    double contentW = byHeight ? qMax(40, size.height() - insetH) * ratio : qMax(80, size.width() - insetW);
    double contentH = contentW / ratio;
    if (QScreen *screen = tile->screen()) {
        const QSize available = screen->availableGeometry().size();
        const double scale = std::min({1.0, (available.width() - insetW) / contentW, (available.height() - insetH) / contentH});
        if (scale > 0) {
            contentW *= scale;
            contentH *= scale;
        }
    }
    return {int(std::round(contentW)) + insetW, qMax(60, int(std::round(contentH)) + insetH)};
}

void TileCanvas::fitFloatingWindow(Tile *tile, QWidget *floating, double ratio, bool animated)
{
    const QSize target = floatingSizeFor(tile, floating->size(), ratio);
    if (target == floating->size())
        return;
    if (!animated) {
        floating->resize(target);
        return;
    }
    auto *animation = new QPropertyAnimation(floating, "size", floating);
    animation->setDuration(kFitMs);
    animation->setEasingCurve(QEasingCurve::InOutCubic);
    animation->setStartValue(floating->size());
    animation->setEndValue(target);
    animation->start(QAbstractAnimation::DeleteWhenStopped);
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

    // 独立窗口里的控件在原处的占位：虚线框 + 名称
    for (auto it = m_floating.cbegin(); it != m_floating.cend(); ++it) {
        const QRectF box = QRectF(cellsToPixels(it.key()->gridRect())).adjusted(1, 1, -1, -1);
        painter.setPen(QPen(hintColor(), 1.2, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 10, 10);
        painter.drawText(box.adjusted(8, 8, -8, -8), Qt::AlignCenter | Qt::TextWordWrap,
                         tr("「%1」已在独立窗口中\n双击放回工作台").arg(it.key()->title()));
    }

    if (m_floatingMove && m_floatingPreview) {
        // 独立窗口拖到页面上：松手会落到哪
        const QColor color = previewOkColor();
        QColor fill = color;
        fill.setAlpha(40);
        painter.setPen(QPen(color, 1.5, Qt::DashLine));
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF(cellsToPixels(m_preview)).adjusted(1, 1, -1, -1), 8, 8);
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
    if (!m_dragTile || m_ghost)
        return false;  // 拖到主窗口外面时不画落点框(松手是开独立窗口)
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
    const QEvent::Type type = event->type();
    if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove && type != QEvent::MouseButtonRelease)
        return QWidget::eventFilter(watched, event);
    auto *mouse = static_cast<QMouseEvent *>(event);
    const QPoint global = mouse->globalPosition().toPoint();
    if (floatingMouse(watched, mouse, global))
        return true;
    if (m_layoutLocked)
        return QWidget::eventFilter(watched, event);

    if (type == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
        for (Tile *tile : m_tiles) {
            if (m_floating.contains(tile))
                continue;  // 独立窗口里的控件用窗口自己的标题栏挪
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
    if (m_layoutLocked || m_floating.contains(tile))
        return;
    if (m_previewTile == tile) {
        m_previewTile.clear();
        m_previewExpiry.stop();
    }
    m_dragMode = mode;
    m_grabOffset = tile->mapFromGlobal(globalPos);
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
    if (locked && m_dragMode != DragMode::None) {
        hideGhost();
        m_dragTile->show();
        endDrag();
    }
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

    if (m_dragMode == DragMode::Move && outsideWindow(globalPos)) {
        // 拖到主窗口外面：控件先藏起来，换成跟着鼠标的半透明截图；不画落点框
        showGhost(globalPos);
        m_guides.clear();
        m_preview = start;
        update(oldOverlay);
        return;
    }
    if (m_ghost && m_ghost->isVisible()) {
        hideGhost();
        m_dragTile->show();
    }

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
    if (m_dragMode == DragMode::Move && m_ghost && m_ghost->isVisible()) {
        // 在主窗口外面松手：控件放进独立窗口，窗口左上角在截图的位置
        const QRect target(m_ghost->geometry().topLeft(), tile->size());
        hideGhost();
        m_dragMode = DragMode::None;
        m_dragTile = nullptr;
        m_guides.clear();
        unsetCursor();
        layoutTiles();
        update();
        // 还在这个控件的松手事件里：换窗口放到事件处理完之后
        QTimer::singleShot(0, this, [this, guarded = QPointer<Tile>(tile), target] {
            if (guarded && m_tiles.contains(guarded)) {
                guarded->show();
                floatTile(guarded, target);
            }
        });
        return;
    }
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
    animateTo(tile, cellsToPixels(tile->gridRect()), durationMs, easing);
}

void TileCanvas::animateTo(Tile *tile, const QRect &target, int durationMs, QEasingCurve::Type easing)
{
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

// 独立窗口里的控件：按住名称(或四周的边)挪窗口，按住右下角把手改窗口大小；
// 挪到这一页上面松手就放回工作台，落在松手的位置(被占了就找最近的空位)
bool TileCanvas::floatingMouse(QObject *watched, QMouseEvent *mouse, const QPoint &global)
{
    const QEvent::Type type = mouse->type();
    if (type == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
        for (auto it = m_floating.cbegin(); it != m_floating.cend(); ++it) {
            Tile *tile = it.key();
            if (watched == tile->resizeGrip()) {
                // 自己算新大小(不用系统缩放)：内容锁定了长宽比(视频)时高度跟着宽度走
                m_floatingResize = tile;
                m_grabOffset = global;
                m_floatingResizeStart = it.value()->size();
                return true;
            }
            if (watched == tile && tile->isInHeader(mouse->position().toPoint())) {
                startFloatingMove(tile, global);
                return true;
            }
        }
        return false;
    }
    if (m_floatingResize) {
        QWidget *floating = m_floating.value(m_floatingResize);
        if (type == QEvent::MouseButtonRelease || !floating) {
            m_floatingResize = nullptr;
            return true;
        }
        if (type == QEvent::MouseMove) {
            const QSize minimum(qMax(160, m_floatingResize->minimumSizeHint().width()), 100);
            QSize size = (m_floatingResizeStart + QSize(global.x() - m_grabOffset.x(), global.y() - m_grabOffset.y()))
                             .expandedTo(minimum);
            if (const double ratio = m_floatingResize->aspectLock(); ratio > 0) {
                // 宽、高哪个拉得多跟哪个(按比例折算)：只往下拖也能放大、只往左拖也能缩小
                const int dx = global.x() - m_grabOffset.x();
                const int dy = global.y() - m_grabOffset.y();
                size = floatingSizeFor(m_floatingResize, size, ratio, std::abs(dy) * ratio > std::abs(dx));
            }
            floating->resize(size);
        }
        return true;
    }
    if (!m_floatingMove)
        return false;
    if (type == QEvent::MouseMove) {
        moveFloating(global);
        return true;
    }
    if (type == QEvent::MouseButtonRelease) {
        finishFloatingMove();
        return true;
    }
    return false;
}

// 挪独立窗口；在这一页上面时算出落点(先跟邻居吸附对齐，再找最近的空位，它自己的占位也能落)
void TileCanvas::moveFloating(const QPoint &global)
{
    QWidget *floating = m_floating.value(m_floatingMove);
    if (!floating)
        return;
    floating->move(global - m_grabOffset);
    const QRect oldPreview = m_floatingPreview ? cellsToPixels(m_preview).adjusted(-2, -2, 2, 2) : QRect();
    const QPoint local = mapFromGlobal(global);
    m_floatingPreview = isVisible() && !m_layoutLocked && window()->frameGeometry().contains(global)
        && visibleRegion().contains(local);
    if (m_floatingPreview) {
        const double column = columnWidth();
        const QSize size = m_floatingMove->gridRect().size();
        const QList<QRect> occupied = occupiedExcept(m_floatingMove);
        const QPoint topLeft = mapFromGlobal(floating->pos());
        const QPointF desired((topLeft.x() - kGap / 2) / column, double(topLeft.y() - kGap / 2) / kRowHeight);
        const QSizeF threshold(kSnapPixels / column, kSnapPixels / kRowHeight);
        const QPoint snapped = GridPlacement::snapMove(desired, size, occupied, kColumns, threshold);
        m_preview = GridPlacement::nearestFree(QRect(snapped, size), occupied, kColumns, QSizeF(column, kRowHeight));
    }
    update(oldPreview | (m_floatingPreview ? cellsToPixels(m_preview).adjusted(-2, -2, 2, 2) : QRect()));
}

// 松手：在这一页上面就放回工作台，落在落点框的位置；不然窗口留在松手的地方
void TileCanvas::finishFloatingMove()
{
    Tile *tile = m_floatingMove;
    const bool dock = m_floatingPreview;
    const QRect cells = m_preview;
    m_floatingMove = nullptr;
    m_floatingPreview = false;
    if (QWidget *floating = m_floating.value(tile))
        floating->unsetCursor();
    update();
    if (!dock)
        return;
    // 还在独立窗口里控件的松手事件里：换窗口放到事件处理完之后
    QTimer::singleShot(0, this, [this, guarded = QPointer<Tile>(tile), cells] {
        if (!guarded || !m_floating.contains(guarded))
            return;
        guarded->setGridRect(cells);
        dockTile(guarded);
    });
}

void TileCanvas::startFloatingMove(Tile *tile, const QPoint &global)
{
    QWidget *floating = m_floating.value(tile);
    if (!floating)
        return;
    m_floatingMove = tile;
    m_grabOffset = global - floating->pos();
    floating->setCursor(Qt::ClosedHandCursor);
    floating->raise();
}

bool TileCanvas::outsideWindow(const QPoint &globalPos) const
{
    return !window()->frameGeometry().contains(globalPos);
}

void TileCanvas::showGhost(const QPoint &globalPos)
{
    if (!m_ghost) {
        m_ghost = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint);
        m_ghost->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_ghost->setAttribute(Qt::WA_ShowWithoutActivating);
        m_ghost->setWindowOpacity(0.8);
    }
    if (!m_ghost->isVisible()) {
        m_ghost->setPixmap(m_dragTile->grab());
        m_ghost->resize(m_dragTile->size());
        m_dragTile->setRelocating(true);
        m_dragTile->hide();
        m_ghost->show();
    }
    m_ghost->move(globalPos - m_grabOffset);
}

void TileCanvas::hideGhost()
{
    if (!m_ghost)
        return;
    delete m_ghost;
    m_ghost = nullptr;
}

void TileCanvas::floatTile(Tile *tile, QRect screenGeometry)
{
    if (!tile || !m_tiles.contains(tile) || m_floating.contains(tile))
        return;
    if (screenGeometry.isEmpty()) {
        // 右键打开：在控件现在的位置稍微错开一点
        screenGeometry = QRect(tile->mapToGlobal(QPoint(24, 24)), tile->size());
    }
    // 存的位置不在任何一块屏幕上(拔了显示器)：放到主窗口所在的屏幕中间
    QScreen *screen = QGuiApplication::screenAt(screenGeometry.center());
    if (!screen) {
        screen = window()->screen();
        screenGeometry.moveCenter(screen->availableGeometry().center());
    }
    if (QPropertyAnimation *animation = m_settling.take(tile))
        animation->stop();

    tile->setRelocating(true);  // 换父窗口会先藏一下
    auto *floating = new FloatingTileWindow(tile, window(), [this, guarded = QPointer<Tile>(tile)](QSize size, bool byHeight) {
        return guarded ? floatingSizeFor(guarded, size, guarded->aspectLock(), byHeight) : size;
    });
    m_floating.insert(tile, floating);
    tile->setFloating(true);
    tile->show();
    floating->resize(tile->aspectLock() > 0 ? floatingSizeFor(tile, screenGeometry.size(), tile->aspectLock())
                                            : screenGeometry.size());
    floating->move(screenGeometry.topLeft());
    floating->show();
    floating->raise();
    floating->activateWindow();
    layoutTiles();
    update();
}

void TileCanvas::dockTile(Tile *tile)
{
    QWidget *floating = m_floating.take(tile);
    if (!floating)
        return;
    if (m_floatingMove == tile) {
        m_floatingMove = nullptr;
        m_floatingPreview = false;
    }
    if (m_floatingResize == tile)
        m_floatingResize = nullptr;
    // 回到原来的格子(占位一直留着；被布局操作挤掉了才另找空位)；那里被别的控件占了就找最近的空位
    QRect cells = tile->gridRect();
    const QList<QRect> occupied = occupiedExcept(tile);
    if (!GridPlacement::isFree(cells, occupied, kColumns)) {
        const QSizeF weight(columnWidth() > 0 ? columnWidth() : 4.0, double(kRowHeight));
        cells = GridPlacement::nearestFree(cells, occupied, kColumns, weight);
    }
    tile->setRelocating(true);
    tile->setParent(this);
    tile->setFloating(false);
    tile->setGridRect(cells);
    tile->setGeometry(cellsToPixels(cells));
    tile->show();
    floating->deleteLater();
    layoutTiles();
    update();
}

void TileCanvas::mouseDoubleClickEvent(QMouseEvent *event)
{
    const QPoint pos = event->position().toPoint();
    const QWidget *child = childAt(pos);
    if (m_layoutLocked || event->button() != Qt::LeftButton || (child && child != m_emptyWidget)) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }
    // 双击占位：放回工作台
    for (auto it = m_floating.cbegin(); it != m_floating.cend(); ++it) {
        if (cellsToPixels(it.key()->gridRect()).contains(pos)) {
            event->accept();
            QTimer::singleShot(0, this, [this, guarded = QPointer<Tile>(it.key())] {
                if (guarded)
                    dockTile(guarded);
            });
            return;
        }
    }
    event->accept();
    emit blankDoubleClicked(pos);
}

void TileCanvas::dockAll()
{
    const QList<Tile *> floating = m_floating.keys();
    for (Tile *tile : floating)
        dockTile(tile);
}

QRect TileCanvas::floatingGeometry(const Tile *tile) const
{
    const QWidget *floating = m_floating.value(const_cast<Tile *>(tile));
    if (!floating)
        return {};
    return floating->geometry();
}
