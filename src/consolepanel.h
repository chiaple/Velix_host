#pragma once

#include <QWidget>

// 底部命令行：上面显示收发记录，下面输入任意命令发给固件。
// 目前只有界面，还没接到串口
class ConsolePanel : public QWidget
{
    Q_OBJECT

public:
    explicit ConsolePanel(QWidget *parent = nullptr);
};
