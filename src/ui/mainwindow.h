#pragma once

#include <QMainWindow>
#include <QSet>

#include "comm/serialoptions.h"
#include "data/configbundle.h"
#include "comm/streamdecoder.h"

// 前置声明：头文件里只用到这些类的指针，告诉编译器"有这个类"就够了，
// 不用 #include 它们的头文件，改动时少重新编译一些文件
class QComboBox;
class QProgressBar;
class QLabel;
class QPushButton;
class QSplitter;
class QToolButton;
class ChannelStore;
class CommandPanel;
class CommandStore;
class ConsolePanel;
class DataSource;
class FilePanel;
class FileStore;
class FileTransfer;
struct TransferOptions;
class FlowPanel;
class SerialSource;
class SideBar;
class SimulatedSource;
class Workspace;

namespace Automation {
class AutomationStore;
class FlowRunner;
class ProfileStore;
class RuleEngine;
}

// 主窗口：把各部分拼起来、连起来。数据流向：
//   SerialSource / SimulatedSource --字节--> StreamDecoder --帧--> ChannelStore --> 波形、通道列表
//                                                        --文字--> ConsolePanel
//   ConsolePanel / CommandPanel(指令列表) / 工作台里的按钮 --命令--> 当前打开的那个数据源
//   文字 --> FlowRunner(正在等回复的流程)、RuleEngine(满足条件就启动流程)；流程发的命令也走数据源
//   传文件时：数据源收到的字节改交给 FileTransfer(要看 ACK / NAK 这些单字节)，传完再交回解码器
// 两种数据源同一时间只开一个，后面的流程完全一样，不区分字节是从哪来的
class MainWindow : public QMainWindow
{
    Q_OBJECT  // 用到信号与槽的类都要加这个宏

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    // 设了背景图时，在所有东西最底下画背景图，再盖一层窗口背景色(「图片暗化」)
    void paintEvent(QPaintEvent *event) override;

private:
    void setupToolBar();
    void setupCentralArea();
    void setupStatusBar();
    void connectDataFlow();

    void refreshPorts();
    // 要连的串口名：选的是列表里的就用它背后的端口名；手动输入的(列表里没有，比如虚拟串口
    // /dev/ttys003)就用输入的文字
    QString selectedPort() const;
    void toggleConnection();
    void toggleSimulation();
    void openSerialSettings();  // 波特率旁边的 ⚙
    // 工具栏「配置」菜单：所有配置导出成一个 .velix 文件 / 从 .velix 文件导入，勾选要哪几部分
    void exportConfig();
    void importConfig();
    QJsonObject collectConfig(const QList<ConfigBundle::Part> &parts) const;
    void applyConfig(const QJsonObject &parts, const QList<ConfigBundle::Part> &selected);
    void updateConnectionState();
    void updateLinkStats();
    // 人手动发送(命令行、指令、按钮控件)都走 sendManual：流程正在跑时按设置先问一下。
    // 流程自己发的命令不走这里
    void sendToDevice(const QByteArray &data);
    void sendManual(const QByteArray &data, const QString &shown);
    bool confirmManualSend(const QString &shown);
    void sendBytes(const QByteArray &data, const QString &shown);
    void showUnreadReply(int count, const QString &line);
    void applySidebarWidth();
    // 手动点「运行」或者规则触发，没连接设备时不跑。delayMs：规则的触发后延时
    void startFlow(const QString &flowId, int delayMs = 0);

    // 文件传输。同一时间只传一个；没连接、已经在传时返回 false，error 里写原因
    void sendFile(const QString &fileId);  // 人从文件区、命令行点的
    bool startTransfer(const QByteArray &data, const QString &fileName, const TransferOptions &options,
                       const QString &label, bool fromFlow, QString *error);
    // 流程的「传输文件」步骤：file 是文件区里的编号或名字，ownOptions 为 false 用文件区里设好的传输方式
    void startFlowTransfer(const QString &file, bool ownOptions, const QJsonObject &options);
    void onTransferFinished(int result, const QString &message);
    DataSource *activeSource() const;  // 当前打开的数据源，都没开时返回 nullptr

    // 启动时恢复、退出时保存：工作台布局存成 JSON 文件，串口、波特率、窗口大小存 QSettings
    void restoreState();
    void saveState() const;

    // 数据通路
    SerialSource *m_serial = nullptr;

    // 缩放好的背景图：窗口大小或图片变了才重新缩放(缩放大图很慢，不能每次重画都做)
    QPixmap m_scaledBackground;
    QSize m_scaledFor;
    qint64 m_scaledKey = 0;
    QRectF m_scaledCrop;
    SimulatedSource *m_simulated = nullptr;
    DataSource *m_lastOpened = nullptr;  // 上次打开的是哪个，换了一种数据源就把通道清掉重来
    StreamDecoder *m_decoder = nullptr;
    ChannelStore *m_store = nullptr;
    CommandStore *m_commands = nullptr;  // 自定义指令，跟工作台布局存在同一个文件里
    Automation::AutomationStore *m_automation = nullptr;  // 流程和规则，也存在布局文件里
    Automation::RuleEngine *m_ruleEngine = nullptr;
    Automation::FlowRunner *m_runner = nullptr;
    QString m_runningFlowName;          // 正在跑的流程叫什么，结束时显示"握手测试 成功"用
    QSet<QString> m_suppressedRules;    // 这次运行中已经提示过"没启动"的规则，每条只提示一次，免得刷屏
    QSet<QString> m_unevaluableRules;   // 这次连接中已经提示过"比较不了"的规则，也是每条只提示一次
    FileStore *m_files = nullptr;       // 文件区，也存在布局文件里
    // 方案：一套流程 + 规则 + 文件区。当前方案的内容就在上面的 m_automation、m_files 里
    Automation::ProfileStore *m_profiles = nullptr;
    QString m_currentProfileId;         // 换了方案时在命令行记一笔
    FileTransfer *m_transfer = nullptr; // 正在进行的传输，没有就是空
    QString m_transferLabel;            // "固件 · YMODEM"，进度和日志里用
    bool m_transferFromFlow = false;    // 是流程发起的：传完要把结果告诉执行引擎

    // 界面
    ConsolePanel *m_console = nullptr;
    CommandPanel *m_commandPanel = nullptr;
    FlowPanel *m_flowPanel = nullptr;
    FilePanel *m_filePanel = nullptr;
    QWidget *m_transferBar = nullptr;   // 状态栏里的传输进度：名字、进度条、取消，传输时才显示
    QLabel *m_transferText = nullptr;
    QProgressBar *m_transferProgress = nullptr;
    Workspace *m_workspace = nullptr;
    SideBar *m_sidebar = nullptr;
    QSplitter *m_mainSplitter = nullptr;
    // 只收起一边时，收起的那边整个让出来，展开按钮放在另一边的标题栏里(不留窄边)
    QWidget *m_expandWorkspace = nullptr;  // 侧边栏标签栏最左边的 »
    QWidget *m_expandSidebar = nullptr;    // 工作台标题栏最右边的 «(带未读数)  // 左边工作台、右边侧边栏
    int m_sidebarWidth = 340;             // 侧边栏展开时多宽，收起再展开时恢复，也存进设置
    QComboBox *m_portBox = nullptr;
    QComboBox *m_baudBox = nullptr;
    QToolButton *m_serialSettingsButton = nullptr;  // 波特率旁边的 ⚙：数据位、校验、停止位、流控、DTR/RTS
    SerialOptions m_serialOptions;                  // 存进设置，每次打开串口都用
    QComboBox *m_protocolBox = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_connectButton = nullptr;
    QPushButton *m_simulateButton = nullptr;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_statsLabel = nullptr;
    QToolButton *m_replyButton = nullptr;  // 状态栏里的"最新回复"，命令行看不见时才显示

    StreamDecoder::Stats m_lastStats;  // 上一秒的累计统计，前后相减得到每秒速率
};
