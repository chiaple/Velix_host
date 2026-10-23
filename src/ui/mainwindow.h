#pragma once

#include <QMainWindow>

#include "comm/streamdecoder.h"

// 前置声明：头文件里只用到这些类的指针，告诉编译器"有这个类"就够了，
// 不用 #include 它们的头文件，改动时少重新编译一些文件
class QComboBox;
class QLabel;
class QPushButton;
class ChannelStore;
class ConsolePanel;
class SerialSource;

// 主窗口：把各部分拼起来、连起来。数据流向：
//   SerialSource --字节--> StreamDecoder --帧--> ChannelStore --> 波形、通道列表
//                                       --文字--> ConsolePanel
//   ConsolePanel --命令--> SerialSource
class MainWindow : public QMainWindow
{
    Q_OBJECT  // 用到信号与槽的类都要加这个宏

public:
    explicit MainWindow(QWidget *parent = nullptr);

private:
    void setupToolBar();
    void setupCentralArea();
    void setupStatusBar();
    void connectDataFlow();

    void refreshPorts();
    void toggleConnection();
    void updateConnectionState();
    void updateLinkStats();
    void sendToDevice(const QByteArray &data);

    // 数据通路
    SerialSource *m_source = nullptr;
    StreamDecoder *m_decoder = nullptr;
    ChannelStore *m_store = nullptr;

    // 界面
    ConsolePanel *m_console = nullptr;
    QComboBox *m_portBox = nullptr;
    QComboBox *m_baudBox = nullptr;
    QComboBox *m_protocolBox = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_connectButton = nullptr;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_statsLabel = nullptr;

    StreamDecoder::Stats m_lastStats;  // 上一秒的累计统计，前后相减得到每秒速率
};
