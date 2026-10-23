#pragma once

#include <QWidget>

// 右侧状态面板：实时数据读数 + 转子角度视图(见 Issue #1)。
// 目前只有界面，数值还没接到 JustFloat 解析
class StatusPanel : public QWidget
{
    Q_OBJECT

public:
    explicit StatusPanel(QWidget *parent = nullptr);
};
