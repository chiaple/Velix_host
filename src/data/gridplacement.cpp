#include "data/gridplacement.h"

namespace GridPlacement {

bool isFree(const QRect &cells, const QList<QRect> &occupied, int columns)
{
    if (cells.left() < 0 || cells.top() < 0 || cells.right() >= columns || cells.isEmpty())
        return false;

    for (const QRect &other : occupied) {
        if (cells.intersects(other))
            return false;
    }
    return true;
}

QPoint findFreeSpot(QSize size, const QList<QRect> &occupied, int columns)
{
    const int width = qMin(size.width(), columns);

    // 最坏情况放在所有控件的最下面，所以只需要找到 bottomRow 这一行
    for (int row = 0; row <= bottomRow(occupied); ++row) {
        for (int column = 0; column + width <= columns; ++column) {
            if (isFree(QRect(QPoint(column, row), QSize(width, size.height())), occupied, columns))
                return {column, row};
        }
    }
    return {0, bottomRow(occupied)};
}

int bottomRow(const QList<QRect> &occupied)
{
    int bottom = 0;
    for (const QRect &cells : occupied)
        bottom = qMax(bottom, cells.bottom() + 1);  // QRect::bottom() 是最后一行，所以 +1
    return bottom;
}

} // namespace GridPlacement
