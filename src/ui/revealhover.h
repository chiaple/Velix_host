#pragma once

#include <QPointF>
#include <QRectF>

class QPainter;
class QWidget;

namespace RevealHover {

// 为列表行控件开启「鼠标附近局部亮边」(Fluent Reveal Border)：
// 鼠标位于控件上或靠近其边缘时，仅照亮鼠标周围 radius 范围内的 1px 圆角边框，
// 远离鼠标的部分平滑渐隐，中间保持通透不铺底色。
void attach(QWidget *widget, qreal radius = 110.0, qreal cornerRadius = 6.0);

// 供自定义绘制（如 QTableView 行代理）直接绘制同样的径向渐变局部亮边。
void paintBorder(QPainter *painter, const QRectF &rect, const QPointF &cursorLocal,
                 qreal radius = 110.0, qreal cornerRadius = 6.0);

} // namespace RevealHover
