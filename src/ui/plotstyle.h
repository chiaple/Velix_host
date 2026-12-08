#pragma once

#include <QColor>
#include <QFontMetricsF>
#include <QPainter>
#include <QRectF>

#include "ui/screenstyle.h"
#include "ui/theme.h"

#include <algorithm>
#include <cmath>

// 波形图和频谱图共用的绘图参数：配色、四周留白、鼠标手感、刻度间隔、刻度数字怎么画。
// 两个图上下摆在一起，左右留白一样，绘图区才对得齐。
//
// inline 变量(C++17)：写在头文件里、被好几个 .cpp 包含，整个程序里也只有一份，
// 不会报"重复定义"。跟 C 里头文件写 extern 声明、某个 .c 里再定义一次是一个目的，但省了一步
namespace PlotStyle {

// 颜色从当前外观(Theme)里取，切换白天 / 夜间或者在「外观」里改了颜色，下次重画就是新颜色。
// 写成函数而不是常量：常量在程序启动时就定死了，函数每次画的时候现取
inline QColor background() { return Theme::color(QStringLiteral("plotBg")); }
// 摆在大屏模式的页面上时用大屏的底色(纯黑)，跟控件外框连成一片
inline QColor background(const QWidget *widget) { return ScreenStyle::palette(widget).background; }
inline QColor grid() { return Theme::color(QStringLiteral("plotGrid")); }
inline QColor axisText() { return Theme::color(QStringLiteral("mutedText")); }
inline QColor pausedText() { return Theme::color(QStringLiteral("warning")); }
inline QColor manualText() { return Theme::color(QStringLiteral("accent")); }
inline QColor overlayBackground() { return Theme::color(QStringLiteral("overlayBg")); }  // 浮在曲线上的文字底色，半透明，曲线从下面透出来
inline QColor legendText() { return Theme::color(QStringLiteral("text")); }
inline QColor measureCursor() { return Theme::color(QStringLiteral("measureCursor")); }  // 波形图的测量游标 A / B
inline QColor crosshair() { return Theme::color(QStringLiteral("crosshair")); }          // 鼠标悬停时的十字虚线

// 绘图区四周留给坐标轴文字的空间。
// 纵轴刻度数字画在绘图区里面的左边(见 drawYLabel)，左、右、上都不留白，曲线能用满整个宽度；
// 只有下面留一条放横轴刻度数字。
// 右边留 1 像素：宽 w 的控件，像素是第 0 ~ w-1 列，绘图区右边要是正好到 w，最新的那个点(画在最右边)
// 就落在画面外，刚来的突变数据看不见
inline constexpr int kMarginLeft = 0;
inline constexpr int kMarginRight = 1;
inline constexpr int kMarginTop = 0;
inline constexpr int kMarginBottom = 24;

inline constexpr double kZoomPerNotch = 1.25;  // 滚轮滚一格缩放多少倍
inline constexpr double kNotch = 120.0;        // 鼠标滚轮"一格"的读数(Qt 规定)
inline constexpr int kDragThreshold = 4;       // 拖动超过几个像素才算开始拖，防止点一下也被当成拖

// 一个"好看"的刻度间隔：1、2、5 乘以 10 的整数次方，比如 0.2、50、1000
inline double niceStep(double range, int targetTicks)
{
    const double raw = range / targetTicks;
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    const double normalized = raw / magnitude;
    double nice = 10.0;
    if (normalized < 1.5)
        nice = 1.0;
    else if (normalized < 3.0)
        nice = 2.0;
    else if (normalized < 7.0)
        nice = 5.0;
    return nice * magnitude;
}

// 纵轴刻度数字：画在绘图区里面的左边，挨着那条横网格线，底下垫一块半透明圆角底色，压在曲线上也看得清。
// 最上、最下的刻度在绘图区边上，往里挪一点不出界。跟 avoid 撞上(名字、图例那些)就不画，返回空的；
// 画了返回底色占的地方
inline QRectF drawYLabel(QPainter &painter, const QFontMetricsF &metrics, const QRectF &plot, double y,
                         const QString &text, const QRectF &avoid)
{
    const double height = metrics.height() + 2;
    QRectF box(plot.left() + 4, y - height / 2, metrics.horizontalAdvance(text) + 10, height);
    if (box.top() < plot.top() + 2)
        box.moveTop(plot.top() + 2);
    if (box.bottom() > plot.bottom() - 2)
        box.moveBottom(plot.bottom() - 2);
    if (box.intersects(avoid))
        return {};
    painter.setPen(Qt::NoPen);
    painter.setBrush(overlayBackground());
    painter.drawRoundedRect(box, 3, 3);
    painter.setPen(axisText());
    painter.drawText(box, Qt::AlignCenter, text);
    return box;
}

inline QRectF drawYLabel(QPainter &painter, const QRectF &plot, double y, const QString &text, const QRectF &avoid)
{
    return drawYLabel(painter, QFontMetricsF(painter.font()), plot, y, text, avoid);
}

// 横轴刻度数字：在 x 正下方居中；靠两头的往里挪，整个数字留在 [left, right] 里面(左右不留白了，不挪会被切掉一半)
inline void drawXLabel(QPainter &painter, const QFontMetricsF &metrics, double x, double top, const QString &text,
                       double left, double right)
{
    const double width = metrics.horizontalAdvance(text);
    const double start = std::clamp(x - width / 2, left, std::max(left, right - width));
    painter.setPen(axisText());
    painter.drawText(QRectF(start, top, width + 1, metrics.height()), Qt::AlignLeft | Qt::AlignTop, text);
}

inline void drawXLabel(QPainter &painter, double x, double top, const QString &text, double left, double right)
{
    drawXLabel(painter, QFontMetricsF(painter.font()), x, top, text, left, right);
}

} // namespace PlotStyle
