#pragma once

#include <QByteArray>

class QComboBox;

// 命令末尾自动加的换行符。不同设备要求不同(比如 Velix 固件要 \r\n)，
// 命令行和按钮控件都要选，选项放在这里共用
namespace LineEnding {

// 往下拉框里填 "\r\n / \n / 不加" 三项，并选中 current
void populate(QComboBox *box, const QByteArray &current = "\r\n");

} // namespace LineEnding
