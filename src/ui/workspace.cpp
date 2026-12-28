#include "ui/workspace.h"
#include "comm/remotevelixsource.h"
#include <QCryptographicHash>
#include <QToolTip>
#include <memory>
#include "ui/undoshortcuts.h"

#include <QStandardPaths>
#include "data/filestore.h"
#include "data/pagetemplatestore.h"
#include "ui/tilecatalogdialog.h"
#include "ui/tileusage.h"
#include "ui/pageclosecommand.h"
#include <QPointer>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QUndoGroup>
#include <QUndoStack>
#include <QTimer>
#include <QCursor>

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QRegularExpression>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QWheelEvent>
#include <QScrollBar>
#include <QApplication>

#include "data/commandstore.h"
#include <QSignalBlocker>
#include <QTabBar>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>

#include "data/channelstore.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/frameratemeter.h"
#include "data/framelog.h"
#include "data/frametime.h"
#include "data/timewindow.h"
#include "ui/buttontile.h"
#include "ui/consolepanel.h"
#include "ui/unsupportedtile.h"
#include "ui/imagetile.h"
#include "ui/contourtile.h"
#include "ui/bodetile.h"
#include "ui/consoletile.h"
#include "ui/serialassistanttile.h"
#include "ui/enumtile.h"
#include "ui/indicatortile.h"
#include "ui/statictile.h"
#include "ui/numbertile.h"
#include "ui/flowstatustile.h"
#include "ui/arraytile.h"
#include "ui/barstile.h"
#include "ui/feedtile.h"
#include "ui/gaugetile.h"
#include "ui/rotortile.h"
#include "ui/plugintile.h"
#include "ui/pluginmanager.h"
#include "velix/velixplugin.h"
#include "ui/heatmaptile.h"
#include "ui/particletile.h"
#include "ui/attitudetile.h"
#include "ui/xytile.h"
#include "ui/trajectorytile.h"
#include "ui/overlayscrollbar.h"
#include "ui/slidertile.h"
#include "ui/frameinspectortile.h"
#include "ui/waterfalltile.h"
#include "ui/joysticktile.h"
#include "ui/parametertile.h"
#include "comm/modbussource.h"
#include "ui/knobtile.h"
#include "ui/selecttile.h"
#include "ui/switchtile.h"
#include "ui/tilecanvas.h"
#include "ui/videotile.h"
#include "ui/filebrowsertile.h"
#include "ui/timelinebar.h"
#include "ui/valuetile.h"
#include "ui/waveformtile.h"
#include "ui/waveformview.h"
#include "ui/glowbutton.h"
#include "ui/theme.h"
#include "ui/helptext.h"

namespace {

// 能添加的控件：类型名和菜单里显示的名字。加一种新控件，在这里加一行，再在 createTile 里加一个分支
struct TileKind
{
    const char *type;
    const char *label;
    const char *category;
    const char *description;
};

const TileKind kTileKinds[] = {
    {"bode", QT_TRANSLATE_NOOP("Workspace", "传递函数 / 伯德图"), QT_TRANSLATE_NOOP("Workspace", "信号与分析"), QT_TRANSLATE_NOOP("Workspace", "输入传递函数或选择已有输入 / 输出通道，查看频响、相干度并与模型比较。")},
    {"waveform", QT_TRANSLATE_NOOP("Workspace", "示波器"), QT_TRANSLATE_NOOP("Workspace", "信号与分析"), QT_TRANSLATE_NOOP("Workspace", "查看时域波形，带测量游标、自动测量和触发；右键「频域分析」里有 FFT 频谱、谐波表、谐波分解重构。")},
    {"button", QT_TRANSLATE_NOOP("Workspace", "按钮"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "发送命令或运行流程，支持按下与松开分别触发。")},
    {"switch", QT_TRANSLATE_NOOP("Workspace", "开关"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "在开关两种状态间切换，分别发送设备命令。")},
    {"select", QT_TRANSLATE_NOOP("Workspace", "模式选择"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "在多个工作模式之间选择，并发送对应命令。")},
    {"slider", QT_TRANSLATE_NOOP("Workspace", "滑条"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "拖动调节数值，选择拖动发送、松开发送或两者都发送。")},
    {"knob", QT_TRANSLATE_NOOP("Workspace", "旋钮"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "用旋钮调节参数，支持连续变化和松开触发。")},
    {"joystick", QT_TRANSLATE_NOOP("Workspace", "摇杆"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "通过二维摇杆发送 X/Y 指令，支持死区和回中。")},
    {"number", QT_TRANSLATE_NOOP("Workspace", "输入框"), QT_TRANSLATE_NOOP("Workspace", "控制与输入"), QT_TRANSLATE_NOOP("Workspace", "输入数字或文字(如固件标签)，修改共享变量，也可以同时发送参数。")},
    {"flowstatus", QT_TRANSLATE_NOOP("Workspace", "流程状态"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "显示自动化流程的运行状态、当前步骤和上次结果，可运行或停止流程。")},
    {"static", QT_TRANSLATE_NOOP("Workspace", "静态通道"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "列出设备通过 #VAL 发送的静态通道：模式、故障码等仅在变化时发送的值，可映射为文本，变化时闪烁提示。")},
    {"indicator", QT_TRANSLATE_NOOP("Workspace", "状态灯"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "根据通道或变量状态显示指示灯。")},
    {"value", QT_TRANSLATE_NOOP("Workspace", "数值显示"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "醒目显示实时通道数值和单位。")},
    {"gauge", QT_TRANSLATE_NOOP("Workspace", "仪表"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "用仪表指针直观显示速度、电压等实时数值。")},
    {"bars", QT_TRANSLATE_NOOP("Workspace", "柱状图"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "以柱状图比较多个通道的实时数值。")},
    {"heatmap", QT_TRANSLATE_NOOP("Workspace", "热力图"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "用颜色展示多路数据随时间的变化。")},
    {"array", QT_TRANSLATE_NOOP("Workspace", "阵列图"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "按行列排列通道，用颜色呈现传感器阵列。")},
    {"rotor", QT_TRANSLATE_NOOP("Workspace", "转子角度"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "2D 转子截面：实测角和最多 3 路估计角各一根指针，看估计角追不追得上实际角，带 d / q 轴和误差。")},
    {"attitude", QT_TRANSLATE_NOOP("Workspace", "3D 姿态"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "将横滚、俯仰和航向映射到三维姿态模型。")},
    {"image", QT_TRANSLATE_NOOP("Workspace", "实时图像"), QT_TRANSLATE_NOOP("Workspace", "可视化"), QT_TRANSLATE_NOOP("Workspace", "显示设备传入的实时图像帧。")},
    {"xy", QT_TRANSLATE_NOOP("Workspace", "XY 散点"), QT_TRANSLATE_NOOP("Workspace", "信号与分析"), QT_TRANSLATE_NOOP("Workspace", "将两路通道映射到 X/Y 轴，观察轨迹和李萨如图。")},
    {"trajectory", QT_TRANSLATE_NOOP("Workspace", "3D 轨迹"), QT_TRANSLATE_NOOP("Workspace", "信号与分析"), QT_TRANSLATE_NOOP("Workspace", "将通道值与时间组合成可旋转的三维轨迹。")},
    {"enum", QT_TRANSLATE_NOOP("Workspace", "枚举显示"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "把数值映射为可读的状态名称。")},
    {"params", QT_TRANSLATE_NOOP("Workspace", "参数表"), QT_TRANSLATE_NOOP("Workspace", "数值与状态"), QT_TRANSLATE_NOOP("Workspace", "以表格查看和编辑多路参数。")},
    {"waterfall", QT_TRANSLATE_NOOP("Workspace", "频谱瀑布图"), QT_TRANSLATE_NOOP("Workspace", "信号与分析"), QT_TRANSLATE_NOOP("Workspace", "查看频谱随时间的变化，定位谐波和频率漂移。如需查看某一段的频谱，可使用示波器右键「频域分析」。")},
    {"console", QT_TRANSLATE_NOOP("Workspace", "终端"), QT_TRANSLATE_NOOP("Workspace", "日志与协议"), QT_TRANSLATE_NOOP("Workspace", "真实终端体验：无独立输入框，直接在屏幕内输入并实时发送按键，支持 ANSI 颜色、Tab 补全、方向键、Ctrl+C 与全屏程序(vim/top)；右键可复制粘贴、清屏、发送指令和文件。")},
    {"serial", QT_TRANSLATE_NOOP("Workspace", "串口助手"), QT_TRANSLATE_NOOP("Workspace", "日志与协议"), QT_TRANSLATE_NOOP("Workspace", "传统串口调试助手：上方接收区可切换文本 / 十六进制、显示时间戳和收发计数，下方发送区支持十六进制发送、定时发送、指令和文件。")},
    {"frames", QT_TRANSLATE_NOOP("Workspace", "协议帧"), QT_TRANSLATE_NOOP("Workspace", "日志与协议"), QT_TRANSLATE_NOOP("Workspace", "检查协议帧、原始十六进制、解析值和异常原因。")},
    {"filebrowser", QT_TRANSLATE_NOOP("Workspace", "文件管理器"), QT_TRANSLATE_NOOP("Workspace", "媒体"), QT_TRANSLATE_NOOP("Workspace", "以方格(带缩略图)或列表浏览文件区的文件和文件夹，可搜索、只看收藏；双击视频在视频播放器控件中播放。")},
    {"video", QT_TRANSLATE_NOOP("Workspace", "视频播放器"), QT_TRANSLATE_NOOP("Workspace", "媒体"), QT_TRANSLATE_NOOP("Workspace", "播放文件区、本机或在线视频，对照设备运行录像；支持逐帧、倍速、镜像和截图。")},
    // 「实验」：展示、演示性质的控件，调试时一般用不上，放在控件库最后一类，不跟常用的混在一起
    {"particles", QT_TRANSLATE_NOOP("Workspace", "粒子流"), QT_TRANSLATE_NOOP("Workspace", "实验"), QT_TRANSLATE_NOOP("Workspace", "通过粒子流动展现实时通道变化。")},
    {"imagecontour", QT_TRANSLATE_NOOP("Workspace", "图像轮廓曲线"), QT_TRANSLATE_NOOP("Workspace", "实验"), QT_TRANSLATE_NOOP("Workspace", "提取图像轮廓，展示 XY 轮廓及 X/Y 随时间的曲线。")},
    {"feed", QT_TRANSLATE_NOOP("Workspace", "事件流"), QT_TRANSLATE_NOOP("Workspace", "实验"), QT_TRANSLATE_NOOP("Workspace", "终端记录的大屏版：一行一条，带序号和分类标签。平时用终端就够了。")},
};

// 2：网格从 12 列 × 40 像素改成 24 列 × 15 像素，格子数是原来的 2 倍。读 1 的布局时乘 2
// 4：命令行从侧边栏拿掉，只有工作台上的命令行控件。读 3 及以前的布局时，一个命令行控件都没有就补一个
// 5：虚拟通道并进 function，只写 "functions"。读 4 及以前的布局时 "virtualChannels" 转成一路输出的 function
// 6：命令行改叫「终端」、波形改叫「示波器」。读 5 及以前的布局时，还是默认名字的控件标题跟着改
// 7：终端底下的按钮去掉(功能移到右键菜单)；短暂存在过的「发送」控件(type send)读成串口助手
constexpr int kLayoutVersion = 7;
constexpr int kStripWidth = 32;  // 收起后窄边的宽度，跟侧边栏的一样

// "显示 N 点"下拉框里的预设值：超过缓冲区大小的不列(默认存 20 万帧，「设置」→「数据」里能改大)
constexpr int kWindowPresets[] = {1000, 5000, 20000, 100000, 200000, 500000, 1000000, 2000000, 5000000, 10000000};

QString timingKey(TimeWindow::Timing timing)
{
    if (timing == TimeWindow::Timing::Measured) return QStringLiteral("measured");
    if (timing == TimeWindow::Timing::Received) return QStringLiteral("received");
    return QStringLiteral("manual");
}

std::optional<TimeWindow::Timing> timingFromKey(const QString &key)
{
    if (key == QLatin1String("measured")) return TimeWindow::Timing::Measured;
    if (key == QLatin1String("received")) return TimeWindow::Timing::Received;
    if (key == QLatin1String("manual")) return TimeWindow::Timing::Manual;
    return std::nullopt;
}

} // namespace

Workspace::Workspace(ChannelStore *store, FunctionManager *functions, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_functions(functions)
    , m_window(new TimeWindow(store, this))
    , m_rateMeter(new FrameRateMeter(store, this))
    , m_tabBar(new QTabBar(this))
    , m_stack(new QStackedWidget(this))
    , m_windowBox(new QComboBox(this))
{
    // function 的通道删了 / 插了：所有页面上记着通道编号的控件跟着挪(整套换定义时不挪，放回去编号不变)
    connect(store, &ChannelStore::virtualChannelRemoved, this, [this](int index) {
        if (!m_replacingFunctions)
            forEachTile([index](Tile *tile) { tile->channelRemoved(index); });
    });
    connect(store, &ChannelStore::virtualChannelInserted, this, [this](int index) {
        if (!m_replacingFunctions)
            forEachTile([index](Tile *tile) { tile->channelInserted(index); });
    });
    if (functions) {
        connect(functions, &FunctionManager::definitionsReplacing, this, [this] { m_replacingFunctions = true; });
        connect(functions, &FunctionManager::definitionsReplaced, this, [this] { m_replacingFunctions = false; });
    }

    // Shift + 滚轮滚动页面：装在整个程序上，滚轮事件先到这里，还没交给控件(控件会拿去缩放)
    qApp->installEventFilter(this);

    m_undoGroup = new QUndoGroup(this);
    m_layoutHistory = new QUndoStack(this);
    m_layoutHistory->setUndoLimit(100);
    m_undoGroup->addStack(m_layoutHistory);
    m_undoGroup->setActiveStack(m_layoutHistory);
    connect(m_layoutHistory, &QUndoStack::indexChanged, this, &Workspace::pageChanged);
    auto *undo = m_undoGroup->createUndoAction(this, tr("撤销"));
    auto *redo = m_undoGroup->createRedoAction(this, tr("重做"));
    undo->setShortcuts(QKeySequence::keyBindings(QKeySequence::Undo));
    redo->setShortcuts(redoShortcuts());  // Ctrl+Y 和 Ctrl+Shift+Z 都能重做
    for (auto *action : {undo, redo}) {
        action->setShortcutContext(Qt::WindowShortcut);
        addAction(action);
    }
    // 撤销 / 重做不在标题栏常驻(标题栏要宽松)：放在「工作台」菜单里，平时用快捷键(⌘Z / Ctrl+Z)
    m_undoAction = undo;
    m_redoAction = redo;
    m_closeNotice = new QToolButton(this);
    m_closeNotice->setText(tr("已关闭控件 · 撤销"));
    m_closeNotice->hide();
    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    connect(m_noticeTimer, &QTimer::timeout, m_closeNotice, &QWidget::hide);
    connect(m_closeNotice, &QToolButton::clicked, this, [this] {
        if (!m_layoutLocked) m_undoGroup->undo();
        m_closeNotice->hide();
    });
    connect(m_undoGroup, &QUndoGroup::indexChanged, m_closeNotice, &QWidget::hide);
    // 保留统一的工作台菜单，撤销入口与之并列。
    auto *addMenu = new QMenu(this);
    m_catalogAction = addMenu->addAction(tr("更多控件…"), this, [this] { showTileCatalog(); });
    m_catalogAction->setObjectName(QStringLiteral("addTileCatalog"));
    m_catalogAction->setToolTip(tr("打开控件库，按分类浏览、搜索和预览控件"));
    m_catalogAction->setAutoRepeat(false);
    m_catalogAction->setShortcutVisibleInContextMenu(true);
    connect(addMenu, &QMenu::aboutToShow, this, [this, addMenu] {
        for (auto *action : std::as_const(m_quickActions)) delete action;
        m_quickActions = fillQuickMenu(addMenu, m_catalogAction);
    });
    // 只有一页时标签栏(连同右边的「＋」)是藏起来的，新建页面放在这里也能找到
    addMenu->addSeparator();
    addMenu->addAction(tr("新建页面"), this, [this] { addPage(); });
    addMenu->addMenu(templateMenu());
    m_saveTemplateAction = addMenu->addAction(tr("将当前页面保存为模板…"), this, &Workspace::showSaveTemplateDialog);
    m_saveTemplateAction->setToolTip(tr("把这一页的控件和设置保存为模板，以后可以用它新建同样的页面"));
    // 撤销 / 重做工作台布局编辑(添加、关闭、移动、缩放控件及关闭页面)。能不能点由 QUndoGroup 自己管
    addMenu->addSeparator();
    addMenu->addAction(m_undoAction);
    addMenu->addAction(m_redoAction);
    // 清空数据：用得少、又会删数据，放菜单里不容易误点。只清数据，跟布局无关，锁定时也能用
    addMenu->addSeparator();
    m_clearAction = addMenu->addAction(tr("清空数据"), store, &ChannelStore::clear);
    m_clearAction->setToolTip(tr("清空所有通道已经收到的数据(通道和布局都保留)"));
    // 锁定布局用得不多，不在标题栏常驻，放在这个菜单最下面(打勾 = 锁着)。
    // 锁定后「工作台」按钮照样能点开，只是上面添加的那些项变灰，在这里取消勾选就解锁
    addMenu->addSeparator();
    m_lockAction = addMenu->addAction(tr("锁定布局"));
    m_lockAction->setCheckable(true);
    m_lockAction->setToolTip(tr("锁定后不能添加、移动、缩放或关闭控件；按钮、滑条和示波器操作不受影响"));
    connect(m_lockAction, &QAction::toggled, this, &Workspace::setLayoutLocked);
    addMenu->setToolTipsVisible(true);
    auto *addButton = new QPushButton(tr("工作台"), this);
    addButton->setObjectName(QStringLiteral("addButton"));  // 样式表给它右边留出小箭头的位置
    addButton->setToolTip(tr("添加控件、新建页面、清空数据、锁定布局"));
    addButton->setMenu(addMenu);
    m_addButton = addButton;

    // 显示最近多少帧：可以在下拉框里选，也可以在示波器上用滚轮缩放，两边保持一致
    for (int frames : kWindowPresets) {
        if (frames <= store->capacity())
            m_windowBox->addItem(tr("%L1 点").arg(frames), frames);  // %L1：按本地习惯加千分位
    }
    // 按内容定宽：「100 ms」「200,000 点」都完整显示，不被截掉
    m_windowBox->setProperty("size", "small");
    m_windowBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    // 可以直接打字：「300 ms」「2s」按时间(要设了 Δt)，「5000」「5000 点」按点数。
    // NoInsert：打完回车不把打的字加成下拉列表里的新一项(列表只放预设)，由下面自己处理
    m_windowBox->setEditable(true);
    m_windowBox->setInsertPolicy(QComboBox::NoInsert);
    {
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (m_windowBox->font().pointSizeF() > 0)
            mono.setPointSizeF(m_windowBox->font().pointSizeF());
        m_windowBox->setFont(mono);
        if (m_windowBox->lineEdit())
            m_windowBox->lineEdit()->setFont(mono);
    }
    m_window->setSize(5000);
    syncWindowBox();
    // 从列表里选了一项(activated：用户点选的才算，程序改的不算)
    connect(m_windowBox, &QComboBox::activated, this, [this](int index) {
        m_window->setSize(m_windowBox->itemData(index).toLongLong());
    });
    // 打完字按回车或者点别处：认得出就用，认不出就恢复成原来的值
    connect(m_windowBox->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        QLineEdit *edit = m_windowBox->lineEdit();
        if (!edit->isModified())
            return;  // 没打过字(只是点进去又点出来)
        edit->setModified(false);
        qint64 frames = 0;
        if (FrameTime::parseWindow(edit->text(), m_window->frameIntervalUs(), &frames))
            m_window->setSize(qsizetype(frames));  // 超出范围的会被截到 10 点 ~ 缓冲区大小
        syncWindowBox();  // 按实际用上的值重新写一遍(换算、截过的)
    });
    connect(m_window, &TimeWindow::changed, this, &Workspace::syncWindowBox);

    // 每帧间隔 Δt：设了以后横轴、游标读数、导出的 CSV 都按时间显示。旁边是上位机实测的间隔，填错了一眼能看出来
    m_intervalButton = new GlowButton(this);
    m_intervalButton->setProperty("size", "small");  // 放在底部时间轴上，跟「暂停」一样小
    connect(m_intervalButton, &QPushButton::clicked, this, &Workspace::editFrameInterval);
    m_intervalButton->setToolTipProvider([this] { return intervalToolTip(); });
    connect(m_window, &TimeWindow::changed, this, &Workspace::refreshIntervalLabels);
    // 短采集可能在首次定时刷新前就暂停或断开。
    connect(m_rateMeter, &FrameRateMeter::firstRateAvailable, m_window, &TimeWindow::updateMeasuredRate);
    auto *measureTimer = new QTimer(this);  // 实测帧率一直在变，每秒刷一次就够
    connect(measureTimer, &QTimer::timeout, this, [this] {
        if (m_rateMeter->isReceiving())
            m_window->updateMeasuredRate(m_rateMeter->rate());
        refreshIntervalLabels();
    });
    measureTimer->start(1000);
    refreshIntervalLabels();


    // 页面标签放在标题栏同一行(省一整行高度)：标签栏 m_tabBar 管标签，m_stack 管页面内容，
    // 两边按同样的顺序一一对应。QTabWidget 本来就是这两样拼起来的，拆开才能把标签栏放进标题栏。
    // ＋ 新建空白页面，双击标签改名，✕ 关闭，拖动换顺序
    auto *addPageButton = new QToolButton(this);
    m_addButtons.append(addPageButton);
    addPageButton->setObjectName(QStringLiteral("addPageButton"));
    addPageButton->setAutoRaise(true);
    Theme::setButtonIcon(addPageButton, QStringLiteral("plus"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
    addPageButton->setToolTip(tr("新建空白页面"));
    connect(addPageButton, &QToolButton::clicked, this, [this] { addPage(); });
    m_tabBar->setTabsClosable(true);
    m_tabBar->setAutoHide(true);   // 只有一页时不显示标签，多于一页才出来
    m_tabBar->setMovable(true);
    m_tabBar->setExpanding(false);  // 标签按文字宽度，不撑满
    m_tabBar->setFocusPolicy(Qt::StrongFocus);
    m_stack->setFocusPolicy(Qt::StrongFocus);
    m_tabBar->setUsesScrollButtons(true);  // 页面多了放不下时两边出箭头
    m_tabBar->setElideMode(Qt::ElideRight);
    connect(m_tabBar, &QTabBar::currentChanged, m_stack, &QStackedWidget::setCurrentIndex);
    connect(m_tabBar, &QTabBar::currentChanged, this, &Workspace::pageChanged);  // 主窗口看命令行是不是看得见了
    connect(m_tabBar, &QTabBar::currentChanged, this, [this] {
        m_closeNotice->hide();
        m_undoGroup->setActiveStack(!m_layoutLocked ? m_layoutHistory : nullptr);
    });
    connect(m_tabBar, &QTabBar::tabMoved, this, [this](int from, int to) {
        // 拖动标签换了顺序：页面内容也跟着挪，保持一一对应
        QWidget *page = m_stack->widget(from);
        m_stack->removeWidget(page);
        m_stack->insertWidget(to, page);
        m_stack->setCurrentIndex(m_tabBar->currentIndex());
    });
    connect(m_tabBar, &QTabBar::tabCloseRequested, this, &Workspace::closePage);
    connect(m_tabBar, &QTabBar::tabBarDoubleClicked, this, &Workspace::renamePage);

    // 标题左边的 «：收起工作台，侧边栏铺满窗口(比如只用流程、指令的时候)
    auto *collapse = new QToolButton(this);
    collapse->setObjectName(QStringLiteral("sidebarToggle"));  // 跟侧边栏的 » « 一个样子
    collapse->setAutoRaise(true);
    Theme::setButtonIcon(collapse, QStringLiteral("chevrons-left"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    collapse->setToolTip(tr("收起工作台，侧边栏占满整个窗口"));
    connect(collapse, &QToolButton::clicked, this, [this] { setCollapsed(true); });

    auto *header = m_header = new QHBoxLayout;
    header->addWidget(collapse);
    header->addWidget(addButton);
    header->addSpacing(8);
    header->addWidget(m_tabBar);     // 页面标签：多了放不下时被压窄，两边出滚动箭头
    header->addWidget(addPageButton);  // ＋ 紧跟在最后一个标签后面
    header->addStretch();

    // 平时显示的全部东西放进 m_body，收起时整个藏起来，换成窄边
    m_body = new QWidget(this);
    auto *bodyLayout = new QVBoxLayout(m_body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(6);
    m_headerBar = new QWidget(m_body);
    header->setContentsMargins(0, 0, 0, 0);
    m_headerBar->setLayout(header);
    bodyLayout->addWidget(m_headerBar);
    bodyLayout->addWidget(m_stack, 1);
    bodyLayout->addWidget(m_closeNotice, 0, Qt::AlignLeft);
    // 底部时间轴，所有页面共用。窗口时长、「Δt」和暂停 / 继续都放在时间轴右侧
    auto *timeline = new TimelineBar(store, m_window, this);
    timeline->addWidget(m_windowBox);
    timeline->addWidget(m_intervalButton);
    bodyLayout->addWidget(timeline);
    m_timeline = timeline;

    m_presentHint = new QLabel(tr("全屏显示 · 按 Esc 退出"), this);
    m_presentHint->setObjectName(QStringLiteral("presentHint"));
    m_presentHint->hide();

    // 收起后的窄边：最上面一个 »
    m_strip = new QWidget(this);
    auto *expand = new QToolButton(m_strip);
    expand->setObjectName(QStringLiteral("sidebarToggle"));
    expand->setAutoRaise(true);
    Theme::setButtonIcon(expand, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    expand->setToolTip(tr("展开工作台(示波器、按钮、数值……)"));
    connect(expand, &QToolButton::clicked, this, [this] { setCollapsed(false); });
    auto *stripLayout = new QVBoxLayout(m_strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    stripLayout->addWidget(expand, 0, Qt::AlignHCenter);
    stripLayout->addStretch();
    m_strip->setFixedWidth(kStripWidth);
    m_strip->hide();

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_body, 1);
    layout->addWidget(m_strip);
    layout->addStretch();  // 跟侧边栏一起收起时工作台这块会变宽：窄边靠左，右边空着
}

// 关窗口时：子对象(页面、页面的撤销栈……)要等到 QWidget 的析构里才删，那时工作台自己已经析构了一半。
// 撤销栈删的时候会先 clear()，发 indexChanged，连着的 Workspace::pageChanged 就在半个对象上调用：
// Debug 版的 Qt 当场 abort(macOS 弹「意外退出」)，Release 版不报错但同样不安全。
// 先把所有子对象连到工作台的信号断掉，再让 Qt 删它们
Workspace::~Workspace()
{
    const QList<QObject *> children = findChildren<QObject *>();
    for (QObject *child : children)
        child->disconnect(this);
    m_layoutHistory->clear();
}

void Workspace::setPresenting(bool presenting)
{
    if (presenting == m_presenting)
        return;
    m_presenting = presenting;
    m_headerBar->setVisible(!presenting);
    m_timeline->setVisible(!presenting);
    m_closeNotice->hide();
    if (!presenting) {
        m_presentHint->hide();
        return;
    }
    // 上面正中浮出一句怎么退出，几秒后自己消失。等窗口变成全屏、宽度定了再摆
    QTimer::singleShot(200, m_presentHint, [this] {
        if (!m_presenting)
            return;
        m_presentHint->adjustSize();
        m_presentHint->move((width() - m_presentHint->width()) / 2, 16);
        m_presentHint->raise();
        m_presentHint->show();
    });
    QTimer::singleShot(2700, m_presentHint, &QWidget::hide);
}

void Workspace::setCollapsed(bool collapsed)
{
    if (collapsed == isCollapsed())
        return;
    m_body->setVisible(!collapsed);
    m_strip->setVisible(collapsed);
    // 收起时宽度固定成窄边那么宽，分隔条就只能给它这么多(跟侧边栏一样)
    setMinimumWidth(collapsed ? kStripWidth : 0);
    setMaximumWidth(collapsed ? kStripWidth : QWIDGETSIZE_MAX);
    emit collapsedChanged(collapsed);
}

void Workspace::setLayoutLocked(bool locked)
{
    m_layoutLocked = locked;
    m_closeNotice->hide();
    m_undoGroup->setActiveStack(!locked ? m_layoutHistory : nullptr);
    const QSignalBlocker blocker(m_lockAction);  // 只改勾选状态，不要再触发 toggled 绕回来
    m_lockAction->setChecked(locked);
    for (QWidget *button : std::as_const(m_addButtons))
        button->setEnabled(!locked);  // 标签栏旁边的「＋」新建页面
    // 「工作台」菜单：除了最后的「锁定布局」，其余各项锁定时都变灰
    for (QAction *action : m_addButton->menu()->actions()) {
        // 撤销 / 重做能不能点由 QUndoGroup 管(锁定时没有活动的撤销记录，自然是灰的)，这里不碰
        if (action != m_lockAction && action != m_clearAction && action != m_undoAction && action != m_redoAction
            && action != m_saveTemplateAction)  // 保存模板不改布局，锁定时也能用
            action->setEnabled(!locked);
    }
    m_addButton->setToolTip(locked ? tr("布局已锁定：在这个菜单最下面取消「锁定布局」就能解锁")
                                   : tr("添加控件、新建页面、清空数据、锁定布局"));
    m_tabBar->setMovable(!locked);
    for (int i = 0; i < m_stack->count(); ++i) {
        if (auto *canvas = canvasAt(i))
            canvas->setLayoutLocked(locked);
    }
    updateCloseButtons();
}

void Workspace::addHeaderWidget(QWidget *widget)
{
    m_header->addWidget(widget);
}

void Workspace::fillWaveformMenu(QMenu *menu, const QList<int> &channels)
{
    auto *canvas = currentCanvas();
    QList<QPointer<WaveformTile>> plots;
    if (canvas) {
        for (Tile *tile : canvas->tiles()) {
            if (auto *plot = qobject_cast<WaveformTile *>(tile))
                plots.append(plot);
        }
    }
    if (plots.isEmpty()) {
        menu->addAction(tr("当前页面没有示波器"))->setEnabled(false);
        return;
    }

    // 编号显示在每个波形中间；highlighted 是鼠标正指着的那个(-1 = 都不亮)
    auto showBadges = [plots](int highlighted) {
        for (int i = 0; i < plots.size(); ++i) {
            if (plots[i])
                plots[i]->setIdentifyBadge(QString::number(i + 1), i == highlighted);
        }
    };
    auto clearBadges = [plots] {
        for (const auto &plot : plots) {
            if (plot)
                plot->setIdentifyBadge(QString(), false);
        }
    };
    for (int i = 0; i < plots.size(); ++i) {
        // 后面写这个图在画哪些通道(控件名界面上看不到，写了没用)。
        // 通道名里的 & 在菜单里会被当成快捷键标记，写成 && 才原样显示
        const QString summary = plots[i]->channelSummary().replace(QLatin1Char('&'), QStringLiteral("&&"));
        QAction *action = menu->addAction(tr("%1 · %2").arg(i + 1).arg(summary));
        action->setData(i);
        connect(action, &QAction::triggered, this, [this, plot = plots[i], channels] {
            if (!plot)
                return;
            for (int channel : channels) {
                if (channel >= 0 && channel < m_store->count())
                    plot->view()->setChannelShown(channel, true);
            }
            // 加好了让它亮一下，看得出加到哪了
            plot->setIdentifyBadge(QString(), true);
            QTimer::singleShot(700, plot, [plot] {
                if (plot)
                    plot->setIdentifyBadge(QString(), false);
            });
        });
    }
    connect(menu, &QMenu::aboutToShow, this, [showBadges] { showBadges(-1); });
    connect(menu, &QMenu::hovered, this, [showBadges](QAction *action) {
        showBadges(action->data().isValid() ? action->data().toInt() : -1);
    });
    connect(menu, &QMenu::aboutToHide, this, clearBadges);
}

bool Workspace::isCollapsed() const
{
    return m_strip->isVisibleTo(this);
}


// ---------- 页面 ----------

void Workspace::addPage(const QString &name)
{
    if (m_layoutLocked)
        return;
    auto *canvas = new TileCanvas(nullptr, m_layoutHistory);
    connect(canvas, &TileCanvas::historyActivated, this, [this, canvas] {
        for (int i = 0; i < m_stack->count(); ++i)
            if (canvasAt(i) == canvas) { m_tabBar->setCurrentIndex(i); break; }
    });
    canvas->setContextMenuPolicy(Qt::CustomContextMenu);  // 右键时发信号，菜单由这里做
    connect(canvas, &QWidget::customContextMenuRequested, this, [this, canvas](const QPoint &pos) {
        showContextMenu(canvas, pos);
    });
    connect(canvas, &TileCanvas::blankDoubleClicked, canvas, [this, canvas](const QPoint &pos) {
        if (canvas == currentCanvas())
            showTileCatalog(canvas, pos);
    }, Qt::QueuedConnection);

    // 空页面：说明 + 快捷按钮，点一下放一个占满页面的命令行 / 波形
    auto *empty = new QWidget;
    auto *hint = new QLabel(tr("空白页面\n双击空白处打开控件库"), empty);
    hint->setAttribute(Qt::WA_TransparentForMouseEvents);
    hint->setProperty("role", "note");
    HelpText::attach(hint);
    hint->setAlignment(Qt::AlignCenter);
    auto *addConsole = new QPushButton(tr("添加终端"), empty);
    addConsole->setToolTip(tr("占满这一页的终端。几个终端控件同步显示同一块终端屏幕"));
    connect(addConsole, &QPushButton::clicked, this, [this, canvas] { fillPage(canvas, QStringLiteral("console")); });
    auto *addWaveform = new QPushButton(tr("添加示波器"), empty);
    addWaveform->setToolTip(tr("占满这一页的示波器"));
    connect(addWaveform, &QPushButton::clicked, this, [this, canvas] { fillPage(canvas, QStringLiteral("waveform")); });
    // 示例页面：不知道从哪下手时，挑一个摆好的(示波器、PID 调参、遥控……)
    auto *addTemplate = new QPushButton(tr("从模板…"), empty);
    addTemplate->setToolTip(tr("新建一页摆好控件的示例页面：示波器、PID 调参、遥控、协议调试……"));
    connect(addTemplate, &QPushButton::clicked, this, [this, addTemplate] {
        templateMenu()->exec(addTemplate->mapToGlobal(QPoint(0, addTemplate->height())));
    });
    auto *emptyButtons = new QHBoxLayout;
    emptyButtons->addStretch();
    emptyButtons->addWidget(addConsole);
    emptyButtons->addWidget(addWaveform);
    emptyButtons->addWidget(addTemplate);
    emptyButtons->addStretch();
    auto *emptyLayout = new QVBoxLayout(empty);
    emptyLayout->setSpacing(10);
    emptyLayout->addWidget(hint);
    emptyLayout->addLayout(emptyButtons);
    canvas->setEmptyWidget(empty);

    // 画布放进滚动区：控件多了可以往下滚
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);  // 画布宽度跟着滚动区走，高度由画布自己决定
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(canvas);
    // 滚动条放在工作台右边那条 12 像素的缝里(主窗口分隔条的宽度 / 右边距，见 MainWindow::setupCentralArea)，
    // 不占画布的宽度：控件多到超出一屏时，不会因为冒出滚动条被挤窄。滚动区删掉时它自己跟着删
    new OverlayScrollBar(scroll, 12);

    const QString pageName = name.isEmpty() ? tr("页面 %1").arg(m_nextPageNumber) : name;
    ++m_nextPageNumber;
    m_stack->addWidget(scroll);
    m_tabBar->setCurrentIndex(m_tabBar->addTab(pageName));
    updateCloseButtons();
}

bool Workspace::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::Wheel)
        return QWidget::eventFilter(watched, event);
    auto *wheel = static_cast<QWheelEvent *>(event);
    auto *target = qobject_cast<QWidget *>(watched);
    auto *scroll = qobject_cast<QScrollArea *>(m_stack->currentWidget());
    if (!(wheel->modifiers() & Qt::ShiftModifier) || !target || !scroll || !scroll->isAncestorOf(target))
        return QWidget::eventFilter(watched, event);
    // macOS 按住 Shift 时系统把上下滚轮换成了左右(y 是 0，x 有值)；Windows 照样是上下。两种都当上下用
    QScrollBar *bar = scroll->verticalScrollBar();
    const QPoint pixels = wheel->pixelDelta();
    const QPoint angle = wheel->angleDelta();
    int delta = 0;
    if (!pixels.isNull())  // 触控板：直接给了像素
        delta = pixels.y() != 0 ? pixels.y() : pixels.x();
    else  // 鼠标滚轮：一格(120)滚三行
        delta = (angle.y() != 0 ? angle.y() : angle.x()) * bar->singleStep() * 3 / 120;
    bar->setValue(bar->value() - delta);
    return true;  // 吃掉：控件不再拿它缩放
}

void Workspace::forEachTile(const std::function<void(Tile *)> &visit)
{
    // 暂存的关闭页面也跟着更新通道绑定，恢复时不会指向已删除的旧通道。
    for (auto *canvas : m_stack->findChildren<TileCanvas *>())
        for (Tile *tile : canvas->tiles()) visit(tile);
}

TileCanvas *Workspace::canvasAt(int index) const
{
    auto *scroll = qobject_cast<QScrollArea *>(m_stack->widget(index));
    return scroll ? qobject_cast<TileCanvas *>(scroll->widget()) : nullptr;
}

TileCanvas *Workspace::currentCanvas() const
{
    return canvasAt(m_tabBar->currentIndex());
}

void Workspace::closePage(int index)
{
    if (m_layoutLocked || m_tabBar->count() <= 1) return;
    QPointer<QWidget> page = m_stack->widget(index);
    TileCanvas *canvas = canvasAt(index);
    if (!page || !canvas) return;
    if (!canvas->tiles().isEmpty()) {
        const auto answer = QMessageBox::question(this, tr("关闭页面"),
            tr("「%1」上有 %2 个控件，关闭后可通过「撤销」恢复，确定关闭吗？")
                .arg(m_tabBar->tabText(index)).arg(canvas->tiles().size()));
        if (answer != QMessageBox::Yes || !page) return;
    }
    index = m_stack->indexOf(page);
    if (index < 0 || m_tabBar->count() <= 1 || m_layoutLocked) return;
    if (TileCanvas *closing = canvasAt(index))
        closing->dockAll();  // 页面关掉后它的独立窗口不能还留在屏幕上：先放回这一页(撤销时跟页面一起回来)
    m_layoutHistory->push(new PageCloseCommand(m_tabBar, m_stack, index, [this] {
        updateCloseButtons();
        emit pageChanged();
    }));
    m_closeNotice->setText(tr("已关闭页面 · 撤销"));
    m_closeNotice->show();
    m_noticeTimer->start(5000);
}

// 至少要留一个页面：只剩一页时把它的 ✕ 藏起来，不然点了只会关掉再新建一页，看着像删不掉
void Workspace::updateCloseButtons()
{
    const bool closable = m_tabBar->count() > 1 && !m_layoutLocked;
    for (int i = 0; i < m_tabBar->count(); ++i) {
        // ✕ 在标签哪一边看系统风格(macOS 默认在左边)，两边都看一下
        for (QTabBar::ButtonPosition side : {QTabBar::LeftSide, QTabBar::RightSide}) {
            if (QWidget *button = m_tabBar->tabButton(i, side))
                button->setVisible(closable);
        }
    }
}

void Workspace::renamePage(int index)
{
    if (index < 0 || m_layoutLocked)
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("重命名页面"), tr("页面名称："),
                                               QLineEdit::Normal, m_tabBar->tabText(index), &ok);
    if (ok && !name.trimmed().isEmpty())
        m_tabBar->setTabText(index, name.trimmed());
}

void Workspace::removeAllPages()
{
    m_layoutHistory->clear();
    while (m_tabBar->count() > 0) {
        QWidget *page = m_stack->widget(0);
        m_stack->removeWidget(page);
        m_tabBar->removeTab(0);
        delete page;
    }
    m_nextPageNumber = 1;
    m_counters.clear();
}

// ---------- 控件 ----------

void Workspace::setConsole(ConsolePanel *console)
{
    m_console = console;
}

void Workspace::setRunningFlow(const QString &name)
{
    if (name == m_runningFlow)
        return;
    m_runningFlow = name;
    emit runningFlowChanged(name);
}

void Workspace::setRunningFlowId(const QString &id)
{
    if (id == m_runningFlowId)
        return;
    m_runningFlowId = id;
    emit runningFlowIdChanged(id);
}

void Workspace::setFlowPath(const QString &path)
{
    m_flowPath = path;
    emit flowPathChanged(path);
}

void Workspace::setProfileName(const QString &name)
{
    if (name == m_profileName)
        return;
    m_profileName = name;
    emit profileNameChanged(name);
}

void Workspace::setFlowResult(const QString &flowId, const QString &text, bool success)
{
    m_flowResultId = flowId;
    m_flowResultText = text;
    m_flowResultSuccess = success;
    emit flowResultChanged(flowId, text, success);
}

void Workspace::setConnectionState(bool connected, bool connecting, const QString &description)
{
    m_connectionState = QJsonObject{
        {QStringLiteral("connected"), connected},
        {QStringLiteral("connecting"), connecting},
        {QStringLiteral("description"), description},
    };
    emit connectionStateChanged(m_connectionState);
}

// 工厂：按类型名造控件。调用的人只需要知道类型名，不用 include 每种控件的头文件
Tile *Workspace::createTile(const QString &typeName)
{
    // 网页版视频播放器扩展(及更早的同名自定义控件)换成内置的视频播放器，设置的格式一样
    const QString type = VideoTile::isLegacyType(typeName) ? QStringLiteral("video") : typeName;
    const int number = ++m_counters[type];

    Tile *tile = nullptr;
    if (UnsupportedTile::isRetiredType(type)) {
        // 网页控件(2026-12 去掉)：留个占位，类型和设置原样存回布局
        tile = new UnsupportedTile(tr("已停用的控件 %1").arg(number), type);
    }
    else if (type.startsWith(PluginTile::typePrefix())) {
        // 插件做的控件
        if (VelixTilePlugin *plugin = m_plugins ? m_plugins->tilePlugin(type.mid(PluginTile::typePrefix().size())) : nullptr)
        {
            auto *pluginTile = new PluginTile(tr("%1 %2").arg(plugin->name()).arg(number), plugin, m_store, m_window);
            pluginTile->setConnectionState(m_connectionState);
            // 第 3 版：指令、变量和流程、文件区。插件存的文件放在数据文件夹的 plugin-files/<插件类型名>/
            pluginTile->setServices(m_commands, m_automation, m_files,
                                    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                        .filePath(QStringLiteral("plugin-files")));
            pluginTile->setRunningFlow(m_runningFlow);
            connect(this, &Workspace::runningFlowChanged, pluginTile, &PluginTile::setRunningFlow);
            connect(pluginTile, &PluginTile::flowRequested, this, [this, pluginTile](const QString &id) {
                if (isOpenTile(pluginTile))
                    emit flowRequested(id);
            });
            connect(pluginTile, &PluginTile::flowStopRequested, this, [this, pluginTile] {
                if (isOpenTile(pluginTile))
                    emit flowStopRequested();
            });
            connect(pluginTile, &PluginTile::messageRequested, this, &Workspace::pluginMessage);
            connect(pluginTile, &PluginTile::logRequested, this,
                    [this, pluginTile](const QString &text) { emit pluginLog(pluginTile->title(), text); });
            if (pluginTile->receivesNotifications()) {
                connect(this, &Workspace::connectionStateChanged, pluginTile, &PluginTile::setConnectionState);
                connect(this, &Workspace::deviceTextReceived, pluginTile, &PluginTile::deliverText);
                connect(this, &Workspace::deviceBytesReceived, pluginTile, &PluginTile::deliverBytes);
            }
            tile = pluginTile;
        }
        else {
            // 没装或加载不了(别人导出的布局、插件停用了)：留个占位，类型和设置原样存回，装好插件后重新打开就恢复
            const QString id = type.mid(PluginTile::typePrefix().size());
            tile = new UnsupportedTile(tr("未安装的插件控件 %1").arg(number), type,
                                       tr("此控件需要插件「%1」\n请在「设置 → 插件」中安装或启用该插件，然后重新启动。").arg(id));
        }
    }
    else if (type == QLatin1String("bode")) {
        auto *bode = new BodeTile(tr("伯德图 %1").arg(number));
        bode->setDataContext(m_store, m_window, m_rateMeter); tile = bode;
    }
    else if (type == QLatin1String("video"))
        tile = new VideoTile(tr("视频播放器 %1").arg(number), m_files);
    else if (type == QLatin1String("filebrowser")) {
        auto *browser = new FileBrowserTile(tr("文件管理器 %1").arg(number), m_files);
        connect(browser, &FileBrowserTile::playRequested, this, [this, browser](const QString &id) {
            playInVideoTile(browser, id);
        });
        connect(browser, &FileBrowserTile::folderOpened, this, &Workspace::remoteFolderOpened);
        connect(browser, &FileBrowserTile::saveRequested, this, &Workspace::fileSaveRequested);
        connect(browser, &FileBrowserTile::releaseRequested, this, &Workspace::fileReleaseRequested);
        connect(browser, &FileBrowserTile::uploadBackRequested, this, &Workspace::fileUploadBackRequested);
    connect(browser, &FileBrowserTile::addFilesRequested, this, &Workspace::fileAddRequested);
    connect(browser, &FileBrowserTile::addFolderRequested, this, &Workspace::fileAddFolderRequested);
    connect(browser, &FileBrowserTile::linkFolderRequested, this, &Workspace::fileLinkFolderRequested);
    connect(browser, &FileBrowserTile::remoteRequested, this, &Workspace::remoteLocationsRequested);
        connect(browser, &FileBrowserTile::checksumFilesRequested, this, &Workspace::checksumFilesRequested);
        connect(browser, &FileBrowserTile::checksumFolderRequested, this, &Workspace::checksumFolderRequested);
        tile = browser;
    }
    else if (type == QLatin1String("waveform"))
        tile = new WaveformTile(tr("示波器 %1").arg(number), m_store, m_window, m_rateMeter);
    else if (type == QLatin1String("button")) {
        auto *button = new ButtonTile(tr("按钮 %1").arg(number), m_commands);
        button->setAutomationStore(m_automation);
        connect(button, &ButtonTile::flowRequested, this, [this, button](const QString &id) {
            if (isOpenTile(button)) emit flowRequested(id);
        });
        connect(button, &ButtonTile::flowStopRequested, this, [this, button](const QString &id) {
            if (isOpenTile(button)) emit flowStopByIdRequested(id);
        });
        button->setRunningFlowId(m_runningFlowId);
        connect(this, &Workspace::runningFlowIdChanged, button, &ButtonTile::setRunningFlowId);
        tile = button;
    }
    else if (type == QLatin1String("switch")) {
        auto *toggle = new SwitchTile(tr("开关 %1").arg(number), m_store);
        toggle->setAutomationStore(m_automation);
        toggle->setRunningFlowId(m_runningFlowId);
        connect(this, &Workspace::runningFlowIdChanged, toggle, &SwitchTile::setRunningFlowId);
        connect(toggle, &SwitchTile::flowRequested, this, [this, toggle](const QString &id) {
            if (isOpenTile(toggle)) emit flowRequested(id);
        });
        connect(toggle, &SwitchTile::flowStopRequested, this, [this, toggle](const QString &id) {
            if (isOpenTile(toggle)) emit flowStopByIdRequested(id);
        });
        tile = toggle;
    }
    else if (type == QLatin1String("flowstatus")) {
        auto *status = new FlowStatusTile(tr("流程状态 %1").arg(number), m_automation, m_files);
        status->setMonitorSource([this] { return m_flowMonitor ? m_flowMonitor() : QString(); });
        status->setRunningFlow(m_runningFlowId);
        status->setPath(m_flowPath);
        status->setProfileName(m_profileName);
        connect(this, &Workspace::profileNameChanged, status, &FlowStatusTile::setProfileName);
        if (!m_flowResultText.isEmpty())
            status->setResult(m_flowResultId, m_flowResultText, m_flowResultSuccess);
        connect(this, &Workspace::runningFlowIdChanged, status, &FlowStatusTile::setRunningFlow);
        connect(this, &Workspace::flowPathChanged, status, &FlowStatusTile::setPath);
        connect(this, &Workspace::flowResultChanged, status, &FlowStatusTile::setResult);
        connect(status, &FlowStatusTile::flowRequested, this, [this, status](const QString &id) {
            if (isOpenTile(status)) emit flowRequested(id);
        });
        connect(status, &FlowStatusTile::flowStopRequested, this, [this, status](const QString &id) {
            if (isOpenTile(status)) emit flowStopByIdRequested(id);
        });
        tile = status;
    }
    else if (type == QLatin1String("select"))
    {
        auto *select = new SelectTile(tr("模式选择 %1").arg(number), m_store);
        select->setAutomationStore(m_automation);
        tile = select;
    }
    else if (type == QLatin1String("slider")) {
        auto *slider = new SliderTile(tr("滑条 %1").arg(number), m_commands);
        slider->setAutomationStore(m_automation, m_automationProfiles);
        tile = slider;
    }
    else if (type == QLatin1String("knob")) {
        auto *knob = new KnobTile(tr("旋钮 %1").arg(number), m_commands);
        knob->setAutomationStore(m_automation, m_automationProfiles);
        tile = knob;
    }
    else if (type == QLatin1String("params")) {
        auto *params = new ParameterTile(tr("参数表 %1").arg(number), m_store);
        params->activeModbusConfig = [this] {
            return activeModbusConfig ? activeModbusConfig() : ModbusConfig{};
        };
        tile = params;
    }
    else if (type == QLatin1String("joystick"))
        tile = new JoystickTile(tr("摇杆 %1").arg(number));
    else if (type == QLatin1String("number"))
    {
        auto *input = new NumberTile(tr("输入框 %1").arg(number), m_automation, m_commands);
        input->setProfileStore(m_automationProfiles);
        input->setFileStore(m_files);
        tile = input;
    }
    else if (type == QLatin1String("static"))
        tile = new StaticTile(tr("静态通道 %1").arg(number), m_store);
    else if (type == QLatin1String("indicator"))
        tile = new IndicatorTile(tr("状态灯 %1").arg(number), m_store, m_automation);
    else if (type == QLatin1String("value"))
        tile = new ValueTile(tr("数值 %1").arg(number), m_store);
    else if (type == QLatin1String("rotor"))
        tile = new RotorTile(tr("转子角度 %1").arg(number), m_store);
    else if (type == QLatin1String("gauge"))
        tile = new GaugeTile(tr("仪表 %1").arg(number), m_store);
    else if (type == QLatin1String("bars"))
        tile = new BarsTile(tr("柱状图 %1").arg(number), m_store, m_window);
    else if (type == QLatin1String("heatmap"))
        tile = new HeatmapTile(tr("热力图 %1").arg(number), m_store, m_window);
    else if (type == QLatin1String("particles"))
        tile = new ParticleTile(tr("粒子流 %1").arg(number), m_store);
    else if (type == QLatin1String("array"))
        tile = new ArrayTile(tr("阵列图 %1").arg(number), m_store);
    else if (type == QLatin1String("attitude"))
        tile = new AttitudeTile(tr("3D 姿态 %1").arg(number), m_store);
    else if (type == QLatin1String("imagecontour")) {
        auto *contour = new ContourTile(tr("图像轮廓 %1").arg(number));
        connect(this, &Workspace::imageReceived, contour, &ContourTile::receiveImage);
        tile = contour;
    }
    else if (type == QLatin1String("image")) {
        auto *image = new ImageTile(tr("实时图像 %1").arg(number));
        connect(this, &Workspace::imageReceived, image, &ImageTile::receiveImage);
        tile = image;
    }
    else if (type == QLatin1String("xy"))
        tile = new XYTile(tr("XY 散点 %1").arg(number), m_store);
    else if (type == QLatin1String("trajectory"))
        tile = new TrajectoryTile(tr("3D 轨迹 %1").arg(number), m_store, m_window, m_rateMeter);
    else if (type == QLatin1String("enum"))
        tile = new EnumTile(tr("枚举 %1").arg(number), m_store);
    else if (type == QLatin1String("waterfall"))
        tile = new WaterfallTile(tr("瀑布图 %1").arg(number), m_store, m_window, m_rateMeter);
    else if (type == QLatin1String("frames") && m_frameLog) {
        auto *frames = new FrameInspectorTile(tr("协议帧 %1").arg(number), m_frameLog, m_store);
        connect(frames, &FrameInspectorTile::checksumDataRequested, this, &Workspace::checksumDataRequested);
        tile = frames;
    }
    else if (type == QLatin1String("console") && m_console)
        tile = new ConsoleTile(tr("终端 %1").arg(number), m_console);
    else if ((type == QLatin1String("serial") || type == QLatin1String("send")) && m_console) {
        auto *serial = new SerialAssistantTile(tr("串口助手 %1").arg(number), m_console);
        connect(serial, &SerialAssistantTile::checksumDataRequested, this, &Workspace::checksumDataRequested);
        tile = serial;
    }
    else if (type == QLatin1String("feed") && m_console)
        tile = new FeedTile(tr("事件流 %1").arg(number), m_console);

    if (!tile)
        return nullptr;  // 不认识的类型(比如新版本存的布局拿到旧版本打开)

    // 同步所有打开页面上的绑定控件，跳过仍在撤销历史里的页面和控件。
    auto wireFeedback = [this](auto *control) {
        control->setFeedbackStore(m_store);
        connect(this, &Workspace::manualCommandSent, control, [this, control](const QByteArray &data, const ModbusConfig *modbus) {
            if (isOpenTile(control))
                control->syncCommand(data, modbus);
        });
        connect(this, &Workspace::staticValueReceived, control, [this, control](const QString &name, float value) {
            if (control->feedbackChannel() == name && isOpenTile(control))
                control->syncValue(QString::number(value, 'g', 7));
        });
    };
    if (auto *slider = qobject_cast<SliderTile *>(tile)) {
        wireFeedback(slider);  // 旋钮继承滑条
#ifdef __EMSCRIPTEN__
        connect(slider, &SliderTile::userValueEdited, this, [this, slider](double value) {
            for (int p = 0; p < pageCount(); ++p) {
                auto *canvas = canvasAt(p);
                const int index = canvas ? canvas->tiles().indexOf(slider) : -1;
                if (index >= 0) {
                    emit sliderEdited(p, index, slider->typeName(), value);
                    break;
                }
            }
        });
#endif
    } else if (auto *input = qobject_cast<NumberTile *>(tile))
        wireFeedback(input);

    tile->setTimeWindow(m_window);  // 数值类控件暂停时跟示波器停在同一刻
    connect(tile, &Tile::closeRequested, this, &Workspace::removeTile);
    connect(tile, &Tile::commandRequested, this, [this, tile](const QByteArray &payload) {
        if (isOpenTile(tile)) emit commandRequested(payload);
    });
    return tile;
}

// 双击视频：先找 preferred 那一页(文件管理器所在的页，含独立窗口)上的视频播放器，没有再找当前页、其他页(切过去)
VideoTile *Workspace::findVideoTile(TileCanvas *preferred)
{
    auto firstVideo = [](TileCanvas *canvas) -> VideoTile * {
        if (!canvas)
            return nullptr;
        for (Tile *tile : canvas->tiles())
            if (auto *video = qobject_cast<VideoTile *>(tile))
                return video;
        return nullptr;
    };
    VideoTile *video = firstVideo(preferred);
    if (!video)
        video = firstVideo(canvasAt(m_stack->currentIndex()));
    for (int i = 0; !video && i < m_stack->count(); ++i) {
        if ((video = firstVideo(canvasAt(i))))
            switchToPage(i);
    }
    return video;
}

void Workspace::playInVideoTile(FileBrowserTile *browser, const QString &fileId)
{
    VideoTile *video = findVideoTile(canvasOf(browser));
    if (!video) {
        browser->showMessage(tr("工作台上没有视频播放器控件，请先添加一个"), true);
        return;
    }
    video->playFile(fileId);
}

bool Workspace::playVideoFile(const QString &fileId)
{
    VideoTile *video = findVideoTile(nullptr);
    if (!video)
        return false;
    video->playFile(fileId);
    return true;
}

bool Workspace::isOpenTile(const Tile *tile) const
{
    return canvasOf(tile) != nullptr;
}

TileCanvas *Workspace::canvasOf(const Tile *tile) const
{
    for (int i = 0; i < m_stack->count(); ++i) {
        TileCanvas *canvas = canvasAt(i);
        if (canvas && canvas->tiles().contains(const_cast<Tile *>(tile)))
            return canvas;
    }
    return nullptr;
}

Tile *Workspace::addTile(const QString &type, QRect cells)
{
    if (m_layoutLocked)
        return nullptr;
    TileCanvas *canvas = currentCanvas();
    Tile *tile = canvas ? createTile(type) : nullptr;
    if (!tile)
        return nullptr;

    canvas->addTile(tile, cells, true);
    return tile;
}

// 放一个控件，宽度占满、高度占满现在看得到的这一页
void Workspace::fillPage(TileCanvas *canvas, const QString &type)
{
    if (m_layoutLocked)
        return;
    Tile *tile = createTile(type);
    if (!tile)
        return;
    // 画布在滚动区里，滚动区的可见部分(viewport)多高，就放多少行
    const int visible = canvas->parentWidget() ? canvas->parentWidget()->height() : 0;
    const int rows = qMax(tile->defaultGridSize().height(), visible / TileCanvas::kRowHeight);
    canvas->addTile(tile, QRect(0, 0, TileCanvas::kColumns, rows), true);
    TileUsage::record(type);
}

void Workspace::removeTile(Tile *tile)
{
    if (m_layoutLocked)
        return;
    if (TileCanvas *canvas = canvasOf(tile)) {
        canvas->closeTile(tile);
        m_closeNotice->setText(tr("已关闭控件 · 撤销"));
        m_closeNotice->show();
        m_noticeTimer->start(5000);
    }
}

QList<QAction *> Workspace::fillQuickMenu(QMenu *menu, QAction *before, TileCanvas *canvas, const QPoint &pos)
{
    // 能直接添加的全部控件：内置、插件
    QStringList known;
    QHash<QString, QString> labels;
    for (const TileKind &kind : kTileKinds) {
        known.append(QString::fromLatin1(kind.type));
        labels.insert(QString::fromLatin1(kind.type), tr(kind.label));
    }
    if (m_plugins) {
        for (VelixTilePlugin *plugin : m_plugins->tilePlugins()) {
            known.append(PluginTile::typePrefix() + plugin->type());
            labels.insert(known.last(), plugin->name());
        }
    }
    QList<QAction *> actions;
    // 小标题用一个点不了的菜单项：带文字的分隔线在 Windows / Linux 的样式和 macOS 的菜单里都不画文字，
    // 只剩一条空线
    auto *heading = new QAction(tr("常用控件"), menu);
    heading->setEnabled(false);
    menu->insertAction(before, heading);
    actions.append(heading);
    for (const QString &type : TileUsage::quickTypes(known)) {
        {
            auto *action = new QAction(labels.value(type), menu);
            action->setObjectName(QStringLiteral("quickTile_") + type);
            action->setData(type);
            action->setToolTip(tr("直接添加；前两项为最近使用，其余按添加次数排序"));
            action->setEnabled(!m_layoutLocked);
            QPointer<TileCanvas> target = canvas;
            connect(action, &QAction::triggered, this, [this, type, target, atPosition = canvas != nullptr, pos] {
                if (m_layoutLocked || (atPosition && !target)) return;
                if (!atPosition) {
                    if (addTile(type)) TileUsage::record(type);
                } else if (Tile *tile = createTile(type)) {
                    target->addTile(tile, QRect(target->cellAt(pos), tile->defaultGridSize()), true);
                    TileUsage::record(type);
                }
            });
            menu->insertAction(before, action); actions.append(action);
        }
    }
    auto *separator = new QAction(menu);
    separator->setSeparator(true);
    menu->insertAction(before, separator);
    actions.append(separator);
    return actions;
}

// 右键空白处：常用控件可以直接添加，其他控件从控件库中选择。
void Workspace::showTileCatalog(TileCanvas *canvas, const QPoint &pos)
{
    if (m_layoutLocked) return;
    QPointer<TileCanvas> target = canvas ? canvas : currentCanvas();
    if (!target) return;
    auto buildEntries = [this] {
        QList<TileCatalogEntry> entries;
        for (const TileKind &kind : kTileKinds)
            entries.append({QString::fromLatin1(kind.type), tr(kind.label), tr(kind.category), tr(kind.description)});
        if (m_plugins) {
            for (VelixTilePlugin *plugin : m_plugins->tilePlugins())
                entries.append({PluginTile::typePrefix() + plugin->type(), plugin->name(), plugin->category(), plugin->description()});
        }
        return entries;
    };
    TileCatalogDialog dialog(buildEntries(), this);
    if (dialog.exec() != QDialog::Accepted || m_layoutLocked || !target) return;
    if (Tile *tile = createTile(dialog.selectedType())) {
        target->addTile(tile, canvas ? QRect(target->cellAt(pos), tile->defaultGridSize()) : QRect(), true);
        TileUsage::record(dialog.selectedType());
    }
}

void Workspace::showContextMenu(TileCanvas *canvas, const QPoint &pos)
{
    QMenu menu(this);
    if (m_layoutLocked) {  // 锁定时右键只有一项：解锁
        menu.addAction(tr("解锁布局"), this, [this] { setLayoutLocked(false); });
        menu.exec(canvas->mapToGlobal(pos));
        return;
    }
    fillQuickMenu(&menu, nullptr, canvas, pos);
    menu.addAction(tr("更多控件…"), this, [this, canvas, pos] { showTileCatalog(canvas, pos); });
    menu.addSeparator();
    menu.addAction(m_presenting ? tr("退出全屏") : tr("全屏显示当前页"), this,
                   [this] { emit presentRequested(!m_presenting); });
    // 展示用的功能收进「实验」子菜单，不跟常用的混在一起
    QMenu *experimental = menu.addMenu(tr("实验"));
    experimental->setToolTipsVisible(true);
    QAction *screen = experimental->addAction(tr("大屏模式"), this, [canvas](bool on) { canvas->setScreen(on); });
    screen->setCheckable(true);
    screen->setChecked(canvas->isScreen());
    screen->setToolTip(tr("这一页换成监控大屏的样子：纯黑底、细线框、等宽数字。只影响这一页"));
    menu.setToolTipsVisible(true);
    menu.addAction(tr("锁定布局"), this, [this] { setLayoutLocked(true); });
    menu.exec(canvas->mapToGlobal(pos));
}

// ---------- 保存 / 恢复 ----------

// 布局 JSON 的样子：
// {
//   "version": 5, "currentPage": 0, "windowFrames": 5000,   旧版本的格子大，读的时候换算(见 restoreLayout)
//   "pages": [
//     {"name": "页面 1", "screen": true(大屏模式，普通页面不写), "tiles": [
//         {"type": "waveform", "title": "波形 1", "x": 0, "y": 0, "w": 240, "h": 60, "settings": {...}},
//         {"type": "button", "title": "按钮 1", "x": 0, "y": 60, "w": 60, "h": 20, "settings": {...}}
//     ]}
//   ],
//   "channelNames": {"0": "电流", "3": "转速"}   用户在通道列表里改的名字(按通道编号)，没改过的不写
//   "channelUnits": {"0": "A", "3": "rpm"}       用户改的单位，没改过的不写
//   "functions": [...]                           function 的名称、代码、输出(通道名、单位、颜色、位置)，见 FunctionManager::functions
//                                                (版本 4 及以前还有 "virtualChannels"，读的时候转成 function)
//   "commands": [...]   自定义指令，不归工作台管，主窗口保存时加进来(格式见 CommandStore::toJson)
//   "console": {"quietMs": 150, "idleFlushMs": 100}   命令行设置，也是主窗口加进来(见 ConsolePanel::saveSettings)
//   "profiles": {...}, "automation": {...}, "files": [...]   方案和当前方案的流程、文件区(见 ProfileStore::save)
// }
QJsonObject Workspace::pageState() const
{
    QJsonArray pages;
    for (int i = 0; i < m_tabBar->count(); ++i) {
        QJsonArray tiles;
        if (TileCanvas *canvas = canvasAt(i)) {
            for (const Tile *tile : canvas->tiles()) {
                QJsonObject json = tile->toJson();
                // 在独立窗口里：记下窗口在屏幕上的位置，x / y / w / h 仍是放回工作台时的格子
                if (const QRect floating = canvas->floatingGeometry(tile); floating.isValid())
                    json.insert("floating", QJsonObject{{"x", floating.x()}, {"y", floating.y()},
                                                        {"w", floating.width()}, {"h", floating.height()}});
                tiles.append(json);
            }
        }
        QJsonObject page{{"name", m_tabBar->tabText(i)}, {"tiles", tiles}};
        if (TileCanvas *canvas = canvasAt(i); canvas && canvas->isScreen())
            page.insert("screen", true);  // 大屏模式；普通页面不写(老布局没有这一项，读出来是普通页面)
        pages.append(page);
    }

    return {{"pages", pages}, {"currentPage", currentPageIndex()}, {"layoutLocked", m_layoutLocked},
            {"windowFrames", int(m_window->size())}, {"paused", m_window->isPaused()}};
}

QJsonObject Workspace::saveLayout() const
{
    const auto saved = m_localPages.isEmpty() ? pageState() : m_localPages;
    QJsonObject layout{
        {"version", kLayoutVersion},
        {"layoutLocked", saved.value("layoutLocked")},
        {"currentPage", saved.value("currentPage")},
        {"windowFrames", saved.value("windowFrames")},
        {"frameTiming", timingKey(m_window->timestampChannel().isEmpty() ? m_window->timing() : TimeWindow::Timing::Manual)},
        {"frameIntervalUs", m_window->manualFrameIntervalUs()},  // 0 = 没设 Δt(老布局没有这一项，也按 0 读)
        {"trigger", m_window->triggerToJson()},            // 波形触发(老布局没有这一项，读出来是没开)
        {"pages", saved.value("pages")},
    };
    // 通道方案：现在的名字先记到当前代号下(设置了代号才存这一项)
    m_profiles->capture(*m_store);
    if (!m_profiles->current().isEmpty() || !m_profiles->ids().isEmpty())
        layout.insert("channelProfiles", m_profiles->toJson());
    if (!m_window->timestampChannel().isEmpty()) {
        QJsonObject timestamp{{"channel", m_window->timestampChannel()}, {"unitUs", m_window->timestampUnitUs()}};
        if (const auto fallback = m_window->timestampFallback())
            timestamp.insert("fallback", timingKey(*fallback));
        layout.insert("timestamp", timestamp);
    }
    // 通道名字不归工作台管(在 ChannelStore 里)，但跟布局存在一起：分享布局时，图上显示的名字也跟着走
    const QHash<int, QString> aliases = m_store->aliases();
    if (!aliases.isEmpty()) {
        QJsonObject names;
        for (auto it = aliases.cbegin(); it != aliases.cend(); ++it)
            names.insert(QString::number(it.key()), it.value());  // JSON 的键只能是文字
        layout.insert("channelNames", names);
    }
    const QHash<int, QString> units = m_store->units();
    if (!units.isEmpty()) {
        QJsonObject unitMap;
        for (auto it = units.cbegin(); it != units.cend(); ++it)
            unitMap.insert(QString::number(it.key()), it.value());
        layout.insert("channelUnits", unitMap);
    }
    const QJsonArray staticChannels = m_store->staticChannelsJson();  // 静态通道：名字、位置、最后的值
    if (!staticChannels.isEmpty())
        layout.insert("staticChannels", staticChannels);
    if (m_functions) {
        const QJsonArray functions = m_functions->functions();
        if (!functions.isEmpty())
            layout.insert("functions", functions);
    }
    return layout;
}

void Workspace::restoreChannelSettings(const QJsonObject &layout)
{
    // 用户改的通道名(旧布局没有这一项：都没改过)
    QHash<int, QString> aliases;
    const QJsonObject names = layout.value("channelNames").toObject();
    for (auto it = names.constBegin(); it != names.constEnd(); ++it) {
        bool ok = false;
        const int index = it.key().toInt(&ok);
        if (ok)
            aliases.insert(index, it.value().toString());
    }
    m_store->setAliases(aliases);
    m_profiles->fromJson(layout.value("channelProfiles").toObject());  // 老布局没有：不用代号

    // 用户改的单位，旧布局没有这一项就全用设备/协议给的
    QHash<int, QString> units;
    const QJsonObject unitMap = layout.value("channelUnits").toObject();
    for (auto it = unitMap.constBegin(); it != unitMap.constEnd(); ++it) {
        bool ok = false;
        const int index = it.key().toInt(&ok);
        if (ok)
            units.insert(index, it.value().toString());
    }
    m_store->setUnits(units);
    // 忽略旧布局的 deviceChannels，设备名称和单位只在本次连接内有效。
}

void Workspace::restoreLayout(const QJsonObject &layout, bool restoreChannels)
{
    setLayoutLocked(false); // 恢复时需要创建控件，完成后再应用保存的锁定状态
    if (restoreChannels)
        restoreChannelSettings(layout);

    // function 定义要在恢复页面控件之前放好，控件里的通道下标才能对得上。
    // 老布局的虚拟通道一起转成 function，放回原来的位置
    // 静态通道先放回原位(值标成「上次的」)，再放 function：通道编号才都对得上。老布局没有这一项
    m_store->restoreStaticChannels(layout.value("staticChannels").toArray());
    if (m_functions)
        m_functions->setDefinitions(layout.value("functions").toArray(), layout.value("virtualChannels").toArray());
    m_profiles->restoreCurrent(m_store);

    const QJsonArray pages = layout.value("pages").toArray();
    if (pages.isEmpty()) {
        resetToDefault();
        setLayoutLocked(layout.value("layoutLocked").toBool(false));
        return;
    }

    // 旧版本的格子大，换算成现在的细格子，摆出来跟原来一样：
    //   版本 2：24 列，一行 15 像素 + 间距 10 = 25 像素 → 横着一格 = 现在 10 列，竖着一格 = 现在 5 行
    //   版本 1：格子又是版本 2 的两倍
    const int version = layout.value("version").toInt(1);
    const QSize scale = version >= 3 ? QSize(1, 1) : version == 2 ? QSize(10, 5) : QSize(20, 10);

    removeAllPages();
    for (const QJsonValue &pageValue : pages) {
        const QJsonObject page = pageValue.toObject();
        addPage(page.value("name").toString());
        if (TileCanvas *canvas = currentCanvas())
            canvas->setScreen(page.value("screen").toBool());

        addTilesFromJson(page.value("tiles").toArray(), scale, version < 6);
    }

    m_tabBar->setCurrentIndex(qBound(0, layout.value("currentPage").toInt(), m_tabBar->count() - 1));
    // 老布局(命令行还在侧边栏的时候)一个命令行控件都没有：在第一页补一个，不然升级后就看不到设备的回复了
    if (version < 4 && !hasConsoleTile()) {
        if (TileCanvas *first = canvasAt(0)) {
            if (Tile *tile = createTile(QStringLiteral("console")))
                first->addTile(tile, QRect());  // 空的区域 = 自动找空位
        }
    }
    m_window->setFrameIntervalUs(layout.value("frameIntervalUs").toDouble(0.0));  // 先设 Δt，下拉框才按时间列
    // 时间戳通道(老布局没有：不用)
    const QJsonObject timestamp = layout.value("timestamp").toObject();
    m_window->setTimestampChannel(timestamp.value("channel").toString(), timestamp.value("unitUs").toDouble(1000.0),
                                  timingFromKey(timestamp.value("fallback").toString()));
    m_window->setTiming(timingFromKey(layout.value("frameTiming").toString()).value_or(TimeWindow::Timing::Manual));
    m_window->setSize(layout.value("windowFrames").toInt(5000));  // 下拉框会跟着 changed 信号同步
    m_window->setTriggerFromJson(layout.value("trigger").toObject());
    setLayoutLocked(layout.value("layoutLocked").toBool(false));
}

// 让下拉框显示时间窗口当前的点数。没设 Δt 按点数列预设(1,000 点……)；
// 设了 Δt 按时间列(10 ms、100 ms、1 s……)，背后还是换算成帧数。
// 滚轮缩放出来的大小不在预设里，就在末尾临时加一项
void Workspace::syncWindowBox()
{
    // QSignalBlocker：这个对象活着的时候，下拉框不发信号；函数结束它被销毁，自动恢复。
    // 免得这里改下拉框，又触发 currentIndexChanged 回头去设时间窗口
    // 用户正在框里打字(还没按回车)：先不动，不然打到一半被冲掉。打完会再调一次
    if (m_windowBox->lineEdit() && m_windowBox->lineEdit()->isModified())
        return;
    const QSignalBlocker blocker(m_windowBox);
    m_windowBox->clear();

    const qsizetype size = m_window->size();
    const double interval = m_window->frameIntervalUs();
    // 设了 Δt 只写时间("100 ms")，换算出来的点数放进悬停提示，标题栏那一行放得下
    auto label = [&](qsizetype frames) {
        return interval > 0.0 ? FrameTime::format(m_window->secondsOfFrame(double(frames))) : tr("%L1 点").arg(frames);
    };
    if (interval > 0.0) {
        for (double seconds : FrameTime::windowPresets()) {
            const qsizetype frames = qsizetype(std::llround(seconds * 1e6 / interval));
            // 太少(不到最少点数)、超过缓冲区，或者跟上一项换算出来一样多的都不列
            if (frames < TimeWindow::kMinSize || frames > m_store->capacity() || m_windowBox->findData(frames) >= 0)
                continue;
            m_windowBox->addItem(FrameTime::format(seconds), frames);
        }
    } else {
        for (int frames : kWindowPresets) {
            if (frames <= m_store->capacity())
                m_windowBox->addItem(label(frames), frames);
        }
    }

    int index = m_windowBox->findData(size);
    if (index < 0) {
        m_windowBox->addItem(label(size), size);
        index = m_windowBox->count() - 1;
    }
    m_windowBox->setCurrentIndex(index);
    m_windowBox->lineEdit()->setModified(false);  // 程序改的文字不算用户打的
    m_windowBox->setToolTip(interval > 0.0 ? tr("横轴显示 %1(%L2 点)。可以直接输入 300 ms、2 s 或点数，也可以在示波器上用滚轮缩放")
                                                 .arg(label(size))
                                                 .arg(size)
                                           : tr("横轴显示多少点。可以直接输入点数，也可以在示波器上用滚轮缩放"));
    m_windowBox->lineEdit()->setToolTip(m_windowBox->toolTip());
}

void Workspace::refreshIntervalLabels()
{
    const double interval = m_window->frameIntervalUs();
    if (m_window->hasTimestamp())
        m_intervalButton->setText(tr("Δt 时间戳"));
    else if (!m_window->timestampChannel().isEmpty()) {
        const QString source = m_window->hasReceiveTimes() ? tr("接收时间")
                             : m_window->usingMeasuredRate() ? tr("平均帧率")
                             : interval > 0.0 ? FrameTime::formatInterval(interval) : tr("帧号");
        m_intervalButton->setText(tr("Δt 备用 %1").arg(source));
    } else if (m_window->timing() == TimeWindow::Timing::Received)
        m_intervalButton->setText(tr("Δt 接收时间"));
    else if (m_window->usingMeasuredRate())
        m_intervalButton->setText(tr("Δt 自动 %1").arg(FrameTime::formatInterval(interval)));
    else if (interval > 0.0)
        m_intervalButton->setText(tr("Δt %1").arg(FrameTime::formatInterval(interval)));
    else
        m_intervalButton->setText(m_window->timing() != TimeWindow::Timing::Manual ? tr("Δt 自动") : tr("Δt 未设"));
    if (!m_window->timestampChannel().isEmpty() || m_window->timing() != TimeWindow::Timing::Manual) {
        m_intervalButton->setGlowColor(QColor());
        return;
    }

    // 实测：最近 5 秒平均每秒多少帧，换成间隔。数据停了(2 秒没新帧)、断开了就不拿来比：
    // 帧率还保持着停之前的值，跟现在没关系，不然断开后按钮会一直红着
    const double rate = m_rateMeter->rate();
    const double measured = rate > 0.0 && m_rateMeter->isReceiving() ? 1e6 / rate : 0.0;

    // 对不上(差 5% 以上)：按钮发光(GlowButton：边框 + 内发光，缓慢呼吸)，颜色在主题的警告色(橙)
    // 和危险色(红)之间按差多少渐变，差到一半以上就是红色。对得上、没在收数据就不发光
    if (!FrameTime::mismatched(interval, measured)) {
        m_intervalButton->setGlowColor(QColor());
        return;
    }
    const double t = FrameTime::mismatchSeverity(interval, measured);
    const QColor from = Theme::color(QStringLiteral("warning"));
    const QColor to = Theme::color(QStringLiteral("danger"));
    // 两个颜色按比例混合：t = 0 全是橙色，t = 1 全是红色
    auto mix = [t](int a, int b) { return int(std::lround(a + (b - a) * t)); };
    m_intervalButton->setGlowColor(
        QColor(mix(from.red(), to.red()), mix(from.green(), to.green()), mix(from.blue(), to.blue())));
}

// 「Δt」的悬停提示：只写实测间隔，提示开着时每半秒刷新一次(GlowButton 负责刷新)。
// 设的 Δt 按钮上就写着，对不上时按钮会发光，点开对话框能看到详细对照
QString Workspace::intervalToolTip() const
{
    if (!m_window->timestampChannel().isEmpty() && !m_window->hasTimestamp())
        return tr("设备时间戳无效，正在使用备用计时方式。时间戳恢复后自动切回。");
    if (m_window->timestampChannel().isEmpty() && m_window->timing() == TimeWindow::Timing::Received)
        return m_window->hasReceiveTimes() ? tr("按上位机接收时间显示，同批内各帧时间按帧序估算。")
                                           : tr("等待至少两批实时数据，暂时沿用原间隔。");
    const double cached = m_window->lastMeasuredIntervalUs();
    if (cached > 0 && (m_window->isPaused() || !m_rateMeter->isReceiving()))
        return tr("已保留 %1（平均每秒 %L2 帧）").arg(FrameTime::formatInterval(cached)).arg(qRound64(1e6 / cached));
    const double rate = m_rateMeter->rate();
    if (rate <= 0.0 || !m_rateMeter->isReceiving())
        return tr("实测间隔：最近没收到数据，测不出来");
    return tr("实测间隔 %1(每秒 %L2 帧，最近 5 秒平均)").arg(FrameTime::formatInterval(1e6 / rate)).arg(qRound(rate));
}

// 「Δt」对话框：填数值、选单位；下面显示实测值，「用实测值」一键填进去
void Workspace::editFrameInterval()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("每帧间隔 Δt"));

    auto *note = new QLabel(tr("设备每隔多久发一帧。设了以后横轴、测量游标、导出的 CSV 都按时间显示(第 n 帧 = n × Δt)；"
                               "填 0 就不按时间，显示帧号。\n设备丢帧时按 Δt 算出来的时间会偏短，对照下面的实测值检查"),
                            &dialog);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    // 单位：数值框里填的数乘以单位的倍数就是微秒
    auto *unit = new QComboBox(&dialog);
    unit->addItem(QStringLiteral("µs"), 1.0);
    unit->addItem(QStringLiteral("ms"), 1e3);
    unit->addItem(QStringLiteral("s"), 1e6);
    auto *value = new QDoubleSpinBox(&dialog);
    value->setDecimals(3);
    value->setRange(0.0, 1e6);
    value->setSpecialValueText(tr("未设置(按帧号显示)"));
    value->setMinimumWidth(160);

    auto setMicroseconds = [unit, value](double us) {
        const int index = us >= 1e6 ? 2 : us >= 1e3 ? 1 : 0;  // 选个看着顺眼的单位：1000 µs 写成 1 ms
        unit->setCurrentIndex(index);
        value->setValue(us / unit->itemData(index).toDouble());
    };
    setMicroseconds(m_window->manualFrameIntervalUs());

    auto *mode = new QComboBox(&dialog);
    mode->setObjectName(QStringLiteral("frameTiming"));
    mode->addItem(tr("手动设置"), int(TimeWindow::Timing::Manual));
    mode->addItem(tr("平均帧率"), int(TimeWindow::Timing::Measured));
    mode->addItem(tr("接收时间"), int(TimeWindow::Timing::Received));
    auto *fallback = new QComboBox(&dialog);
    fallback->setObjectName(QStringLiteral("timestampFallback"));
    for (int i = 0; i < mode->count(); ++i)
        fallback->addItem(mode->itemText(i), mode->itemData(i));
    constexpr int keepLast = -1;
    fallback->addItem(tr("沿用上次有效间隔"), keepLast);
    const auto savedFallback = m_window->timestampFallback();
    const int previous = savedFallback ? int(*savedFallback) : keepLast;
    fallback->setCurrentIndex(fallback->findData(m_window->timestampChannel().isEmpty()
                                                ? int(TimeWindow::Timing::Measured) : previous));
    constexpr int deviceTime = -1;
    mode->addItem(tr("设备时间戳"), deviceTime);
    mode->setCurrentIndex(mode->findData(m_window->timestampChannel().isEmpty() ? int(m_window->timing()) : deviceTime));
    auto *timingHint = new QLabel(&dialog);
    timingHint->setProperty("role", "hint");
    timingHint->setWordWrap(true);
    const auto deviceSelected = [mode] { return mode->currentData().toInt() == deviceTime; };
    const auto timing = [mode, deviceSelected] {
        return deviceSelected() ? TimeWindow::Timing::Manual : TimeWindow::Timing(mode->currentData().toInt());
    };
    const auto manualSelected = [=] {
        return (deviceSelected() ? fallback : mode)->currentData().toInt() == int(TimeWindow::Timing::Manual);
    };
    auto *measuredLabel = new QLabel(&dialog);
    auto *useMeasured = new QPushButton(tr("采用实测值"), &dialog);
    // 只刷新实测行，手动填写的间隔和单位等用户点击「采用实测值」时才更新。
    const auto refreshMeasurement = [this, measuredLabel, useMeasured, manualSelected] {
        const double cached = m_window->lastMeasuredIntervalUs();
        if (cached > 0 && (m_window->isPaused() || !m_rateMeter->isReceiving())) {
            measuredLabel->setText(tr("已保留 %1（平均每秒 %L2 帧）")
                                       .arg(FrameTime::formatInterval(cached)).arg(qRound64(1e6 / cached)));
            useMeasured->setEnabled(manualSelected());
            return cached;
        }
        const double rate = m_rateMeter->rate();
        const bool available = rate > 0.0 && m_rateMeter->isReceiving();
        measuredLabel->setText(available ? tr("实测约 %1(每秒 %L2 帧，最近 5 秒平均)")
                                               .arg(FrameTime::formatInterval(1e6 / rate))
                                               .arg(qRound(rate))
                                         : tr("最近没收到数据，无法测算"));
        useMeasured->setEnabled(available && manualSelected());
        return available ? 1e6 / rate : 0.0;
    };
    QTimer measurementTimer;
    connect(&measurementTimer, &QTimer::timeout, &dialog, refreshMeasurement);
    measurementTimer.start(500);
    connect(useMeasured, &QPushButton::clicked, &dialog, [setMicroseconds, refreshMeasurement] {
        const double measured = refreshMeasurement();
        if (measured > 0.0)
            setMicroseconds(measured);
    });

    auto *valueRow = new QHBoxLayout;
    valueRow->addWidget(value, 1);
    valueRow->addWidget(unit);
    auto *measuredRow = new QHBoxLayout;
    measuredRow->addWidget(measuredLabel, 1);
    measuredRow->addWidget(useMeasured);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    // 时间戳通道：设备每帧带一路时间，横轴的时刻按它算，丢帧也准
    auto *stampChannel = new QComboBox(&dialog);
    stampChannel->setObjectName(QStringLiteral("timestampChannel"));
    stampChannel->addItem(tr("请选择时间戳通道"), QString());
    for (int i = 0; i < m_store->count(); ++i) {
        const QString name = m_store->channel(i).name;
        if (stampChannel->findData(name) < 0)
            stampChannel->addItem(m_store->alias(i).isEmpty() ? name : m_store->alias(i), name);
    }
    if (!m_window->timestampChannel().isEmpty() && stampChannel->findData(m_window->timestampChannel()) < 0)
        stampChannel->addItem(m_window->timestampChannel(), m_window->timestampChannel());  // 通道还没来：留着原来选的
    stampChannel->setCurrentIndex(qMax(0, stampChannel->findData(m_window->timestampChannel())));
    auto *stampUnit = new QComboBox(&dialog);
    stampUnit->addItem(QStringLiteral("µs"), 1.0);
    stampUnit->addItem(QStringLiteral("ms"), 1e3);
    stampUnit->addItem(QStringLiteral("s"), 1e6);
    stampUnit->setToolTip(tr("时间戳通道数值 1 对应的时间单位"));
    stampUnit->setCurrentIndex(qMax(0, stampUnit->findData(m_window->timestampUnitUs())));
    auto *stampRow = new QHBoxLayout;
    stampRow->addWidget(stampChannel, 1);
    stampRow->addWidget(stampUnit);
    auto *stampHint = new QLabel(tr("设备每帧附带时间通道(例如单片机的毫秒计数)时选择此项：横轴刻度、游标、悬停读数均按此时间计算，"
                                    "丢帧或发送不均匀时仍然准确；Δt 改为按时间戳实测的平均间隔。曲线仍按每帧一格等距绘制"),
                                 &dialog);
    stampHint->setProperty("role", "hint");
    stampHint->setWordWrap(true);
    HelpText::attach(stampHint);

    auto *form = new QFormLayout(&dialog);
    form->addRow(note);
    form->addRow(tr("计时方式"), mode);
    form->addRow(QString(), timingHint);
    form->addRow(tr("时间戳通道"), stampRow);
    form->addRow(tr("时间戳无效时"), fallback);
    form->addRow(tr("每帧间隔"), valueRow);
    form->addRow(tr("实测"), measuredRow);
    form->addRow(QString(), stampHint);
    form->addRow(buttons);
    const auto updateTiming = [=] {
        const bool device = deviceSelected();
        const bool manual = manualSelected();
        form->setRowVisible(fallback, device);
        form->setRowVisible(valueRow, manual);
        form->setRowVisible(stampRow, device);
        form->setRowVisible(timingHint, !manual && !device);
        stampHint->setVisible(device && !note->isHidden());
        useMeasured->setVisible(manual);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!device || !stampChannel->currentData().toString().isEmpty());
        timingHint->setText(timing() == TimeWindow::Timing::Received ? tr("按上位机接收时间显示，同批内各帧时间按帧序估算。")
                         : tr("根据最近 5 秒的平均接收帧率自动计算 Δt，每秒更新一次。"));
        refreshMeasurement();
    };
    connect(fallback, &QComboBox::currentIndexChanged, &dialog, updateTiming);
    connect(mode, &QComboBox::currentIndexChanged, &dialog, updateTiming);
    connect(stampChannel, &QComboBox::currentIndexChanged, &dialog, updateTiming);
    updateTiming();
    dialog.setMinimumWidth(460);

    if (dialog.exec() != QDialog::Accepted)
        return;
    // 显示的点数不变：画面上还是那些数据，只是横轴刻度按新的 Δt 换算
    if (manualSelected())
        m_window->setFrameIntervalUs(value->value() * unit->currentData().toDouble());
    std::optional<TimeWindow::Timing> backup;
    if (deviceSelected() && fallback->currentData().toInt() != keepLast)
        backup = TimeWindow::Timing(fallback->currentData().toInt());
    m_window->setTimestampChannel(deviceSelected() ? stampChannel->currentData().toString() : QString(),
                                  stampUnit->currentData().toDouble(), backup);
    m_window->setTiming(timing());
    if (m_rateMeter->isReceiving())
        m_window->updateMeasuredRate(m_rateMeter->rate());
}

void Workspace::addTilesFromJson(const QJsonArray &tiles, const QSize &scale, bool renameDefaults)
{
    // 以前的默认名字(中文、英文界面各一套)：「命令行 2」→「终端 2」，「波形 1」「波形图」→「示波器 1」「示波器」
    static const QRegularExpression oldConsole(QStringLiteral("^(命令行|Console)( \\d+)?$"));
    static const QRegularExpression oldWaveform(QStringLiteral("^(波形图?|Waveform)( \\d+)?$"));
    for (const QJsonValue &tileValue : tiles) {
        QJsonObject json = tileValue.toObject();
        const QString type = json.value("type").toString();
        if (renameDefaults && (type == QLatin1String("console") || type == QLatin1String("waveform"))) {
            const QRegularExpressionMatch match =
                (type == QLatin1String("console") ? oldConsole : oldWaveform).match(json.value("title").toString());
            if (match.hasMatch())
                json.insert("title", (type == QLatin1String("console") ? tr("终端") : tr("示波器")) + match.captured(2));
        }
        Tile *tile = createTile(type);
        if (!tile)
            continue;
        tile->loadJson(json);
        const QRect cells = tile->gridRect();
        currentCanvas()->addTile(tile, QRect(cells.x() * scale.width(), cells.y() * scale.height(),
                                             cells.width() * scale.width(), cells.height() * scale.height()));
        if (const QJsonObject floating = json.value("floating").toObject(); !floating.isEmpty()) {
            const QRect geometry(floating.value("x").toInt(), floating.value("y").toInt(),
                                 qMax(120, floating.value("w").toInt()), qMax(80, floating.value("h").toInt()));
            // 等主窗口显示出来再开独立窗口(启动时布局在主窗口显示之前读)
            QTimer::singleShot(0, this, [canvas = QPointer<TileCanvas>(currentCanvas()), guarded = QPointer<Tile>(tile), geometry] {
                if (canvas && guarded)
                    canvas->floatTile(guarded, geometry);
            });
        }
    }
}

QList<QJsonObject> Workspace::pageTemplates()
{
    QList<QJsonObject> result;
    const QDir dir(QStringLiteral(":/templates"));
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &file : files) {
        QFile in(dir.filePath(file));
        if (!in.open(QIODevice::ReadOnly))
            continue;
        const QJsonObject json = QJsonDocument::fromJson(in.readAll()).object();
        if (!json.value("name").toString().isEmpty() && json.value("tiles").isArray())
            result.append(json);
    }
    return result;
}

QList<QJsonObject> Workspace::allPageTemplates()
{
    QList<QJsonObject> result;
    for (QJsonObject custom : PageTemplateStore::list()) {
        custom.insert(QStringLiteral("custom"), true);
        result.append(custom);
    }
    result.append(pageTemplates());
    return result;
}

bool Workspace::savePageAsTemplate(int pageIndex, const QString &name, const QString &description, QString *error)
{
    const int index = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(index);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    QJsonArray tiles;
    for (const Tile *tile : canvas->tiles())
        tiles.append(tile->toJson());  // 位置是放在工作台上的格子；独立窗口的屏幕位置换台电脑就不对了，不存
    QJsonObject pageTemplate{
        {QStringLiteral("name"), name.trimmed()},
        {QStringLiteral("description"), description.trimmed()},
        {QStringLiteral("version"), kLayoutVersion},
        {QStringLiteral("tiles"), tiles},
    };
    if (canvas->isScreen())
        pageTemplate.insert(QStringLiteral("screen"), true);
    return PageTemplateStore::save(pageTemplate, error);
}

bool Workspace::removeCustomTemplate(const QString &name, QString *error)
{
    for (const QJsonObject &custom : PageTemplateStore::list()) {
        if (custom.value(QStringLiteral("name")).toString().compare(name.trimmed(), Qt::CaseInsensitive) != 0)
            continue;
        if (PageTemplateStore::remove(custom.value(QStringLiteral("file")).toString()))
            return true;
        if (error) *error = tr("无法删除模板文件：%1").arg(QDir::toNativeSeparators(custom.value(QStringLiteral("file")).toString()));
        return false;
    }
    if (error) *error = tr("找不到名为「%1」的自定义模板(程序自带的模板不能删除)").arg(name);
    return false;
}

void Workspace::showSaveTemplateDialog()
{
    TileCanvas *canvas = currentCanvas();
    if (!canvas || canvas->tiles().isEmpty()) {
        QMessageBox::information(this, tr("保存为模板"), tr("当前页面没有控件，无法保存为模板。"));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("将当前页面保存为模板"));
    auto *nameEdit = new QLineEdit(m_tabBar->tabText(m_tabBar->currentIndex()), &dialog);
    nameEdit->selectAll();
    auto *descriptionEdit = new QLineEdit(&dialog);
    descriptionEdit->setPlaceholderText(tr("可选，在模板菜单中作为提示显示"));
    auto *note = new QLabel(tr("保存页面上所有控件的位置和设置。模板保存在本机，"
                               "以后可通过「工作台」→「从模板新建页面」使用。"), &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    auto *form = new QFormLayout;
    form->addRow(tr("模板名称："), nameEdit);
    form->addRow(tr("说明："), descriptionEdit);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString name = nameEdit->text().trimmed();
        if (name.isEmpty()) {
            nameEdit->setFocus();
            return;
        }
        if (PageTemplateStore::contains(name)
            && QMessageBox::question(&dialog, tr("覆盖模板"), tr("已存在名为「%1」的模板，是否覆盖？").arg(name),
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        QString error;
        if (!savePageAsTemplate(-1, name, descriptionEdit->text(), &error)) {
            QMessageBox::warning(&dialog, tr("保存模板失败"), error);
            return;
        }
        dialog.accept();
    });
    auto *layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(buttons);
    dialog.resize(420, dialog.sizeHint().height());
    dialog.exec();
}

void Workspace::addPageFromTemplate(const QJsonObject &pageTemplate)
{
    if (m_layoutLocked)
        return;  // addPage 也不做，不然控件会摆到现在这一页上
    addPage(pageTemplate.value("name").toString());
    if (TileCanvas *canvas = currentCanvas())
        canvas->setScreen(pageTemplate.value("screen").toBool());
    addTilesFromJson(pageTemplate.value("tiles").toArray());
}

QMenu *Workspace::templateMenu()
{
    if (m_templateMenu)
        return m_templateMenu;
    m_templateMenu = new QMenu(tr("从模板新建页面"), this);
    m_templateMenu->setToolTipsVisible(true);
    connect(m_templateMenu, &QMenu::aboutToShow, this, &Workspace::fillTemplateMenu);
    fillTemplateMenu();
    return m_templateMenu;
}

void Workspace::fillTemplateMenu()
{
    // 每次打开重新列出：刚保存、删除的自定义模板马上反映出来
    for (QAction *action : m_templateMenu->actions()) {
        if (QMenu *sub = action->menu())
            sub->deleteLater();
    }
    m_templateMenu->clear();

    // 自定义模板在最上面，下面再列程序自带的
    const QList<QJsonObject> custom = PageTemplateStore::list();
    if (!custom.isEmpty()) {
        // 小标题用点不了的菜单项(带文字的分隔线在各平台都不画文字，见 fillQuickMenu)
        m_templateMenu->addAction(tr("我的模板"))->setEnabled(false);
        for (const QJsonObject &pageTemplate : custom) {
            QAction *action = m_templateMenu->addAction(pageTemplate.value("name").toString(), this,
                                                        [this, pageTemplate] { addPageFromTemplate(pageTemplate); });
            action->setToolTip(pageTemplate.value("description").toString());
        }
        auto *remove = new QMenu(tr("删除模板"), m_templateMenu);
        for (const QJsonObject &pageTemplate : custom) {
            const QString name = pageTemplate.value("name").toString();
            remove->addAction(name, this, [this, name] {
                if (QMessageBox::question(this, tr("删除模板"), tr("确定删除模板「%1」吗？此操作无法撤销。").arg(name),
                                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                    return;
                QString error;
                if (!removeCustomTemplate(name, &error))
                    QMessageBox::warning(this, tr("删除模板失败"), error);
            });
        }
        m_templateMenu->addMenu(remove);
        m_templateMenu->addSeparator();
        m_templateMenu->addAction(tr("示例页面"))->setEnabled(false);
    }

    // 模板里写了 "experimental": true 的(展示、演示性质)放进最后的「实验」子菜单
    QMenu *experimental = nullptr;
    for (const QJsonObject &pageTemplate : pageTemplates()) {
        QMenu *target = m_templateMenu;
        if (pageTemplate.value("experimental").toBool()) {
            if (!experimental) {
                experimental = new QMenu(tr("实验"), m_templateMenu);
                experimental->setToolTipsVisible(true);
            }
            target = experimental;
        }
        QAction *action = target->addAction(pageTemplate.value("name").toString(), this,
                                            [this, pageTemplate] { addPageFromTemplate(pageTemplate); });
        action->setToolTip(pageTemplate.value("description").toString());
    }
    if (experimental) {
        m_templateMenu->addSeparator();
        m_templateMenu->addMenu(experimental);
    }
}

void Workspace::resetToDefault()
{
    setLayoutLocked(false);
    removeAllPages();
    addPage();
    auto *waveform = qobject_cast<WaveformTile *>(addTile(QStringLiteral("waveform")));
    if (waveform)
        waveform->view()->setShowAllChannels(true);
    // 终端只在工作台上，默认放一个：在示波器下面，跟示波器一样宽，高度 50 行(250 像素)
    const int below = waveform ? waveform->gridRect().bottom() + 1 : 0;
    addTile(QStringLiteral("console"), QRect(0, below, TileCanvas::kColumns, 50));
    if (currentCanvas()) currentCanvas()->undoStack()->clear();
}

bool Workspace::hasConsoleTile() const
{
    for (int i = 0; i < m_stack->count(); ++i) {
        if (auto *canvas = canvasAt(i)) {
            for (auto *tile : canvas->tiles())
                if (qobject_cast<ConsoleTile *>(tile)) return true;
        }
    }
    return false;
}

bool Workspace::isConsoleVisible() const
{
    // 在独立窗口里的终端不管工作台收没收起、在哪一页都看得见
    for (int i = 0; i < m_stack->count(); ++i) {
        if (const TileCanvas *canvas = canvasAt(i)) {
            for (const Tile *tile : canvas->tiles()) {
                if (qobject_cast<const ConsoleTile *>(tile) && canvas->isFloating(tile) && tile->isVisible())
                    return true;
            }
        }
    }
    if (isCollapsed())
        return false;
    const TileCanvas *canvas = currentCanvas();
    if (!canvas)
        return false;
    for (const Tile *tile : canvas->tiles()) {
        if (qobject_cast<const ConsoleTile *>(tile) && tile->isVisible())
            return true;
    }
    return false;
}

// 状态栏里点设备的回复时调：跳到有命令行控件的那一页；哪页都没有，就在当前页放一个
void Workspace::revealConsole()
{
    // 终端在独立窗口里：把那个窗口提到前面
    for (int i = 0; i < m_stack->count(); ++i) {
        if (TileCanvas *canvas = canvasAt(i)) {
            for (auto *tile : canvas->tiles()) {
                if (qobject_cast<ConsoleTile *>(tile) && canvas->isFloating(tile)) {
                    QWidget *floating = tile->window();
                    floating->showNormal();
                    floating->raise();
                    floating->activateWindow();
                    return;
                }
            }
        }
    }
    setCollapsed(false);
    for (int i = 0; i < m_stack->count(); ++i) {
        TileCanvas *canvas = canvasAt(i);
        if (canvas) {
            for (auto *tile : canvas->tiles()) {
                if (qobject_cast<ConsoleTile *>(tile)) {
                    m_tabBar->setCurrentIndex(i);
                    return;
                }
            }
        }
    }
    // 锁定布局时 addTile 不放，这里是用户点了要看命令行，直接放
    if (TileCanvas *canvas = currentCanvas()) {
        if (Tile *tile = createTile(QStringLiteral("console")))
            canvas->addTile(tile, QRect());  // 空的区域 = 自动找空位
    }
}

int Workspace::pageCount() const
{
    return m_tabBar->count();
}

int Workspace::currentPageIndex() const
{
    return m_tabBar->currentIndex();
}

QString Workspace::pageName(int index) const
{
    return (index >= 0 && index < m_tabBar->count()) ? m_tabBar->tabText(index) : QString();
}

bool Workspace::switchToPage(int index)
{
    if (index < 0 || index >= m_tabBar->count())
        return false;
    setCollapsed(false);
    m_tabBar->setCurrentIndex(index);
    return true;
}

bool Workspace::renamePageTo(int index, const QString &name, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    if (index < 0 || index >= m_tabBar->count()) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (error) *error = tr("页面名称不能为空");
        return false;
    }
    m_tabBar->setTabText(index, trimmed);
    return true;
}

bool Workspace::closePageAt(int index, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    if (m_tabBar->count() <= 1) {
        if (error) *error = tr("至少要保留一个页面");
        return false;
    }
    if (index < 0 || index >= m_tabBar->count()) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    if (TileCanvas *closing = canvasAt(index))
        closing->dockAll();  // 页面关掉后它的独立窗口不能还留在屏幕上：先放回这一页(撤销时跟页面一起回来)
    m_layoutHistory->push(new PageCloseCommand(m_tabBar, m_stack, index, [this] {
        updateCloseButtons();
        emit pageChanged();
    }));
    return true;
}

bool Workspace::setPageScreen(int index, bool screen, QString *error)
{
    TileCanvas *canvas = canvasAt(index < 0 ? currentPageIndex() : index);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    canvas->setScreen(screen);
    return true;
}

bool Workspace::addPageFromTemplateName(const QString &templateName, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    const QString key = templateName.trimmed();
    for (const QJsonObject &tpl : allPageTemplates()) {
        if (tpl.value(QStringLiteral("name")).toString().compare(key, Qt::CaseInsensitive) == 0) {
            addPageFromTemplate(tpl);
            return true;
        }
    }
    if (error) *error = tr("找不到名为「%1」的页面模板").arg(templateName);
    return false;
}

QJsonObject Workspace::inspectLayout() const
{
    QJsonArray pages;
    int visibleRows = 100;
    for (int i = 0; i < m_tabBar->count(); ++i) {
        TileCanvas *canvas = canvasAt(i);
        QJsonArray tilesJson;
        if (canvas) {
            if (i == m_tabBar->currentIndex() && canvas->parentWidget())
                visibleRows = qMax(40, canvas->parentWidget()->height() / TileCanvas::kRowHeight);
            const auto &tiles = canvas->tiles();
            for (int t = 0; t < tiles.size(); ++t) {
                Tile *tile = tiles.at(t);
                QJsonObject obj = tile->toJson();
                obj.insert(QStringLiteral("index"), t);
                const QSize minSize = tile->minimumGridSize();
                obj.insert(QStringLiteral("minW"), minSize.width());
                obj.insert(QStringLiteral("minH"), minSize.height());
                if (const auto *sw = qobject_cast<const SwitchTile *>(tile))
                    obj.insert(QStringLiteral("on"), sw->isOn());
                tilesJson.append(obj);
            }
        }
        pages.append(QJsonObject{
            {QStringLiteral("index"), i},
            {QStringLiteral("name"), m_tabBar->tabText(i)},
            {QStringLiteral("screen"), canvas ? canvas->isScreen() : false},
            {QStringLiteral("tiles"), tilesJson},
        });
    }

    QJsonArray types;
    for (const TileKind &kind : kTileKinds) {
        types.append(QJsonObject{
            {QStringLiteral("type"), QString::fromLatin1(kind.type)},
            {QStringLiteral("label"), tr(kind.label)},
            {QStringLiteral("category"), tr(kind.category)},
        });
    }
    if (m_plugins) {
        for (VelixTilePlugin *plugin : m_plugins->tilePlugins()) {
            types.append(QJsonObject{
                {QStringLiteral("type"), PluginTile::typePrefix() + plugin->type()},
                {QStringLiteral("label"), plugin->name()},
                {QStringLiteral("category"), plugin->category()},
            });
        }
    }

    QJsonArray templates;
    for (const QJsonObject &tpl : allPageTemplates()) {
        templates.append(QJsonObject{
            {QStringLiteral("name"), tpl.value(QStringLiteral("name")).toString()},
            {QStringLiteral("description"), tpl.value(QStringLiteral("description")).toString()},
            {QStringLiteral("custom"), tpl.value(QStringLiteral("custom")).toBool()},
        });
    }

    return QJsonObject{
        {"windowFrames", int(m_window->size())},
        {"paused", m_window->isPaused()},
        {"dragPreview", currentCanvas() ? currentCanvas()->dragPreview() : QJsonObject{}},
        {"group", m_localPages.isEmpty() ? "local" : "remote"},
        {QStringLiteral("columns"), TileCanvas::kColumns},
        {QStringLiteral("rowHeightPx"), TileCanvas::kRowHeight},
        {QStringLiteral("visibleRows"), visibleRows},
        {QStringLiteral("currentPage"), m_tabBar->currentIndex()},
        {QStringLiteral("layoutLocked"), m_layoutLocked},
        {QStringLiteral("collapsed"), isCollapsed()},
        {QStringLiteral("presenting"), m_presenting},
        {QStringLiteral("pages"), pages},
        {QStringLiteral("availableTileTypes"), types},
        {QStringLiteral("pageTemplates"), templates},
    };
}

Tile *Workspace::addTileOnPage(int pageIndex, const QString &type, const QString &title, QRect cells,
                               const QJsonObject &settings, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return nullptr;
    }
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return nullptr;
    }
    Tile *tile = createTile(type);
    if (qobject_cast<UnsupportedTile *>(tile)) {
        delete tile;  // 占位只给读布局用，不能新建
        tile = nullptr;
    }
    if (!tile) {
        if (error) *error = tr("未知控件类型：%1").arg(type);
        return nullptr;
    }
    if (!title.trimmed().isEmpty() || !settings.isEmpty()) {
        QJsonObject json = tile->toJson();
        if (!title.trimmed().isEmpty())
            json.insert(QStringLiteral("title"), title.trimmed());
        if (!settings.isEmpty()) {
            QJsonObject merged = json.value(QStringLiteral("settings")).toObject();
            for (auto it = settings.begin(); it != settings.end(); ++it)
                merged.insert(it.key(), it.value());
            json.insert(QStringLiteral("settings"), merged);
        }
        tile->loadJson(json);
    }
    canvas->addTile(tile, cells, true);
    TileUsage::record(type);
    return tile;
}

// 远端已完成碰撞检测。同步时不再用本机像素宽度重新寻找空位，也不写本机撤销历史。
QRect Workspace::syncTilePosition(int pageIndex, int tileIndex, const QRect &cells)
{
    auto *canvas = canvasAt(pageIndex);
    auto *tile = canvas ? canvas->tiles().value(tileIndex) : nullptr;
    if (!tile || !cells.isValid() || cells.x() < 0 || cells.y() < 0 || cells.right() >= TileCanvas::kColumns)
        return {};
    canvas->syncPosition(tile, cells);
    return tile->gridRect();
}

bool Workspace::moveTileAt(int pageIndex, int tileIndex, QRect cells, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    if (tileIndex < 0 || tileIndex >= tiles.size()) {
        if (error) *error = tr("控件序号无效");
        return false;
    }
    return canvas->moveTile(tiles.at(tileIndex), cells, true);
}

bool Workspace::arrangePageTiles(int pageIndex, const QList<QPair<int, QRect>> &placements, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    QList<QPair<Tile *, QRect>> mapped;
    mapped.reserve(placements.size());
    for (const auto &[idx, rect] : placements) {
        if (idx < 0 || idx >= tiles.size()) {
            if (error) *error = tr("控件序号 %1 超出范围").arg(idx);
            return false;
        }
        mapped.append({tiles.at(idx), rect});
    }
    return canvas->arrangeTiles(mapped, true);
}

bool Workspace::arrangePagePreset(int pageIndex, const QString &preset, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    const int n = int(tiles.size());
    if (n == 0)
        return true;

    const int vpH = canvas->parentWidget() ? canvas->parentWidget()->height() : 500;
    const int totalRows = qMax(48, vpH / TileCanvas::kRowHeight);
    QList<QPair<Tile *, QRect>> plan;
    plan.reserve(n);

    const QString mode = preset.trimmed().toLower();
    if (mode == QLatin1String("top_bottom")) {
        const int eachH = qMax(16, totalRows / n);
        int y = 0;
        for (int i = 0; i < n; ++i) {
            const int h = qMax(tiles.at(i)->minimumGridSize().height(),
                               (i == n - 1) ? qMax(eachH, totalRows - y) : eachH);
            plan.append({tiles.at(i), QRect(0, y, TileCanvas::kColumns, h)});
            y += h;
        }
    } else if (mode == QLatin1String("left_right") && n >= 2) {
        const int leftW = TileCanvas::kColumns / 2;
        const int rightW = TileCanvas::kColumns - leftW;
        plan.append({tiles.at(0), QRect(0, 0, leftW, qMax(tiles.at(0)->minimumGridSize().height(), totalRows))});
        const int rightCount = n - 1;
        const int eachH = qMax(16, totalRows / rightCount);
        int y = 0;
        for (int i = 1; i < n; ++i) {
            const int h = qMax(tiles.at(i)->minimumGridSize().height(),
                               (i == n - 1) ? qMax(eachH, totalRows - y) : eachH);
            plan.append({tiles.at(i), QRect(leftW, y, rightW, h)});
            y += h;
        }
    } else if (mode == QLatin1String("focus_first") && n >= 2) {
        const int mainW = 160;
        const int sideW = TileCanvas::kColumns - mainW;
        plan.append({tiles.at(0), QRect(0, 0, mainW, qMax(tiles.at(0)->minimumGridSize().height(), totalRows))});
        const int sideCount = n - 1;
        const int eachH = qMax(16, totalRows / sideCount);
        int y = 0;
        for (int i = 1; i < n; ++i) {
            const int h = qMax(tiles.at(i)->minimumGridSize().height(),
                               (i == n - 1) ? qMax(eachH, totalRows - y) : eachH);
            plan.append({tiles.at(i), QRect(mainW, y, sideW, h)});
            y += h;
        }
    } else {
        // 默认 "grid" 均匀网格
        const int cols = (n <= 1) ? 1 : (n <= 4 ? 2 : 3);
        const int rows = (n + cols - 1) / cols;
        const int baseW = TileCanvas::kColumns / cols;
        const int rowH = qMax(20, totalRows / rows);
        int y = 0;
        for (int r = 0; r < rows; ++r) {
            int maxRowH = rowH;
            for (int c = 0; c < cols; ++c) {
                const int idx = r * cols + c;
                if (idx >= n) break;
                maxRowH = qMax(maxRowH, tiles.at(idx)->minimumGridSize().height());
            }
            int x = 0;
            for (int c = 0; c < cols; ++c) {
                const int idx = r * cols + c;
                if (idx >= n) break;
                const int w = (c == cols - 1 || idx == n - 1) ? (TileCanvas::kColumns - x) : baseW;
                plan.append({tiles.at(idx), QRect(x, y, w, maxRowH)});
                x += w;
            }
            y += maxRowH;
        }
    }

    return canvas->arrangeTiles(plan, true);
}

bool Workspace::updateTileAt(int pageIndex, int tileIndex, const QString &newTitle, const QJsonObject &settingsPatch,
                             bool mergeSettings, QString *error)
{
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    if (tileIndex < 0 || tileIndex >= tiles.size()) {
        if (error) *error = tr("控件序号无效");
        return false;
    }
    Tile *tile = tiles.at(tileIndex);
    QJsonObject json = tile->toJson();
    if (!newTitle.trimmed().isEmpty())
        json.insert(QStringLiteral("title"), newTitle.trimmed());
    if (!settingsPatch.isEmpty() || !mergeSettings) {
        if (mergeSettings) {
            QJsonObject merged = json.value(QStringLiteral("settings")).toObject();
            for (auto it = settingsPatch.begin(); it != settingsPatch.end(); ++it)
                merged.insert(it.key(), it.value());
            json.insert(QStringLiteral("settings"), merged);
        } else {
            json.insert(QStringLiteral("settings"), settingsPatch);
        }
    }
    tile->loadJson(json);
    return true;
}

bool Workspace::syncSliderAt(int page, int index, const QString &type, double value)
{
    auto *canvas = canvasAt(page);
    auto *control = canvas ? qobject_cast<SliderTile *>(canvas->tiles().value(index)) : nullptr;
    return control && control->typeName() == type && control->syncDisplayValue(value);
}

bool Workspace::operateTileAt(int pageIndex, int tileIndex, const QJsonValue &value, QString *error)
{
    TileCanvas *canvas = canvasAt(pageIndex < 0 ? currentPageIndex() : pageIndex);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    if (tileIndex < 0 || tileIndex >= tiles.size()) {
        if (error) *error = tr("控件序号无效");
        return false;
    }
    return tiles.at(tileIndex)->operate(value, error);
}

bool Workspace::removeTileAt(int pageIndex, int tileIndex, QString *error)
{
    if (m_layoutLocked) {
        if (error) *error = tr("工作台布局已锁定");
        return false;
    }
    const int targetPage = pageIndex < 0 ? currentPageIndex() : pageIndex;
    TileCanvas *canvas = canvasAt(targetPage);
    if (!canvas) {
        if (error) *error = tr("页面序号无效");
        return false;
    }
    const auto &tiles = canvas->tiles();
    if (tileIndex < 0 || tileIndex >= tiles.size()) {
        if (error) *error = tr("控件序号无效");
        return false;
    }
    canvas->closeTile(tiles.at(tileIndex));
    return true;
}

bool Workspace::undoLayout()
{
    if (!m_layoutHistory || !m_layoutHistory->canUndo())
        return false;
    m_layoutHistory->undo();
    return true;
}

bool Workspace::redoLayout()
{
    if (!m_layoutHistory || !m_layoutHistory->canRedo())
        return false;
    m_layoutHistory->redo();
    return true;
}

// A workspace group carries pages only. Device settings, functions and acquisition
// history belong to the connection and must survive a group change.
namespace {
QJsonObject sharedPages(const QJsonObject &layout)
{
    QJsonArray pages;
    for (auto v : layout.value("pages").toArray()) {
        const auto page = v.toObject();
        QJsonArray tiles;
        for (auto t : page.value("tiles").toArray()) {
            auto tile = t.toObject();
            for (auto key : {"index", "minW", "minH", "floating", "on"})
                tile.remove(key);
            tiles.append(tile);
        }
        pages.append(QJsonObject{{"name", page.value("name")}, {"screen", page.value("screen").toBool()}, {"tiles", tiles}});
    }
    return {{"pages", pages}, {"layoutLocked", layout.value("layoutLocked").toBool()},
            {"windowFrames", layout.value("windowFrames").toInt(5000)},
            {"paused", layout.value("paused").toBool()},
            {"currentPage", layout.value("currentPage").toInt()}};
}

QString pageRevision(const QJsonObject &state)
{
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(state).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}
}

void Workspace::loadPageState(const QJsonObject &state)
{
    const auto pages = state.value("pages").toArray();
    if (pages.isEmpty()) return;
    const bool enabled = updatesEnabled();
    setUpdatesEnabled(false);
    setLayoutLocked(false);
    removeAllPages();
    for (auto value : pages) {
        const auto page = value.toObject();
        addPage(page.value("name").toString());
        if (auto *canvas = currentCanvas()) canvas->setScreen(page.value("screen").toBool());
        addTilesFromJson(page.value("tiles").toArray());
    }
    switchToPage(state.value("currentPage").toInt());
    setLayoutLocked(state.value("layoutLocked").toBool());
    m_window->setSize(state.value("windowFrames").toInt(5000));
    if (m_window->isPaused() != state.value("paused").toBool()) m_window->setPaused(state.value("paused").toBool());
    setUpdatesEnabled(enabled);
}

bool Workspace::syncRemotePages(const QJsonObject &args, QString *error)
{
    if (args.contains("preview")) {
        if (!currentCanvas() || args.value("page").toInt(-1) != currentPageIndex() || m_layoutLocked)
            return false;
        currentCanvas()->previewRemote(args.value("preview").toObject());
        return true;
    }
    const auto before = sharedPages(pageState());
    const auto after = sharedPages(args.value("layout").toObject());
    auto fail = [error](const QString &message) {
        if (error) *error = message;
        return false;
    };
    if (pageRevision(before) != args.value("base").toString())
        return fail(tr("工作台已更新，请在最新布局上重试"));
    const auto pages = after.value("pages").toArray();
    const int selected = after.value("currentPage").toInt();
    if (pages.isEmpty() || pages.size() > 128 || selected < 0 || selected >= pages.size())
        return fail(tr("远端页面无效"));
    const auto old = before.value("pages").toArray();
    bool rebuild = pages.size() != old.size();
    int count = 0;
    for (int p = 0; p < pages.size(); ++p) {
        const auto tiles = pages.at(p).toObject().value("tiles").toArray();
        const auto previous = old.at(p).toObject().value("tiles").toArray();
        if (tiles.size() != previous.size()) rebuild = true;
        for (int t = 0; t < tiles.size(); ++t) {
            const auto tile = tiles.at(t).toObject();
            const int x = tile.value("x").toInt(-1), y = tile.value("y").toInt(-1);
            const int w = tile.value("w").toInt(), h = tile.value("h").toInt();
            if (++count > 2048 || x < 0 || y < 0 || y > 100000 || w < 1 || w > TileCanvas::kColumns
                || x > TileCanvas::kColumns - w || h < 1 || h > 10000 || tile.value("type").toString().isEmpty())
                return fail(tr("远端控件无效"));
            if (tile.value("type") != previous.at(t).toObject().value("type")) rebuild = true;
        }
    }
    if (!args.contains("incoming") && m_layoutLocked && pages != old)
        return fail(tr("服务端工作台已锁定"));
    if (rebuild) {
        loadPageState(after);
        return true;
    }
    // Keep live plots, focus and undo history for edits that don't change the tile list.
    for (int p = 0; p < pages.size(); ++p) {
        const auto page = pages.at(p).toObject(), prev = old.at(p).toObject();
        if (page == prev) continue;
        m_tabBar->setTabText(p, page.value("name").toString());
        auto *canvas = canvasAt(p);
        canvas->setScreen(page.value("screen").toBool());
        const auto tiles = page.value("tiles").toArray();
        const auto previous = prev.value("tiles").toArray();
        for (int t = 0; t < tiles.size(); ++t) {
            const auto tile = tiles.at(t).toObject(), prior = previous.at(t).toObject();
            if (tile == prior) continue;
            const QRect cells(tile.value("x").toInt(), tile.value("y").toInt(),
                              tile.value("w").toInt(), tile.value("h").toInt());
            auto *widget = canvas->tiles().at(t);
            if (widget->gridRect() != cells) syncTilePosition(p, t, cells);
            auto settings = tile.value("settings").toObject(), priorSettings = prior.value("settings").toObject();
            if (settings == priorSettings && tile.value("title") == prior.value("title")) continue;
            const auto value = settings.take("value");
            priorSettings.remove("value");
            if (value.isDouble() && settings == priorSettings && tile.value("title") == prior.value("title")
                && syncSliderAt(p, t, tile.value("type").toString(), value.toDouble())) continue;
            widget->loadJson(tile);
        }
    }
    m_window->setSize(after.value("windowFrames").toInt(5000));
    if (m_window->isPaused() != after.value("paused").toBool()) m_window->setPaused(after.value("paused").toBool());
    if (selected != currentPageIndex()) switchToPage(selected);
    if (isLayoutLocked() != after.value("layoutLocked").toBool()) setLayoutLocked(after.value("layoutLocked").toBool());
    return true;
}

bool Workspace::selectWorkspaceGroup(bool remote)
{
    if (!m_groupBox || m_groupBox->isHidden()) return !remote;
    m_groupBox->setCurrentIndex(remote ? 1 : 0);
    return remote == !m_localPages.isEmpty();
}

void Workspace::attachRemoteWorkspace(RemoteVelixSource *source)
{
    struct Sync {
        QJsonObject server, applied;
        QJsonArray serverCommands;
        bool hasServerCommands = false;
        bool busy = false, reload = false, previewPending = false, sentPreview = false;
        int generation = 0;
    };
    auto sync = std::make_shared<Sync>();
    m_groupBox = new QComboBox(this);
    m_groupBox->addItems({tr("本地"), tr("远端")});
    m_groupBox->setToolTip(tr("本地页面独立保存，远端页面与现场 Velix 双向同步"));
    m_header->insertWidget(2, m_groupBox);
    m_groupBox->hide();
    connect(m_groupBox, &QComboBox::currentIndexChanged, this, [this, sync, source](int index) {
        ++sync->generation;
        sync->busy = sync->reload = sync->previewPending = sync->sentPreview = false;
        if (index == 1 && !sync->server.isEmpty()) {
            m_localPages = pageState();
            if (m_commands && !m_hasLocalCommands) {
                m_localCommands = m_commands->toJson();
                m_hasLocalCommands = true;
            }
            if (m_commands && sync->hasServerCommands)
                m_commands->loadJson(sync->serverCommands);
            loadPageState(sync->server);
            if (!source->writable()) setLayoutLocked(true);
            sync->applied = sharedPages(pageState());
        } else if (!m_localPages.isEmpty()) {
            if (m_commands && m_hasLocalCommands) {
                m_commands->loadJson(m_localCommands);
                m_localCommands = {};
                m_hasLocalCommands = false;
            }
            const auto local = m_localPages;
            loadPageState(local);
            m_localPages = {};
        }
        emit workspaceGroupChanged(remoteGroupSelected());
    });
    connect(source, &RemoteVelixSource::sessionClosed, this, [this, sync] {
        m_groupBox->setCurrentIndex(0);
        m_groupBox->hide();
        sync->server = {};
        sync->serverCommands = {};
        sync->hasServerCommands = false;
        if (m_commands && m_hasLocalCommands) {
            m_commands->loadJson(m_localCommands);
            m_localCommands = {};
            m_hasLocalCommands = false;
        }
    });
    connect(source, &RemoteVelixSource::snapshotReceived, this, [this, source, sync](const QJsonObject &snapshot) {
        if (snapshot.contains(QStringLiteral("commands"))) {
            const QJsonArray incomingCommands = snapshot.value(QStringLiteral("commands")).toArray();
            const bool changed = !sync->hasServerCommands || incomingCommands != sync->serverCommands;
            sync->serverCommands = incomingCommands;
            sync->hasServerCommands = true;
            if (changed && !m_localPages.isEmpty() && m_commands)
                m_commands->loadJson(incomingCommands);
        }
        const auto layout = snapshot.value("workspace").toObject();
        if (layout.value("pages").toArray().isEmpty() || sync->busy) return;
        auto incoming = sharedPages(layout);
        if (!source->writable()) incoming.insert("layoutLocked", true);
        if (m_localPages.isEmpty()) {
            sync->server = incoming;
            if (m_groupBox->isHidden()) {
                m_groupBox->show();
                selectWorkspaceGroup(true);
            }
            return;
        }
        auto *canvas = currentCanvas();
        const auto drag = canvas ? canvas->dragPreview() : QJsonObject{};
        // A committed move supersedes its preview. Sending an empty preview
        // first would animate back to the starting cell for one poll interval.
        if (drag.isEmpty() && sync->sentPreview) {
            if (sync->previewPending) return;
            if (sharedPages(pageState()) != sync->applied) sync->sentPreview = false;
        }
        if (!drag.isEmpty() || sync->sentPreview) {
            if (source->writable() && !sync->previewPending && incoming == sync->server) {
                sync->previewPending = true;
                sync->sentPreview = !drag.isEmpty();
                const int generation = sync->generation;
                source->callTool("manage_workspace_page",
                    {{"action", "preview_drag"}, {"page", currentPageIndex()}, {"preview", drag}},
                    [sync, generation](bool, const QString &) {
                        if (generation == sync->generation) sync->previewPending = false;
                    });
            }
            if (!drag.isEmpty() || sync->previewPending) return;
            sync->sentPreview = false;
        }
        if (canvas && currentPageIndex() == layout.value("currentPage").toInt())
            canvas->previewRemote(layout.value("dragPreview").toObject());
        if (QApplication::mouseButtons() || QApplication::activeModalWidget() || QApplication::activePopupWidget()) return;
        const auto local = sharedPages(pageState());
        const bool changed = local != sync->applied;
        if (sync->reload || incoming != sync->server || (changed && !source->writable())) {
            if (changed && !sync->reload && incoming != sync->server && local != incoming)
                QToolTip::showText(m_groupBox->mapToGlobal(QPoint()), tr("两端同时编辑，已采用服务端最新布局"), m_groupBox);
            if (sync->reload || !syncRemotePages({{"incoming", true}, {"layout", incoming}, {"base", pageRevision(local)}}, nullptr))
                loadPageState(incoming);
            if (!source->writable()) setLayoutLocked(true);
            sync->applied = sharedPages(pageState());
            sync->server = incoming;
            sync->reload = false;
        } else if (changed) {
            sync->busy = true;
            const int generation = sync->generation;
            source->callTool("manage_workspace_page",
                {{"action", "sync_pages"}, {"base", pageRevision(sync->server)}, {"layout", local}},
                [guard = QPointer<Workspace>(this), sync, local, generation](bool ok, const QString &message) {
                    if (!guard || generation != sync->generation) return;
                    sync->busy = false;
                    if (ok) {
                        sync->server = sync->applied = local;
                    } else {
                        sync->reload = true;
                        QToolTip::showText(guard->mapToGlobal(QPoint()), message, guard);
                    }
                });
        }
    });
}
