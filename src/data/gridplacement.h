#pragma once

#include <QList>
#include <QtGlobal>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QSizeF>
#include <QPointF>

// 网格摆放的计算：工作台页面是一张 columns 列、往下无限延伸的网格，
// 每个控件占一块矩形格子(QRect 的单位是"格"，不是像素)。
// 这里只做纯计算，不碰界面，方便写单元测试
namespace GridPlacement {

// cells 这块格子能不能放：不超出左右边界、不在第 0 行上面、不跟 occupied 里任何一块重叠
bool isFree(const QRect &cells, const QList<QRect> &occupied, int columns);

// 从上到下、从左到右找第一个能放下 size 的位置，返回左上角格子
QPoint findFreeSpot(QSize size, const QList<QRect> &occupied, int columns);

// 所有控件里最靠下的那一行的下一行(空网格返回 0)，用来算画布要多高
int bottomRow(const QList<QRect> &occupied);

// ---- 拖动控件时用(工作台的移动、缩放) ----
// 鼠标拖着的控件位置不是整格的，所以下面的 desired 用小数(单位是格，3.4 = 第 3 列再往右 0.4 格)。
// threshold 是吸附距离(格)：边离某个邻居的边比这还近，就吸过去对齐；横竖两个方向格子大小不一样，分开给

// 移动：控件左上角想放在 desired。先让四条边吸到邻居的边上(左对左、右对右、紧挨着)，再取整
QPoint snapMove(QPointF desired, QSize size, const QList<QRect> &occupied, int columns, QSizeF threshold);

// 离 cells 最近的空位(同样大小)。cells 本身空着就是它；weight 是一格横竖各多少像素，按实际距离比远近
QRect nearestFree(const QRect &cells, const QList<QRect> &occupied, int columns, QSizeF weight);

// 缩放：左上角不动，想拉到 desired 大小。右边、下边吸到邻居的边上，不小于 minimum
QSize snapResize(QPoint topLeft, QSizeF desired, QSize minimum, const QList<QRect> &occupied, int columns,
                 QSizeF threshold);

// 缩放时撞到邻居就停：左上角在 topLeft、不超过 size 的空着的最大尺寸(按 weight 算离 size 最近)。
// 不小于 minimum；连 minimum 都放不下就返回 minimum(调用的人自己判断能不能放)
QSize largestFree(QPoint topLeft, QSize size, QSize minimum, const QList<QRect> &occupied, int columns, QSizeF weight);

// 对齐参考线：cells 的哪条边跟别的控件的同一条边对齐了(左对左、右对右、上对上、下对下)。
// 拖动时画出来，让用户看到"对齐了"
struct Guide
{
    Qt::Orientation orientation;  // Vertical：竖线(左右边对齐)；Horizontal：横线(上下边对齐)
    int position;                 // 第几条格线：竖线是列的边(0 = 最左边，第 c 列左边 = c)，横线是行的边
    int from;                     // 线从哪一格画到哪一格(另一个方向，含 from 不含 to)
    int to;
};
QList<Guide> alignmentGuides(const QRect &cells, const QList<QRect> &occupied);

} // namespace GridPlacement
