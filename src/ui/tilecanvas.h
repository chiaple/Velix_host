#pragma once

#include <QEasingCurve>

#include <QHash>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QWidget>
#include <memory>

#include "data/gridplacement.h"

class QPropertyAnimation;
class Tile;
class QUndoStack;

// 一个页面的画布：控件的位置和大小存成很细的格子(240 列，一行 5 像素)，看起来就是像素级的，放在哪停在哪；
// 格子横向按画布宽度等分，所以窗口变宽变窄时控件跟着按比例伸缩。
//   - 按住控件标题栏拖动：移动。控件跟着鼠标走，松手就停在那里；想放的地方被占了，显示一个蓝框，
//     松手后控件滑到蓝框(最近的空位)，控件之间不会重叠
//   - 按住控件右下角把手拖动：改大小，碰到邻居就停住
//   - 移动和缩放时，边靠近邻居的边会吸过去对齐(左对左、紧挨着……)，对齐的边画一条参考线
// 画布本身不知道有哪些控件类型，添加控件由工作台(Workspace)负责
class TileCanvas : public QWidget
{
    Q_OBJECT

public:
    // 240 列、一行 5 像素。控件之间的间距不占格子：每个控件四周各缩进 kGap / 2，
    // 两个控件格子紧挨着时，中间正好空出 kGap。
    // 旧布局(版本 2：24 列、一行 15 像素 + 间距 10)换算成现在的格子见 Workspace::restoreLayout
    static constexpr int kColumns = 240;
    static constexpr int kRowHeight = 5;  // 一行的高度，像素
    static constexpr int kGap = 10;       // 控件之间的间距，像素

    explicit TileCanvas(QWidget *parent = nullptr, QUndoStack *history = nullptr);

    // 放一个控件进来。cells 能放就放在那里，放不下(或者没给)就找第一个空位
    void addTile(Tile *tile, QRect cells = {}, bool record = false);
    bool moveTile(Tile *tile, QRect cells, bool record = true);
    bool arrangeTiles(const QList<QPair<Tile *, QRect>> &placements, bool record = true);
    void removeTile(Tile *tile);
    void closeTile(Tile *tile);
    QUndoStack *undoStack() const { return m_undoStack; }
    const QList<Tile *> &tiles() const { return m_tiles; }
    void setLayoutLocked(bool locked);

    // 像素位置对应哪一格
    QPoint cellAt(const QPoint &pos) const;

    // 大屏模式：纯黑底、控件细线框(样式见 theme.qss「大屏模式」，自己画的控件见 ScreenStyle)。存进布局的 "screen"
    void setScreen(bool screen);
    bool isScreen() const { return property("screen").toBool(); }

    // 页面空着时显示在正中间的东西(说明文字 + 快捷按钮)，由工作台做好交进来；放了控件就藏起来
    void setEmptyWidget(QWidget *widget);

signals:
    void historyActivated(); // 撤销/重做时，工作台先切回这个画布。

protected:
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class DragMode { None, Move, Resize };

    double columnWidth() const;
    QRect cellsToPixels(const QRect &cells) const;
    QList<QRect> occupiedExcept(const Tile *tile) const;
    QRect guideToPixels(const GridPlacement::Guide &guide) const;
    QRect dragOverlayRect() const;  // 拖动时画布上要重画的那块(落点框 + 参考线)
    bool previewShown() const;      // 落点离控件现在的位置远(想放的地方被占了)才画落点框
    // 控件从现在的位置滑到它格子的位置。正在滑的先停下，从当前位置接着滑(不会两段动画抢着改大小)
    void settle(Tile *tile, int durationMs = 200, QEasingCurve::Type easing = QEasingCurve::OutCubic);
    void layoutTiles();
    void growToMinimum(Tile *tile);
    void fitAspectRatio(Tile *tile, double ratio);
    void placeEmptyWidget();

    void beginDrag(Tile *tile, DragMode mode, const QPoint &globalPos);
    void updateDrag(const QPoint &globalPos);
    void endDrag();
    void restoreGeometry(Tile *tile, const QRect &cells);
    std::shared_ptr<Tile> retainTile(Tile *tile);

    QList<Tile *> m_tiles;
    QUndoStack *m_undoStack;
    QHash<Tile *, std::weak_ptr<Tile>> m_historyTiles;
    bool m_layoutLocked = false;
    QWidget *m_emptyWidget = nullptr;

    // 拖动中的状态
    DragMode m_dragMode = DragMode::None;
    Tile *m_dragTile = nullptr;
    QPoint m_dragStartMouse;     // 按下时鼠标的全局位置
    QRect m_dragStartGeometry;   // 按下时控件的像素位置
    QRect m_preview;             // 松手后会落到哪些格子(总是空着的)
    int m_dragBottom = 0;        // 拖动中的控件和落点框最低到哪(像素)，画布至少要这么高
    QList<GridPlacement::Guide> m_guides;  // 落点跟邻居对齐的边

    // 正在滑向格子位置的控件和它的动画。QPointer：动画放完自己删掉，指针自动变空
    QHash<Tile *, QPointer<QPropertyAnimation>> m_settling;
};
