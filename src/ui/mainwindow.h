#pragma once


#include <QMainWindow>
#include <functional>

#include "data/perfmonitor.h"
#include <QRegion>
#include <QElapsedTimer>
#include <QSet>
#include <QJsonArray>
#include <QHash>

#include "automation/flowreport.h"
#include "data/configbundle.h"
#include "data/logfile.h"
#include "data/filestore.h"
#include "data/csvstream.h"
#include "data/framelog.h"
#include "comm/streamdecoder.h"

// 前置声明：头文件里只用到这些类的指针，告诉编译器"有这个类"就够了，
// 不用 #include 它们的头文件，改动时少重新编译一些文件
class QComboBox;
class QListWidget;
class AmbientRenderer;
class QAbstractButton;
class QFrame;
class QTimer;
class GlowFader;
class QGraphicsDropShadowEffect;
class QProgressBar;
class QLabel;
class ServerBridge;
class PluginManager;
class QPushButton;
class QSplitter;
class QToolButton;
class CustomProtocolStore;
struct CustomProtocolDefinition;
class ChannelStore;
class ChannelSender;
class FunctionManager;
class CommandPanel;
class CommandStore;
class ConsolePanel;
class DataSource;
class ModbusSource;
class FilePanel;
class ChecksumWindow;
class FileStore;
class FileTransfer;
class SoundPlayer;
struct TransferOptions;
class FlowPanel;
class ConnectionPanel;
class RemoteVelixSource;
class Recorder;
class QStackedWidget;
class ConnectionChip;
class ConnectionPopover;
class SideBar;
class ActivityBar;
class CommandRegistry;
class CommandPalette;
class AgentPanel;
class Workspace;
namespace Ai {
class McpBridgeServer;
struct ToolHost;
}
class QAction;
class QToolBar;
namespace CsvImport { struct Result; }

namespace Automation {
class AutomationStore;
class FlowRunner;
class ProfileStore;
class RuleEngine;
}

// 主窗口：把各部分拼起来、连起来。数据流向：
//   某种连接方式的 DataSource --字节--> StreamDecoder --帧--> ChannelStore --> 波形、通道列表
//                                                        --文字--> ConsolePanel
//   ConsolePanel / CommandPanel(指令列表) / 工作台里的按钮 --命令--> 当前打开的那个数据源
//   文字 --> FlowRunner(正在等回复的流程)、RuleEngine(满足条件就启动流程)；流程发的命令也走数据源
//   传文件时：数据源收到的字节改交给 FileTransfer(要看 ACK / NAK 这些单字节)，传完再交回解码器
// 各种连接方式同一时间只开一个，后面的流程完全一样，不区分字节是从哪来的
class UpdateChecker;
struct ReleaseInfo;

class MainWindow : public QMainWindow
{
    Q_OBJECT  // 用到信号与槽的类都要加这个宏

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    // 设了背景图时，在所有东西最底下画背景图，再盖一层窗口背景色(「图片暗化」)
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    // 上面说的背景图 + 暗化，画到 painter 上(窗口坐标)。工具栏展开时也用它把自己那块背景重画一遍
    void paintBackground(QPainter &painter);
    // 事件过滤器：别的控件收到事件前先经过这里。用来接住工具栏空白处的按下 / 双击(拖动窗口、放大)，
    // 以及工具栏展开时先画好背景
    bool eventFilter(QObject *watched, QEvent *event) override;
    // 窗口状态变了(进出全屏、最大化 / 还原)：全屏时 macOS 收起红黄绿按钮，Windows 更新最大化 / 还原图标
    void changeEvent(QEvent *event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif

private:
    void setupToolBar();
    // 窗口毛玻璃(macOS)：按现在的外观设置显示 / 藏起系统的模糊层
    void updateGlass();
    // macOS：标题栏和工具栏合成一条(标题栏透明、工具栏顶到最上面)，返回给红黄绿按钮让位的那段空白
    void setupTitleBar(QToolBar *bar);
    void registerChoiceApis();
    void setupCentralArea();
    void setupStatusBar();
    // 各部分之间的连线(mainwindow_dataflow.cpp)。connectDataFlow 按顺序调下面几段：
    // 同一个信号的几个槽按连接的先后调用，有几处顺序有讲究，别打乱
    void connectDataFlow();
    void connectChannels();    // 日志、图像、通道列表、通道发送、function
    void connectSources();     // 工具栏、每种连接方式的数据源
    void connectDecoder();     // 解码器 -> 数据中心 / 命令行 / 终端
    void connectAutomation();  // 自动化：规则、流程、方案
    void connectSending();     // 文件、状态栏、侧边栏，命令行 / 指令 / 控件 -> 设备
    // 工作台布局文件放在哪；老版本把协议存成整数，读旧文件时换成字符串键
    static QString layoutFilePath();
    static QString protocolKeyFromLegacyMode(int mode);
    // 快捷键：「设置 → 快捷键」里那张表的每个功能建一个窗口级 QAction，按键改了重新套(applyShortcuts)
    void setupShortcuts();
    void applyShortcuts();
    // 命令面板(mainwindow_commands.cpp)：内置功能登记成命令，Ctrl+Shift+P 打开
    void setupCommands();
    void openCommandPalette();
    void toggleConnection();
    void stopActiveFlow(const QString &id = {});
    bool flowRunning() const;
    void addRecordingMarker();
    void maybeRecordEvent(const QString &text);
    void toggleRecording();     // 工具栏「录制」：开始 / 停止把收到的数据录成 .vxrec
    void updateRecordButton();  // 更新录制图标和悬停提示中的时长
    ConnectionPanel *currentPanel() const;  // 「连接方式」下拉框选的那种
    // 各连接方式的参数，按 key 存成一个 JSON：存设置、导出配置用
    QJsonObject panelSettings() const;
    void loadPanelSettings(const QJsonObject &panels, const QString &kind);
    // 工具栏「配置」菜单：所有配置导出成一个 .velix 文件 / 从 .velix 文件导入，勾选要哪几部分
    void exportConfig();
    QJsonArray m_staticChannelsBeforeCsv;  // 重连 / 打开 CSV 前的静态通道，换回设备时放回原位
    bool m_emptyChannelsChecked = false;  // 这次连接查过空的旧通道没有(见 connectDecoder)
    qint64 m_framesSinceOpen = 0;
    int m_widestFrame = 0;
    void exportCsv();  // 「设置」→「导出数据 (CSV)…」
    // 单次触发等到了、触发设置里勾了「自动存成 CSV」：把这一屏存进数据文件夹的 captures
    void exportTriggerCapture(qint64 firstFrame, qint64 lastFrame);
    void configureChannelSend(int channelIndex);
    // 通道右键「写入值…」：已连接 Modbus、通道是线圈或保持寄存器时可用，填值后发 W 命令(#15)
    bool canWriteModbusChannel(int channelIndex) const;
    void writeModbusChannel(int channelIndex);
    void wireChannelSender(ChannelSender *sender);
    ChannelSender *channelSenderFor(const QString &id) const;
    void saveChannelSendProfiles();
    void loadChannelSendProfiles(const QJsonArray &profiles);
    void processCsvFunctions(const CsvImport::Result &data, bool appendFrames);
    // 检查更新：quiet 为 true 是启动时悄悄查(没新版本、查不到都不打扰)，false 是从菜单点的(结果都弹窗说)
    void checkForUpdates(bool quiet);
    void showUpdate(const ReleaseInfo &release);
    bool importConfig();
    bool importConfigFile(const QString &path);
    QJsonObject collectConfig(const QList<ConfigBundle::Part> &parts, bool includeSensitive = false) const;
    void applyConfig(const QJsonObject &parts, const QList<ConfigBundle::Part> &selected);
    void updateConnectionState();
    void updateConnectionChip();  // 工具栏连接按钮上的文字、卡片里连接按钮的状态
    // 「协议」下拉框：内置的自动识别 / JustFloat / 文字，加上用户保存的自定义协议
    void refreshProtocolBox();
    // 「协议」下拉框的键(custom:<名字>)对应的定义；内置格式、协议插件返回空
    const CustomProtocolDefinition *protocolDefinition(const QString &key) const;
    void applyProtocol();         // 按下拉框的选择设置 StreamDecoder
    void applyCustomChannels();   // 连上后把自定义协议的通道名 / 单位再套一次（连接时通道库被 reset 过）
    void editCustomProtocols();   // 设置 → 自定义协议…
    // 校验计算器(#12)：不挡主窗口的独立窗口，第一次用时才建
    ChecksumWindow *checksumWindow();
    // VELIX 按钮外面的光晕：没连没有，hover 蓝色，连接中橙色，连上常亮绿色，连上后 hover 红色
    void updateBrandGlow();
    void updateLinkStats();
    ModbusSource *modbusForStats() const;
    void showModbusStats(const ModbusSource *source);
    void updatePerfHint();
    void applyChannelInfo(const QList<ChannelMeta> &channels);
    void flushSkipLog();
    bool waitForFunctions(const QString &what);  // 等 function 在后台算完(久了弹进度框)，见实现  // 每秒把 function 后台跳过的帧汇总一行写进运行日志  // 每秒看一次主线程被谁占着，占多了在状态栏提示(卡顿提示)
    // 人手动发送(命令行、指令、按钮控件)都走 sendManual：流程正在跑时按设置先问一下。
    // 流程自己发的命令不走这里
    void sendToDevice(const QByteArray &data);
    void sendManual(const QByteArray &data, const QString &shown);
    bool confirmManualSend(const QString &shown);
    bool sendBytes(const QByteArray &data, const QString &shown);
    void showUnreadReply(int count, const QString &line);
    void openSettingsDialog(bool focusAi = false);
    Ai::ToolHost makeAgentHost();
#ifdef __EMSCRIPTEN__
    void initWasmRemoteMode();
    void setupWebControls(RemoteVelixSource *source);
    void receiveWebState(const QJsonObject &snapshot);
    void refreshWebControls();
    void submitWebConnection(bool toggle);
    void webTool(const QString &name, const QJsonObject &args, std::function<void()> done = {});
    RemoteVelixSource *m_web = nullptr;
    QJsonObject m_webConnection, m_webProtocol, m_webBaseline, m_webRunner;
    QString m_webKind, m_webProfile;
    bool m_webWritable = false;
    bool m_webPending = false;
    bool m_webApplying = false;
    void submitWebVariable(const QString &name, const QString &value);
    QHash<QString, QString> m_webVariablesPending;
    bool m_webProfilePending = false;
    QLabel *m_webStatus = nullptr;
    QListWidget *m_webFiles = nullptr;
    QJsonArray m_webFileIndex;
    QJsonArray m_webCommands;
    QJsonObject m_webRecording;
    QElapsedTimer m_webFileScan;
    bool m_webRecordingPending = false;
#endif
    bool startRecordingTo(const QString &path, QString *error);
    bool stopRecordingSession(QString *summary, QString *error);
    bool addRecordingMarkerText(const QString &text, QString *error);
    bool exportCsvTo(const QString &path, const QList<int> &channels, qint64 firstFrame, qint64 lastFrame,
                     QString *summary, QString *error);
    void sendFileNonInteractive(const QString &fileIdOrKey, const QString &protocol,
                                std::function<void(const QString &)> done);
    bool exportConfigTo(const QString &path, const QList<ConfigBundle::Part> &parts, QString *error);
    bool importConfigNonInteractive(const QString &path, const QList<ConfigBundle::Part> &parts, QString *error);
    bool m_agentFrameCapture = false;
    void applySidebarWidth();
    // 全屏显示当前页面：藏起顶栏、侧边栏、状态栏，窗口全屏；Esc 或再按一次快捷键退出，回到原来的样子
    void setPresenting(bool on);
    bool m_presenting = false;
    bool m_wasMaximized = false;  // 进全屏前是不是最大化，退出时还原
    QAction *m_exitPresent = nullptr;  // Esc，只在全屏时有效
    // 手动点「运行」或者规则触发，没连接设备时不跑。delayMs：规则的触发后延时
    // triggerLine / triggerValue：规则启动时触发的那一行和取到的值(流程里的 ${TRIGGER_LINE}、${TRIGGER_VALUE})
    // offline：没连着设备也运行(规则「设备断开」触发的：记一笔、响一声、写表格，发不出东西)
    bool startFlow(const QString &flowId, int delayMs = 0, const QString &triggerLine = QString(),
                   const QString &triggerValue = QString(), int fromStep = 0, bool offline = false,
                   QString *error = nullptr);

    // 文件传输。同一时间只传一个；没连接、已经在传时返回 false，error 里写原因
    void sendFile(const QString &fileId);  // 人从文件区、命令行点的
    bool startTransfer(const QByteArray &data, const QString &fileName, const TransferOptions &options,
                       const QString &label, bool fromFlow, QString *error);
    // 流程的「传输文件」步骤：file 是文件区里的编号或名字，ownOptions 为 false(老流程没设)用老版本在文件上设的传输方式
    void startFlowTransfer(const QString &file, bool ownOptions, const QJsonObject &options, FileStore::Match fileBy);
    void onTransferFinished(int result, const QString &message);
    DataSource *activeSource() const;  // 当前打开的数据源，都没开时返回 nullptr
    DataSource *connectingSource() const;  // 正在连接(还没连上)的数据源，没有就返回 nullptr

    // 启动时恢复、退出时保存：工作台布局存成 JSON 文件，串口、波特率、窗口大小存 QSettings
    void restoreState();
    void saveState();
    void updateReceiveStatus();
    void updateConnectionIndicators();

    // 数据通路
    quint64 m_deviceSession = 0;
    QElapsedTimer m_portScan;
    QJsonArray m_serialPorts;
    QList<ConnectionPanel *> m_panels;  // 每种连接方式一个面板(里面带着它的数据源)

    // 缩放好的背景图：窗口大小或图片变了才重新缩放(缩放大图很慢，不能每次重画都做)
    QPixmap m_ambientBackground;
    AmbientRenderer *m_ambientRenderer = nullptr;
    QTimer *m_ambientTimer = nullptr;
    QElapsedTimer m_ambientClock;
    double m_ambientPhase = 0;
    void syncAmbientBackground();
    QPixmap m_scaledBackground;
    QSize m_scaledFor;
    qint64 m_scaledKey = 0;
    QRectF m_scaledCrop;
    int m_scaledBlur = 0;
    DataSource *m_lastOpened = nullptr;  // 上次成功打开的数据源，区分实时采集和文件回放
    QString m_lastLayout;                // 上次连接时的通道布局，用于核对寻址方式变化
    QJsonArray m_pendingCsvFunctions;  // CSV 通道建好后再恢复 function，才能按文件通道名计算
    bool m_csvDataLoaded = false;
    // 打开 CSV 前用户在通道列表里改的名字 / 单位：CSV 用文件自己的通道名，离开 CSV(换别的数据源)时还原；
    // 在 CSV 模式下保存布局、导出配置也写这一份，不会因为看了一次 CSV 就丢
    bool m_csvNamesSaved = false;
    QHash<int, QString> m_savedAliases;
    QHash<int, QString> m_savedUnits;
    QJsonObject layoutForSaving() const;
    bool m_csvRebuilding = false;
    bool m_csvReprocessQueued = false;
    StreamDecoder *m_decoder = nullptr;
    FrameLog *m_frameLog = new FrameLog(this);
    // 录制时同时边收边写的 CSV(「设置」→「数据」里打开)，跟录制文件同名
    CsvStream m_csvStream;
    QTimer *m_csvTimer = nullptr;
    void flushCsvStream();  // 解码器记最近收到的每条消息，「协议帧」控件看
    ChannelStore *m_store = nullptr;
    FunctionManager *m_functions = nullptr;
    ChannelSender *m_channelSender = nullptr;
    QHash<QString, ChannelSender *> m_channelSenders;
    QJsonArray m_channelSendProfiles;
    QSet<ChannelSender *> m_flowSenders;
    bool m_runtimeFlowRefreshPending = false;
    bool m_startingFlow = false;
    CommandStore *m_commands = nullptr;  // 自定义指令，跟工作台布局存在同一个文件里
    Automation::AutomationStore *m_automation = nullptr;  // 流程和规则，也存在布局文件里
    Automation::RuleEngine *m_ruleEngine = nullptr;
    Automation::FlowRunner *m_runner = nullptr;
    QString m_runningFlowName;          // 正在跑的流程叫什么，结束时显示"握手测试 成功"用
    QString m_lastStartedFlowId;        // 同上，流程的编号(「流程状态」控件只看一个流程时按它对结果)
    // 日志(「设置」→「日志」)：收发记录写文件(开着才写)、每次流程跑完存一份报告
    LogFile m_trafficLog{QStringLiteral("收发记录"), 0};
    QTimer *m_logFlushTimer = nullptr;  // 收发记录量大，不每行写盘，每秒写一次
    bool m_trafficLogFailed = false;    // 写失败提示过一次了：不再每行都提示
    Automation::FlowReport m_flowReport;
    QString m_reportTrigger;            // 规则启动流程时触发的那一行，写进报告开头
    void wireLogs();
    void writeFlowReport();
    QSet<QString> m_suppressedRules;    // 这次运行中已经提示过"没启动"的规则，每条只提示一次，免得刷屏
    QSet<QString> m_unevaluableRules;   // 这次连接中已经提示过"比较不了"的规则，也是每条只提示一次
    FileStore *m_files = nullptr;       // 文件区，也存在布局文件里
    bool m_recordAutomaticEvents = true;
    QString m_lastRecordedEvent;
    qint64 m_lastRecordedEventMs = -1000;
    Recorder *m_recorder = nullptr;     // 录制收到的原始字节
    // 方案：一套流程 + 规则。当前方案的内容就在上面的 m_automation 里(文件区 m_files 所有方案共用)
    Automation::ProfileStore *m_profiles = nullptr;
    QString m_currentProfileId;         // 换了方案时在命令行记一笔
    FileTransfer *m_transfer = nullptr; // 正在进行的传输，没有就是空
    SoundPlayer *m_sound = nullptr;     // 流程的「提示音」步骤
    QString m_transferLabel;            // "固件 · YMODEM"，进度和日志里用
    bool m_transferFromFlow = false;    // 是流程发起的：传完要把结果告诉执行引擎

    // 界面
    QByteArray m_terminalLine;  // 逐键输入只在本次连接内匹配完整指令
    ConsolePanel *m_console = nullptr;
    CommandPanel *m_commandPanel = nullptr;
    FlowPanel *m_flowPanel = nullptr;
    FilePanel *m_filePanel = nullptr;
    ChecksumWindow *m_checksumWindow = nullptr;
    AgentPanel *m_agentPanel = nullptr;
    QStringList m_recentTerminalLines;
    QWidget *m_transferBar = nullptr;   // 状态栏里的传输进度：名字、进度条、取消，传输时才显示
    QLabel *m_transferText = nullptr;
    QProgressBar *m_transferProgress = nullptr;
    Workspace *m_workspace = nullptr;
    SideBar *m_sidebar = nullptr;
    ActivityBar *m_activityBar = nullptr;
    QSplitter *m_mainSplitter = nullptr;
    // 工作台收起时，展开工作台的 » 放在侧边栏标题栏最左边
    QWidget *m_expandWorkspace = nullptr;
    int m_sidebarWidth = 340;             // 侧边栏展开时多宽，收起再展开时恢复，也存进设置
    QComboBox *m_connectionBox = nullptr;           // 连接方式
    QStackedWidget *m_connectionStack = nullptr;    // 这种连接方式的参数，跟着下拉框换
    ConnectionChip *m_connectionChip = nullptr;     // 工具栏上的「串口 · COM3 · 115200 ⌄」，点开卡片
    ConnectionPopover *m_connectionPopover = nullptr;  // 连接方式、参数、连接按钮都在这张卡片里
    QPushButton *m_popoverConnect = nullptr;        // 卡片里的连接 / 断开 / 取消
    QTimer *m_reconnectTimer = nullptr;             // 已连接时修改参数后防抖自动重连
    void applyLiveReconnect();
    QComboBox *m_protocolBox = nullptr;
    CustomProtocolStore *m_customProtocols = nullptr;  // 用户保存的自定义协议
    QToolButton *m_brand = nullptr;  // 左上角的 VELIX：点一下连接 / 取消 / 断开，颜色表示状态
    QGraphicsDropShadowEffect *m_brandGlow = nullptr;  // VELIX 外面那层光晕(0 偏移的阴影，看起来像发光)
    GlowFader *m_brandFader = nullptr;                 // 光晕的颜色、亮灭、呼吸都渐变，不突变
    GlowFader *m_brandTextFader = nullptr;             // VELIX 字的颜色也渐变
    bool m_brandHovered = false;                       // 鼠标是不是在 VELIX 上(决定光晕颜色)
    bool m_brandPressed = false;                       // 鼠标是不是按在 VELIX 上(字变深一点的蓝)
    QPushButton *m_recordButton = nullptr;
    QAbstractButton *m_settingsButton = nullptr;
    void syncActivityBar();
    QHash<QString, QAction *> m_shortcutActions;  // 功能编号 → 它的 QAction
    CommandRegistry *m_commandRegistry = nullptr;  // 命令面板里能执行的全部内置命令
    CommandPalette *m_commandPalette = nullptr;
    QLabel *m_stateLabel = nullptr;
    QLabel *m_channelSendLabel = nullptr;
    QElapsedTimer m_lastReceive;
    QLabel *m_statsLabel = nullptr;
    QLabel *m_perfLabel = nullptr;     // 卡顿提示：「⚠ 卡顿：function「滤波」」，悬停看原因和办法
    ServerBridge *m_bridge = nullptr;  // 转发到自己的服务器(「设置」→「服务器」)
    Ai::McpBridgeServer *m_mcpBridge = nullptr;  // 远程控制与 MCP 服务
    PluginManager *m_plugins = nullptr;  // 插件(启动时从插件文件夹加载)
    QLabel *m_bridgeLabel = nullptr;   // 状态栏：「☁ 服务器已连接」，没开不显示
    QElapsedTimer m_perfClock;         // 上次取耗时到现在多久(界面卡住时定时器会晚到，按实际时间折算)
    int m_perfQuietSeconds = 0;        // 连续几秒没问题了，够了就收起提示
    PerfMonitor::BusyJudge m_busyJudge;
    // 设备发的 #CH 还没套：等后面的波形帧核对路数(见 connectDecoder)
    QList<ChannelMeta> m_pendingChannelInfo;
    int m_pendingChannelFrames = 0;
    bool m_hasPendingChannelInfo = false;  // 哪一样占得太多(波形图要连着几秒)
    QHash<QString, qint64> m_perfHinted;
    qint64 m_skippedFunctionFrames = 0;  // function 后台跳过的帧，攒着一分钟在命令行提示一次
    // 这一秒 function 后台跳过的帧(每秒汇总一行写进运行日志)
    struct SkipLog
    {
        int count = 0;
        int idleCount = 0;        // 其中没有设备数据时补的帧(还没有帧号)
        qint64 firstFrame = -1;   // 设备数据帧号的范围
        qint64 lastFrame = -1;
        int maxWaitMs = 0;
        QStringList functions;
    };
    SkipLog m_skipLog;  // 每个原因上次写进命令行的时间，同一个原因一分钟内不重复写
    QToolButton *m_replyButton = nullptr;  // 状态栏里的"最新回复"，命令行看不见时才显示
    int m_unread = 0;                      // 命令行看不见时收到了几行
    UpdateChecker *m_updates = nullptr;
    QToolButton *m_updateButton = nullptr;  // 状态栏右边「有新版本」，查到新版本才显示
    QToolBar *m_toolBar = nullptr;
    QAction *m_titleBarInset = nullptr;  // macOS 工具栏最左边给红黄绿按钮让位的空白，其他系统没有
    QWidget *m_winControls = nullptr;    // Windows 工具栏右上角的最小化 / 最大化 / 关闭按钮容器
    QToolButton *m_winMaxButton = nullptr;

    // Modbus 的解码器接收转换后的波形，通信速率需另取 RTU/TCP 收发字节。
    struct {
        QElapsedTimer clock;
        quint64 bytes = 0;
        int framesPerSecond = 0;
        double kbPerSecond = 0;
    } m_modbusRate;
    StreamDecoder::Stats m_lastStats;  // 上一秒的累计统计，前后相减得到每秒速率
    // 认不出的字节连着几秒占一大半：可能协议、波特率选错了，在命令行提示一次(每次连接最多一次)
    int m_garbledSeconds = 0;
    bool m_garbledHinted = false;
};
