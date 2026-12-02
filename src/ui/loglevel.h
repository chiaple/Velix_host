#pragma once

#include <QColor>
#include <QList>
#include <QPair>
#include <QString>

// 自动化日志在终端里的颜色：日志步骤选的颜色名("success"、"error"……或者 "#rrggbb")换成当前主题的颜色。
// 终端和步骤编辑窗口(选颜色的下拉框)共用
namespace LogLevel {
QColor color(const QString &level);
// 预设的颜色：(名字, 显示的文字)
QList<QPair<QString, QString>> choices();
}
