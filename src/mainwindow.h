#pragma once

#include <QMainWindow>

// 前置声明：头文件里只用到这些类的指针，告诉编译器"有这个类"就够了，
// 不用 #include 它们的头文件，改动时少重新编译一些文件
class QComboBox;
class QLabel;
class QPushButton;
class SerialLink;

// 主窗口。QMainWindow 自带菜单栏、工具栏、状态栏和中央区域
class MainWindow : public QMainWindow
{
    Q_OBJECT  // 用到信号与槽的类都要加这个宏

public:
    explicit MainWindow(QWidget *parent = nullptr);

private:
    void setupToolBar();
    void setupCentralArea();
    void setupStatusBar();

    void refreshPorts();
    void toggleConnection();
    void updateConnectionState();
    void updateRxRate();

    SerialLink *m_link = nullptr;

    QComboBox *m_portBox = nullptr;
    QComboBox *m_baudBox = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_connectButton = nullptr;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_rateLabel = nullptr;

    qint64 m_rxBytes = 0;  // 上次刷新速率以来收到的字节数
};
