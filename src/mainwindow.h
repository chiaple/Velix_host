#pragma once

#include <QMainWindow>

// 主窗口。QMainWindow 自带菜单栏、工具栏、状态栏和中央区域
class MainWindow : public QMainWindow
{
    Q_OBJECT  // 用到信号与槽的类都要加这个宏

public:
    explicit MainWindow(QWidget *parent = nullptr);
};
