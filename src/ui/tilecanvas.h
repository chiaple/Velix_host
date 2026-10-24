#pragma once

#include <QList>
#include <QRect>
#include <QWidget>

class Tile;

// 一个页面的画布：kColumns 列、往下延伸的网格，控件按格子摆放。
//   - 按住控件标题栏拖动：移动
//   - 按住控件右下角把手拖动：改大小
//   - 拖动时显示松手后会落在哪些格子(蓝色)，落点被占了显示红色，松手弹回原位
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
    QRect m_preview;             // 松手后会落到哪些格子
    bool m_previewFree = false;  // 那些格子是不是空的
};
