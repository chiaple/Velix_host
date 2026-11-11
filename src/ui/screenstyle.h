#pragma once

#include <QColor>
#include <QFont>
#include <QStringList>
#include <QWidget>

#include "ui/theme.h"

// 「大屏模式」的页面(右键页面空白处「大屏模式」)：纯黑底、细线框、等宽字体，像监控大屏。
// 页面(TileCanvas)上带属性 screen = true，样式表按它换控件的外框和名字标签(theme.qss 的「大屏模式」一节)；
// 自己画的控件(柱状图、热力图、事件流、波形)用 ScreenStyle::palette(this) 取色：在大屏页面上用 screen* 那组颜色，
// 在普通页面上用平常的绘图配色，同一个控件放哪都好看
namespace ScreenStyle {

// 这个控件是不是摆在大屏页面上(往上找带 screen 属性的父控件)
inline bool isScreen(const QWidget *widget)
{
    for (const QWidget *w = widget; w; w = w->parentWidget()) {
        const QVariant screen = w->property("screen");
        if (screen.isValid())
            return screen.toBool();
    }
    return false;
}

struct Palette
{
    QColor background;  // 底色
    QColor text;        // 数字、名字
    QColor dim;         // 刻度、序号、空格子
    QColor line;        // 细线、分隔
    QColor accent;      // 强调(热力图的中段、柱子的顶格)
};

inline Palette palette(const QWidget *widget)
{
    if (isScreen(widget)) {
        return {Theme::color(QStringLiteral("screenBg")), Theme::color(QStringLiteral("screenText")),
                Theme::color(QStringLiteral("screenDim")), Theme::color(QStringLiteral("screenLine")),
                Theme::color(QStringLiteral("screenAccent"))};
    }
    return {Theme::color(QStringLiteral("plotBg")), Theme::color(QStringLiteral("text")),
            Theme::color(QStringLiteral("mutedText")), Theme::color(QStringLiteral("plotGrid")),
            Theme::color(QStringLiteral("accent"))};
}

// 等宽字体：数字对得齐、跳动时不晃。没有的系统往后找，中文自动用系统中文字体
inline QFont font(int pixelSize, bool bold = false)
{
    QFont f;
    f.setFamilies({QStringLiteral("JetBrains Mono"), QStringLiteral("SF Mono"), QStringLiteral("Menlo"),
                   QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("DejaVu Sans Mono")});
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(pixelSize);
    f.setBold(bold);
    return f;
}

}  // namespace ScreenStyle
