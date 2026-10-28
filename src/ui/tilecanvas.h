#pragma once

#include <QHash>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QWidget>

#include "data/gridplacement.h"

class QPropertyAnimation;
class Tile;

// 一个页面的画布：kColumns 列、往下延伸的网格，控件按格子摆放。
//   - 按住控件标题栏拖动：移动。控件跟着鼠标走，蓝框是松手后落在哪：总是一块空位(想放的地方被占了就落到最近的空位)，
//     控件之间不会重叠；松手后控件滑到蓝框的位置
//   - 按住控件右下角把手拖动：改大小，碰到邻居就停住
//   - 移动和缩放时，边靠近邻居的边会吸过去对齐(左对左、紧挨着……)，对齐的边画一条参考线
// 画布本身不知道有哪些控件类型，添加控件由工作台(Workspace)负责
class TileCanvas : public QWidget
{
    Q_OBJECT

public:
    // 24 列、一格 15 像素高(间距 10)：跟以前 12 列、40 像素高相比，每格正好是原来的一半，
    // 控件能停的位置细一倍。旧布局里的格子数乘 2 就是原来的大小(见 Workspace::restoreLayout)
    static constexpr int kColumns = 24;
    static constexpr int kRowHeight = 15;  // 一格的高度，像素
    static constexpr int kGap = 10;        // 格子之间的间距，像素

    explicit TileCanvas(QWidget *parent = nullptr);

    // 放一个控件进来。cells 能放就放在那里，放不下(或者没给)就找第一个空位
    void addTile(Tile *tile, QRect cells = {});
    void removeTile(Tile *tile);
    const QList<Tile *> &tiles() const { return m_tiles; }

    // 像素位置对应哪一格
    QPoint cellAt(const QPoint &pos) const;

    // 页面空着时显示在正中间的东西(说明文字 + 快捷按钮)，由工作台做好交进来；放了控件就藏起来
    void setEmptyWidget(QWidget *widget);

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
    void settle(Tile *tile);        // 控件从现在的位置滑到它格子的位置
    void layoutTiles();
    void growToMinimum(Tile *tile);
    void placeEmptyWidget();

    void beginDrag(Tile *tile, DragMode mode, const QPoint &globalPos);
    void updateDrag(const QPoint &globalPos);
    void endDrag();

    QList<Tile *> m_tiles;
    QWidget *m_emptyWidget = nullptr;

    // 拖动中的状态
    DragMode m_dragMode = DragMode::None;
    Tile *m_dragTile = nullptr;
    QPoint m_dragStartMouse;     // 按下时鼠标的全局位置
    QRect m_dragStartGeometry;   // 按下时控件的像素位置
    QRect m_preview;             // 松手后会落到哪些格子(总是空着的)
    QList<GridPlacement::Guide> m_guides;  // 落点跟邻居对齐的边

    // 正在滑向格子位置的控件和它的动画。QPointer：动画放完自己删掉，指针自动变空
    QHash<Tile *, QPointer<QPropertyAnimation>> m_settling;
};
