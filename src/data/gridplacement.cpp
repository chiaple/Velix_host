#include "data/gridplacement.h"

#include <cmath>
#include <limits>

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

namespace {

// 一维吸附：value 离 candidates 里最近的一个不到 threshold 就取它，否则四舍五入到整格
int snap1D(double value, const QList<int> &candidates, double threshold)
{
    int best = int(std::lround(value));
    double bestDistance = threshold;
    for (int candidate : candidates) {
        const double distance = std::abs(value - candidate);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = candidate;
        }
    }
    return best;
}

} // namespace

QPoint snapMove(QPointF desired, QSize size, const QList<QRect> &occupied, int columns, QSizeF threshold)
{
    // 左边能吸到的位置：邻居的左边(左对左)、邻居右边外面(紧挨在右边)；
    // 右边吸过去时换算成左边的位置(减掉自己的宽度)：右对右、紧挨在左边。画布左右边界也算
    QList<int> xs = {0, columns - size.width()};
    QList<int> ys = {0};
    for (const QRect &other : occupied) {
        const int right = other.right() + 1;   // QRect::right() 是最后一列，+1 才是右边那条格线
        const int bottom = other.bottom() + 1;
        xs << other.left() << right << other.left() - size.width() << right - size.width();
        ys << other.top() << bottom << other.top() - size.height() << bottom - size.height();
    }
    const int x = qBound(0, snap1D(desired.x(), xs, threshold.width()), qMax(0, columns - size.width()));
    const int y = qMax(0, snap1D(desired.y(), ys, threshold.height()));
    return {x, y};
}

QRect nearestFree(const QRect &cells, const QList<QRect> &occupied, int columns, QSizeF weight)
{
    if (isFree(cells, occupied, columns))
        return cells;

    // 挨个试所有位置，取离得最近的。网格很小(24 列、几十行)，全试一遍也很快。
    // 最下面那行再往下一定是空的，所以试到 bottomRow 就一定找得到
    const int width = qMin(cells.width(), columns);
    const int lastRow = qMax(bottomRow(occupied), cells.top());
    QRect best(QPoint(0, bottomRow(occupied)), QSize(width, cells.height()));
    double bestDistance = std::numeric_limits<double>::max();
    for (int row = 0; row <= lastRow; ++row) {
        for (int column = 0; column + width <= columns; ++column) {
            const QRect candidate(QPoint(column, row), QSize(width, cells.height()));
            const double dx = (column - cells.left()) * weight.width();
            const double dy = (row - cells.top()) * weight.height();
            const double distance = dx * dx + dy * dy;
            if (distance < bestDistance && isFree(candidate, occupied, columns)) {
                bestDistance = distance;
                best = candidate;
            }
        }
    }
    return best;
}

QSize snapResize(QPoint topLeft, QSizeF desired, QSize minimum, const QList<QRect> &occupied, int columns,
                 QSizeF threshold)
{
    // 吸附的是右边、下边那条格线(左上角不动)：邻居的左边(紧挨着)、右边(右对右)，下边同理
    QList<int> rights = {columns};
    QList<int> bottoms;
    for (const QRect &other : occupied) {
        rights << other.left() << other.right() + 1;
        bottoms << other.top() << other.bottom() + 1;
    }
    const int right = snap1D(topLeft.x() + desired.width(), rights, threshold.width());
    const int bottom = snap1D(topLeft.y() + desired.height(), bottoms, threshold.height());
    return QSize(qBound(minimum.width(), right - topLeft.x(), qMax(minimum.width(), columns - topLeft.x())),
                 qMax(minimum.height(), bottom - topLeft.y()));
}

QSize largestFree(QPoint topLeft, QSize size, QSize minimum, const QList<QRect> &occupied, int columns, QSizeF weight)
{
    if (isFree(QRect(topLeft, size), occupied, columns))
        return size;

    QSize best = minimum;
    double bestDistance = std::numeric_limits<double>::max();
    for (int width = size.width(); width >= minimum.width(); --width) {
        for (int height = size.height(); height >= minimum.height(); --height) {
            const double dx = (size.width() - width) * weight.width();
            const double dy = (size.height() - height) * weight.height();
            const double distance = dx * dx + dy * dy;
            if (distance < bestDistance && isFree(QRect(topLeft, QSize(width, height)), occupied, columns)) {
                bestDistance = distance;
                best = QSize(width, height);
                break;  // 这个宽度下最高的已经找到，再矮只会更远
            }
        }
    }
    return best;
}

QList<Guide> alignmentGuides(const QRect &cells, const QList<QRect> &occupied)
{
    QList<Guide> guides;
    // 一条边对齐时，线从两个控件里靠上(靠左)的那个画到靠下(靠右)的那个，把两个都连起来
    auto vertical = [&](int position, const QRect &other) {
        guides.append({Qt::Vertical, position, qMin(cells.top(), other.top()),
                       qMax(cells.bottom(), other.bottom()) + 1});
    };
    auto horizontal = [&](int position, const QRect &other) {
        guides.append({Qt::Horizontal, position, qMin(cells.left(), other.left()),
                       qMax(cells.right(), other.right()) + 1});
    };
    for (const QRect &other : occupied) {
        if (other.left() == cells.left())
            vertical(cells.left(), other);
        if (other.right() == cells.right())
            vertical(cells.right() + 1, other);
        if (other.top() == cells.top())
            horizontal(cells.top(), other);
        if (other.bottom() == cells.bottom())
            horizontal(cells.bottom() + 1, other);
    }
    return guides;
}

} // namespace GridPlacement
