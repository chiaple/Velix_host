#pragma once

#include <QWidget>

// 左侧控制面板：停止按钮 + 按功能分页的命令按钮(运行 / 辨识 / 有感 / 诊断)。
// 目前只有界面，按钮还没接到串口
class ControlPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ControlPanel(QWidget *parent = nullptr);

private:
    QWidget *createRunPage();
    QWidget *createCalibrationPage();
    QWidget *createSensoredPage();
    QWidget *createDiagnosticPage();
};
