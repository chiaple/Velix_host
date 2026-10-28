#include "data/gridplacement.h"

#include <algorithm>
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

    // 最上、最左的空位，左边一定贴着画布左边或者某个控件的右边，上边一定贴着第 0 行或者某个控件的下边
    // (不然还能再往上、往左挪)。所以只试这些位置就够了，不用一格一格试(格子很细，一格一格试太慢)
    QList<int> xs = {0};
    QList<int> ys = {0, bottomRow(occupied)};
    for (const QRect &other : occupied) {
        xs << other.right() + 1;
        ys << other.bottom() + 1;
    }
    std::sort(xs.begin(), xs.end());
    std::sort(ys.begin(), ys.end());
    for (int row : std::as_const(ys)) {
        for (int column : std::as_const(xs)) {
            if (column + width <= columns && isFree(QRect(QPoint(column, row), QSize(width, size.height())), occupied, columns))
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

    // 最近的空位，横坐标要么就是想放的位置，要么贴着某个控件的边(或者画布边)；纵坐标同理。
    // 不然还能再往想放的位置挪近一点。所以只试这些组合，控件不多，很快
    const int width = qMin(cells.width(), columns);
    const int height = cells.height();
    QList<int> xs = {qBound(0, cells.left(), columns - width), 0, columns - width};
    QList<int> ys = {qMax(0, cells.top()), 0, bottomRow(occupied)};
    for (const QRect &other : occupied) {
        xs << other.left() - width << other.right() + 1;
        ys << other.top() - height << other.bottom() + 1;
    }

    QRect best(QPoint(xs.first(), bottomRow(occupied)), QSize(width, height));  // 最下面一定空着
    double bestDistance = std::numeric_limits<double>::max();
    for (int row : std::as_const(ys)) {
        for (int column : std::as_const(xs)) {
            const QRect candidate(QPoint(column, row), QSize(width, height));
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

    // 能放下的最大尺寸，右边一定顶着某个控件的左边(或者就是想要的宽度)，下边同理。只试这些
    QList<int> widths = {size.width(), minimum.width()};
    QList<int> heights = {size.height(), minimum.height()};
    for (const QRect &other : occupied) {
        widths << other.left() - topLeft.x();
        heights << other.top() - topLeft.y();
    }

    QSize best = minimum;
    double bestDistance = std::numeric_limits<double>::max();
    for (int width : std::as_const(widths)) {
        for (int height : std::as_const(heights)) {
            if (width < minimum.width() || width > size.width() || height < minimum.height() || height > size.height())
                continue;
            const double dx = (size.width() - width) * weight.width();
            const double dy = (size.height() - height) * weight.height();
            const double distance = dx * dx + dy * dy;
            if (distance < bestDistance && isFree(QRect(topLeft, QSize(width, height)), occupied, columns)) {
                bestDistance = distance;
                best = QSize(width, height);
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
