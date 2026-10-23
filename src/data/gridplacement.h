#pragma once

#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>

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

} // namespace GridPlacement
