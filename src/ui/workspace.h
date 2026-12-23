#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMetaObject>
#include <QRect>
#include <QWidget>

#include <memory>

#include "data/channelprofiles.h"
#include <QImage>

#include <functional>

class QAction;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPoint;
class QStackedWidget;
class QTabBar;
class QPushButton;
class QUndoGroup;
class QUndoStack;
class QTimer;
class QToolButton;
class ChannelStore;
struct ModbusConfig;
class QMenu;
class FileStore;
class FileBrowserTile;
class FrameLog;
class FunctionManager;
class CommandStore;
class ConsolePanel;
class FrameRateMeter;
class GlowButton;
class Tile;
class TileCanvas;
class TimeWindow;
class VideoTile;
namespace Automation { class AutomationStore; class ProfileStore; }

// 工作台：多个页面(标签页)，每个页面是一张网格画布，上面自由摆放控件。
//   - 标题栏：「工作台」菜单(添加控件、新建页面、清空数据、锁定布局)、显示多少点(对所有波形图生效)
//   - 底部时间轴：拖动跳转、Δt、暂停 / 继续
//   - 页面标签放在标题栏同一行：「＋」加空白页面，双击标签改名，✕ 关闭；只有一页时不显示标签
//   - 右键页面空白处也能添加控件，放在点的位置
//   - 底部时间轴滑块：拖动跳到任意时间，所有页面共用
//   - 左上角 « 收起成一条窄边，侧边栏铺满窗口；窄边上的 » 再展开
// 所有波形图共用一个 TimeWindow，横轴同步；共用一个 FrameRateMeter，频谱换算 Hz
class PluginManager;

class Workspace : public QWidget
{
    Q_OBJECT

public:
    explicit Workspace(ChannelStore *store, FunctionManager *functions, QWidget *parent = nullptr);
    ~Workspace() override;
    void attachRemoteWorkspace(class RemoteVelixSource *source);
    bool syncRemotePages(const QJsonObject &args, QString *error);
    bool selectWorkspaceGroup(bool remote);
    std::function<ModbusConfig()> activeModbusConfig;
    bool remoteGroupSelected() const { return !m_localPages.isEmpty(); }
    bool hasLocalCommands() const { return m_hasLocalCommands; }
    QJsonArray localCommands() const { return m_localCommands; }
private:
    QJsonObject pageState() const;
    void loadPageState(const QJsonObject &state);
    QJsonObject m_localPages;
    QJsonArray m_localCommands;
    bool m_hasLocalCommands = false;
    QComboBox *m_groupBox = nullptr;
public:

    // 往当前页面加一个控件。type 是控件的类型名("waveform" / "button" / "value")，
    // cells 是想放的格子，空的就自动找空位
    Tile *addTile(const QString &type, QRect cells = {});
    void addPage(const QString &name = {});
    // 在工作台的视频播放器里播放文件区里的视频(侧边栏文件区双击)：先找当前页，没有再找其他页并切过去。
    // 工作台上没有视频播放器返回 false
    bool playVideoFile(const QString &fileId);

    // ---- 编程式工作台与控件操控接口（供 AI 助手等使用，非阻塞不弹窗）----
    int pageCount() const;
    int currentPageIndex() const;
    QString pageName(int index) const;
    bool switchToPage(int index);
    bool renamePageTo(int index, const QString &name, QString *error = nullptr);
    bool closePageAt(int index, QString *error = nullptr);
    bool setPageScreen(int index, bool screen, QString *error = nullptr);
    bool addPageFromTemplateName(const QString &templateName, QString *error = nullptr);
    QJsonObject inspectLayout() const;
    Tile *addTileOnPage(int pageIndex, const QString &type, const QString &title, QRect cells,
                        const QJsonObject &settings, QString *error = nullptr);
    bool syncSliderAt(int page, int tile, const QString &type, double value);
    QRect syncTilePosition(int pageIndex, int tileIndex, const QRect &cells);
    bool moveTileAt(int pageIndex, int tileIndex, QRect cells, QString *error = nullptr);
    bool arrangePageTiles(int pageIndex, const QList<QPair<int, QRect>> &placements, QString *error = nullptr);
    bool arrangePagePreset(int pageIndex, const QString &preset, QString *error = nullptr);
    bool updateTileAt(int pageIndex, int tileIndex, const QString &newTitle, const QJsonObject &settingsPatch,
                      bool mergeSettings, QString *error = nullptr);
    bool removeTileAt(int pageIndex, int tileIndex, QString *error = nullptr);
    // 代替用户操作控件(滑条设值、按按钮、拨开关、选下拉项)，发的命令跟手动操作一样(见 Tile::operate)。
    // 布局锁定时也能操作：锁定只限制改布局
    bool operateTileAt(int pageIndex, int tileIndex, const QJsonValue &value, QString *error = nullptr);
    bool undoLayout();
    bool redoLayout();
    // 示例页面(assets/templates/*.json，编进程序资源)：{"name": "示波器", "description": "...", "tiles": [...]}，
    // tiles 跟布局文件里一页的写法一样。按文件名排好
    static QList<QJsonObject> pageTemplates();
    // 用户自己保存的模板(带 "custom": true 和 "file")在前，程序自带的在后
    static QList<QJsonObject> allPageTemplates();
    // 把一页(-1 = 当前页)存成模板：控件、位置、设置都存，独立窗口的屏幕位置不存。
    // 已有同名的自定义模板就覆盖。控件的设置原样保存，布局锁定时也能存
    bool savePageAsTemplate(int pageIndex, const QString &name, const QString &description, QString *error = nullptr);
    bool removeCustomTemplate(const QString &name, QString *error = nullptr);
    // 按模板新建一页，摆好控件。布局锁着时不做
    void addPageFromTemplate(const QJsonObject &pageTemplate);

    // 保存 / 恢复所有页面和控件(JSON)
    QJsonObject saveLayout() const;
    void restoreChannelSettings(const QJsonObject &layout);
    void restoreLayout(const QJsonObject &layout, bool restoreChannels = true);
    void resetToDefault();  // 一个页面，放一个显示全部通道的波形图和一个命令行

    // 命令行只在工作台上(命令行控件)：有没有、现在看不看得见，以及"给我看命令行"
    bool hasConsoleTile() const;
    bool isConsoleVisible() const;
    void revealConsole();  // 跳到有命令行控件的那一页；哪页都没有就在当前页放一个
    void setLayoutLocked(bool locked);
    bool isLayoutLocked() const { return m_layoutLocked; }
    QAction *tileCatalogAction() const { return m_catalogAction; }
    // 所有波形图共用的横轴，导出 CSV 时读测量游标的位置
    TimeWindow *timeWindow() const { return m_window; }
    // 通道方案(设备发 #ID 代号时按代号记通道名)：跟布局一起存
    ChannelProfiles *channelProfiles() const { return m_profiles.get(); }
    // 通道列表右键「添加到波形」的子菜单：列出当前页面的每个波形控件。
    // 子菜单打开时每个波形中间显示编号，鼠标指着哪一项哪个控件就亮边框；选了就把 channels 加进去
    void fillWaveformMenu(QMenu *menu, const QList<int> &channels);

    // 侧边栏的命令行：「命令行」控件照着它显示。恢复布局之前设好，不然布局里的命令行控件建不出来
    void setConsole(ConsolePanel *console);
    // 侧边栏「指令」里的指令：滑条可以绑定其中一条，把值填进去发
    void setCommandStore(CommandStore *commands) { m_commands = commands; }
    void setAutomationStore(Automation::AutomationStore *automation) { m_automation = automation; }
    void setProfileStore(const Automation::ProfileStore *profiles) { m_automationProfiles = profiles; }  // 输入框提示变量属于哪个方案
    void setFrameLog(FrameLog *log) { m_frameLog = log; }  // 「协议帧」控件看的
    // 流程开始 / 结束(主窗口调)：name 是正在运行的流程名，结束时为空。插件控件据此通知插件
    void setRunningFlow(const QString &name);
    void setRunningFlowId(const QString &id);  // 按钮、开关控件收：绑定的流程是否正在运行
    // 「流程状态」控件收：当前位置、运行结束的结果、「在等什么」从哪取
    void setFlowPath(const QString &path);
    void setFlowResult(const QString &flowId, const QString &text, bool success);
    void setProfileName(const QString &name);  // 当前自动化方案名(「流程状态」的名称标签)
    void setFlowMonitorSource(std::function<QString()> source) { m_flowMonitor = std::move(source); }
    void setFileStore(FileStore *files) { m_files = files; }  // 插件控件读取、保存文件区的文件
    void setPlugins(PluginManager *plugins) { m_plugins = plugins; }  // 插件做的控件(控件库「插件」分类)
    void setConnectionState(bool connected, bool connecting, const QString &description);

    // 收起成左边一条窄边(只剩一个 »)，侧边栏铺满窗口。主窗口收到 collapsedChanged 重新分宽度
    void setCollapsed(bool collapsed);
    bool isCollapsed() const;

    // 全屏显示当前页面(主窗口负责全屏、藏起顶栏和侧边栏)：这里藏起工作台的标题栏和时间轴，页面占满屏幕
    void setPresenting(bool presenting);
    bool isPresenting() const { return m_presenting; }

    // 标题栏最右边放一个别人给的控件(主窗口放"展开侧边栏"的 «)
    void addHeaderWidget(QWidget *widget);

signals:
    void workspaceGroupChanged(bool remote);
    void imageReceived(int id, const QImage &image);
    void commandRequested(const QByteArray &data);  // 按钮控件要发的命令，交给主窗口发出去
    void flowRequested(const QString &flowId);
    // 文件管理器控件进了一个在线文件夹：主窗口让文件区实时读一下
    void remoteFolderOpened(const QString &folder);
    // 文件管理器控件里点了在线文件的保存到本机 / 释放本机副本 / 上传回云端：主窗口交给文件区
    void fileSaveRequested(const QString &fileId);
    void fileReleaseRequested(const QString &fileId);
    void fileUploadBackRequested(const QString &fileId);
    // 文件管理器控件顶上的添加文件 / 添加文件夹 / 关联本机文件夹 / 在线位置：主窗口交给文件区去做
    void fileAddRequested(const QString &folder);
    void fileAddFolderRequested(const QString &folder);
    void fileLinkFolderRequested(const QString &parent);
    void remoteLocationsRequested(const QString &folder);
    void checksumFilesRequested(const QStringList &fileIds);
    void checksumFolderRequested(const QString &folder);
    void checksumDataRequested(const QString &text);  // 串口助手里选中的数据、协议帧控件里的一帧
    void collapsedChanged(bool collapsed);
    void pageChanged();  // 切换了页面
    void presentRequested(bool on);  // 右键「全屏显示这一页」/「退出全屏」，主窗口去做
    void connectionStateChanged(const QJsonObject &state);
    // 设备发来的文字行、原始字节：主窗口发，插件控件收(见 PluginTile)
    void sliderEdited(int page, int tile, const QString &type, double value);
    void manualCommandSent(const QByteArray &data, const ModbusConfig *modbus = nullptr);
    void staticValueReceived(const QString &name, float value);
    void deviceTextReceived(const QString &line);
    void deviceBytesReceived(const QByteArray &data);
    // 插件控件(第 3 版)要停止流程、显示提示、写日志：主窗口去做
    void flowStopRequested();
    void pluginMessage(const QString &text, bool error);
    void pluginLog(const QString &tileTitle, const QString &text);
    void runningFlowChanged(const QString &name);  // 插件控件收(见 setRunningFlow)
    void runningFlowIdChanged(const QString &id);
    void flowPathChanged(const QString &path);
    void profileNameChanged(const QString &name);
    void flowResultChanged(const QString &flowId, const QString &text, bool success);
    // 按钮「运行中再次点击」、开关「关闭时停止流程」：停止编号为 flowId 的流程(空 = 正在运行的任意流程)
    void flowStopByIdRequested(const QString &flowId);

protected:
    // Shift + 滚轮：不管鼠标在哪个控件上，都是上下滚动页面(控件自己的滚轮是缩放时间轴、纵轴这些)
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Tile *createTile(const QString &type);
    bool isOpenTile(const Tile *tile) const;  // 工厂：按类型名造出对应的控件
    TileCanvas *canvasAt(int index) const;
    QString m_runningFlowId;
    QString m_flowPath;
    QString m_profileName;
    const Automation::ProfileStore *m_automationProfiles = nullptr;
    QString m_flowResultId, m_flowResultText;
    bool m_flowResultSuccess = false;
    std::function<QString()> m_flowMonitor;
    TileCanvas *canvasOf(const Tile *tile) const;  // 控件属于哪一页(在独立窗口里的也算)；已关闭的返回空
    void playInVideoTile(FileBrowserTile *browser, const QString &fileId);
    VideoTile *findVideoTile(TileCanvas *preferred);
    TileCanvas *currentCanvas() const;

    void removeTile(Tile *tile);
    void fillPage(TileCanvas *canvas, const QString &type);
    // 在当前页面按 JSON 摆控件(恢复布局、模板都用)。scale：老版本布局的格子换算成现在的
    // renameDefaults：版本 6 之前的布局，还是默认名字的「命令行 1」「波形 1」改成「终端 1」「示波器 1」
    void addTilesFromJson(const QJsonArray &tiles, const QSize &scale = QSize(1, 1), bool renameDefaults = false);
    QMenu *templateMenu();  // 「从模板新建页面」子菜单(工作台菜单、空白页面上的按钮共用)，每次打开时重新列出
    void fillTemplateMenu();
    void showSaveTemplateDialog();  // 「将当前页面保存为模板…」
    QMenu *m_templateMenu = nullptr;  // 空页面上的快捷按钮：放一个占满页面的控件
    void removeAllPages();
    void closePage(int index);
    void updateCloseButtons();  // 只剩一页时藏起 ✕
    void renamePage(int index);
    QList<QAction *> fillQuickMenu(QMenu *menu, QAction *before = nullptr, TileCanvas *canvas = nullptr, const QPoint &pos = {});
    QList<QAction *> m_quickActions;
    void showTileCatalog(TileCanvas *canvas = nullptr, const QPoint &pos = {});
    void showContextMenu(TileCanvas *canvas, const QPoint &pos);
    void syncWindowBox();
    void editFrameInterval();       // 「Δt」按钮：填每帧间隔
    void refreshIntervalLabels();   // 「Δt」按钮上的字、对不上时发光(每秒刷新一次)
    QString intervalToolTip() const;  // 「Δt」的悬停提示：只写实测间隔，提示开着时定时刷新

    ChannelStore *m_store;
    FunctionManager *m_functions;
    bool m_replacingFunctions = false;  // function 整套换定义时，通道编号不用跟着挪
    void forEachTile(const std::function<void(Tile *)> &visit);
    ConsolePanel *m_console = nullptr;
    QJsonObject m_connectionState{
        {QStringLiteral("connected"), false},
        {QStringLiteral("connecting"), false},
        {QStringLiteral("description"), QString()},
    };
    CommandStore *m_commands = nullptr;
    Automation::AutomationStore *m_automation = nullptr;
    FrameLog *m_frameLog = nullptr;
    FileStore *m_files = nullptr;
    QString m_runningFlow;
    PluginManager *m_plugins = nullptr;
    TimeWindow *m_window;
    FrameRateMeter *m_rateMeter;
    QTabBar *m_tabBar;        // 页面标签，在标题栏那一行
    QStackedWidget *m_stack;  // 页面内容，跟标签一一对应
    QComboBox *m_windowBox;
    GlowButton *m_intervalButton = nullptr;  // 「Δt 100 µs」，跟实测对不上时发光
    QHBoxLayout *m_header = nullptr;  // 标题栏那一行
    QWidget *m_body = nullptr;   // 平时显示的标题栏、页面、时间轴
    QWidget *m_headerBar = nullptr;  // 标题栏那一行(全屏时藏起来)
    QWidget *m_timeline = nullptr;   // 底部时间轴(全屏时藏起来)
    QLabel *m_presentHint = nullptr; // 全屏刚打开时上面浮出「按 Esc 退出全屏」
    bool m_presenting = false;
    QWidget *m_strip = nullptr;  // 收起后的窄边

    QHash<QString, int> m_counters;  // 每种控件已经建了几个，新控件的标题编号用
    int m_nextPageNumber = 1;
    bool m_layoutLocked = false;
    QPushButton *m_addButton = nullptr;  // 「工作台 ▾」
    QAction *m_lockAction = nullptr;     // 它菜单最下面的「锁定布局」(可以打勾)
    QAction *m_catalogAction = nullptr;
    QAction *m_clearAction = nullptr;
    QAction *m_saveTemplateAction = nullptr;
    QAction *m_undoAction = nullptr;     // 「工作台」菜单里的撤销 / 重做(也有快捷键)
    QAction *m_redoAction = nullptr;    // 它菜单里的「清空数据」(锁定时也能用)
    QList<QWidget *> m_addButtons;
    QUndoGroup *m_undoGroup = nullptr;
    QUndoStack *m_layoutHistory = nullptr;
    QToolButton *m_closeNotice = nullptr;
    QTimer *m_noticeTimer = nullptr;
    std::unique_ptr<ChannelProfiles> m_profiles = std::make_unique<ChannelProfiles>();
};
