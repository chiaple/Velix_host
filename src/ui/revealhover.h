#pragma once

#include <QColor>
#include <QPointF>
#include <QRectF>

class QPainter;
class QWidget;

namespace RevealHover {

// 为列表行控件开启「鼠标附近局部亮边」(Fluent Reveal Border)：
// 鼠标位于控件上或靠近其边缘时，仅照亮鼠标周围 radius 范围内的 1px 圆角边框，
// 远离鼠标的部分平滑渐隐，中间保持通透不铺底色。
void attach(QWidget *widget, qreal radius = 110.0, qreal cornerRadius = 6.0);

// 跟 attach 一样的亮边，但画在盖在最上层的透明覆盖层上：用于工作台控件这类内容会画满整块的控件
// (示波器、图片……)，直接画在控件上会被里面的子控件盖住。覆盖层不接鼠标事件，跟着控件改变大小，
// 控件里新加了子控件时自动回到最上层；鼠标移动时只刷新边框那一圈，不让里面的内容整块重画
void attachOverlay(QWidget *widget, qreal radius = 160.0, qreal cornerRadius = 7.0);

// 去掉 attachOverlay 加的覆盖层(连亮边一起)。内容是原生视图的控件(网页控件的 WKWebView)要去掉：
// 原生视图一出现，Qt 把同级的覆盖层也变成原生视图，原生视图上「不接鼠标」不起作用，点击会被覆盖层接走
void detachOverlay(QWidget *widget);

// 供自定义绘制（如 QTableView 行代理）直接绘制同样的径向渐变局部亮边。
// color：亮边的颜色，不给就用默认(文字色混一点强调色)
void paintBorder(QPainter *painter, const QRectF &rect, const QPointF &cursorLocal,
                 qreal radius = 110.0, qreal cornerRadius = 6.0, const QColor &color = QColor());

} // namespace RevealHover
