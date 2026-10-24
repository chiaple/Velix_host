#include "ui/theme.h"

#include <QApplication>
#include <QFile>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QWidget>

namespace Theme {

void apply(QApplication &app)
{
    // Fusion 是 Qt 自带的跨平台风格，每个系统上画出来都一样，样式表在它上面效果最稳定。
    // macOS 原生风格会忽略一部分样式表规则，混着用反而难看
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    // 调色板：样式表没覆盖到的地方(右键菜单、选中文字、禁用状态)用这里的颜色
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(0x17, 0x18, 0x1b));
    palette.setColor(QPalette::WindowText, QColor(0xe6, 0xe8, 0xeb));
    palette.setColor(QPalette::Base, QColor(0x11, 0x12, 0x14));
    palette.setColor(QPalette::AlternateBase, QColor(0x1f, 0x21, 0x25));
    palette.setColor(QPalette::Text, QColor(0xe6, 0xe8, 0xeb));
    palette.setColor(QPalette::Button, QColor(0x26, 0x29, 0x2e));
    palette.setColor(QPalette::ButtonText, QColor(0xe6, 0xe8, 0xeb));
    palette.setColor(QPalette::Highlight, QColor(0x3b, 0x82, 0xf6));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::ToolTipBase, QColor(0x26, 0x29, 0x2e));
    palette.setColor(QPalette::ToolTipText, QColor(0xe6, 0xe8, 0xeb));
    palette.setColor(QPalette::PlaceholderText, QColor(0x5a, 0x5f, 0x66));
    palette.setColor(QPalette::Link, QColor(0x3b, 0x82, 0xf6));

    const QColor disabled(0x5a, 0x5f, 0x66);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
    app.setPalette(palette);

    // ":/" 开头的路径是编进程序里的资源文件(见 CMakeLists.txt 的 qt_add_resources)
    QFile qss(QStringLiteral(":/style/dark.qss"));
    if (qss.open(QIODevice::ReadOnly))
        app.setStyleSheet(QString::fromUtf8(qss.readAll()));
}

void repolish(QWidget *widget)
{
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

void repolishTree(QWidget *widget)
{
    repolish(widget);
    for (QWidget *child : widget->findChildren<QWidget *>())
        repolish(child);
}

} // namespace Theme
