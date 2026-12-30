#include "automation/choiceapi.h"
#include "ui/mainwindow.h"
#include "automation/describe.h"
#include "ui/variableprompt.h"
#include "data/perfmonitor.h"
#include "ui/ambientrenderer.h"
#include "ui/connectionpopover.h"

#include "ui/glowfader.h"

#include "comm/replaysource.h"
#include "comm/remotevelixsource.h"
#include "comm/serverbridge.h"
#include "ui/agentpanel.h"
#include "ai/mcpbridge.h"
#include "data/plugincrashguard.h"
#include "data/pluginpackage.h"
#include "ui/pluginmanager.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QLineEdit>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QMenu>
#include <QMouseEvent>
#include <QFontDatabase>
#include <QSaveFile>
#include <QIcon>
#include <QJsonDocument>
#include <QLabel>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QProgressDialog>
#include "comm/appupdater.h"
#include <QPushButton>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionToolBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWindow>
#include <QUuid>


#include <cmath>
#include <optional>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "automation/flowrunner.h"
#include "automation/rule.h"
#include "comm/updatechecker.h"
#include "comm/customprotocolstore.h"
#include "comm/modbussource.h"
#include "comm/filetransfer.h"
#include "data/channelstore.h"
#include "data/channelsender.h"
#include "comm/csvsource.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/safeconfigfile.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/terminalscreen.h"
#include "data/timewindow.h"
#include "data/frametime.h"
#include "ui/appearancedialog.h"
#include "ui/settingsdialog.h"
#include "ui/shortcutdialog.h"
#include "ui/imageeffects.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#include "ui/macaudio.h"
#endif
#ifdef Q_OS_WIN
#include "ui/winwindow.h"
#include "ui/winaudio.h"
#endif
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/channelprofilesdialog.h"
#include "ui/connection/modbuspanel.h"
#ifdef VELIX_HAS_RTT
#include "ui/connection/rttpanel.h"
#include "ui/connection/memorypanel.h"
#endif
#include "ui/connection/canpanel.h"
#ifdef VELIX_HAS_SERIALBUS
#include "ui/connection/canbuspanel.h"
#endif
#include "ui/connection/mqttpanel.h"
#include "ui/connection/networkpanels.h"
#include "ui/connection/replaypanel.h"
#include "ui/connection/remotevelixpanel.h"
#include "ui/connection/csvpanel.h"
#include "ui/matcheditor.h"
#include "ui/shortcuts.h"
#include "ui/waveformview.h"
#include "ui/connection/serialpanel.h"
#include "ui/connection/simulatedpanel.h"
#ifdef VELIX_HAS_WEBSOCKETS
#include "ui/connection/websocketpanel.h"
#endif
#ifdef VELIX_HAS_LIBSSH
#include "ui/connection/sshpanel.h"
#endif
#include "ui/consoletile.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/elidedlabel.h"
#include "ui/sidebar.h"
#include "ui/soundplayer.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/workspace.h"
#include "ui/helptext.h"
#include "ui/logsettings.h"
#include "data/applog.h"
#include "data/userdirectory.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <utility>

namespace {

// 这个工具栏项始终是一个空白占位。状态作为子控件画在剩余空间里，
// 文字、进度条出现或消失时都不参与工具栏的最小尺寸和高度计算。
class ToolbarTaskSpace : public QWidget
{
public:
    ToolbarTaskSpace(QWidget *parent, QWidget *controls)
        : QWidget(parent), task(new QWidget(this)), m_controls(controls)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        if (controls)
            controls->installEventFilter(this);
    }

    QWidget *const task;

    void positionTask()
    {
        // 按实际按钮边界裁出可用区域，样式已留出的空间不重复扣除。
        int right = width();
        if (m_controls && !m_controls->isHidden())
            right = qMin(right, m_controls->x() - x());
        const int available = qMax(0, right - 8);
        const int taskWidth = qMin(available, 336);
        task->setGeometry(available - taskWidth, 0, taskWidth, height());
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (obj == m_controls && (event->type() == QEvent::Move || event->type() == QEvent::Resize
                                 || event->type() == QEvent::Show || event->type() == QEvent::Hide))
            positionTask();
        return QWidget::eventFilter(obj, event);
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        positionTask();
    }

    void moveEvent(QMoveEvent *event) override
    {
        QWidget::moveEvent(event);
        positionTask();
    }

private:
    QPointer<QWidget> m_controls;
};

#ifdef Q_OS_WIN
constexpr int kWinControlButtonWidth = 46;
constexpr int kWinControlsWidth = kWinControlButtonWidth * 3;

// Windows 自定义标题栏右上角的三个按钮(最小化 / 最大化还原 / 关闭)：
// 底色和 hover / pressed 交给 theme.qss，矢量线条按当前主题色绘制，任意 DPI 下保持 1px 清晰
class WinCaptionButton : public QToolButton
{
public:
    enum class Kind { Minimize, Maximize, Close };

    WinCaptionButton(Kind kind, QWidget *parent)
        : QToolButton(parent), m_kind(kind)
    {
        setObjectName(kind == Kind::Close ? QStringLiteral("winClose") : QStringLiteral("winControl"));
        setFocusPolicy(Qt::NoFocus);
        setFixedWidth(kWinControlButtonWidth);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    }

    void setMaximized(bool maximized)
    {
        if (m_maximized == maximized)
            return;
        m_maximized = maximized;
        setToolTip(maximized ? MainWindow::tr("向下还原") : MainWindow::tr("最大化"));
        update();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QToolButton::paintEvent(event);
        QPainter painter(this);
        const bool hovered = underMouse();
        const QColor color = (m_kind == Kind::Close && (hovered || isDown()))
                                 ? Theme::color(QStringLiteral("onAccent"))
                                 : Theme::color(hovered ? QStringLiteral("text") : QStringLiteral("iconText"));
        QPen pen(color, 1.0);
        pen.setCosmetic(false);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        const qreal cx = width() * 0.5;
        const qreal cy = height() * 0.5;
        if (m_kind == Kind::Minimize) {
            const qreal y = std::floor(cy) + 0.5;
            painter.drawLine(QPointF(cx - 5.0, y), QPointF(cx + 5.0, y));
        } else if (m_kind == Kind::Maximize) {
            if (!m_maximized) {
                const QRectF box(std::floor(cx - 4.5) + 0.5, std::floor(cy - 4.5) + 0.5, 9.0, 9.0);
                painter.drawRect(box);
            } else {
                // 向下还原：前后错开两个小方框，后面那个只露出上边和右边
                const qreal x = std::floor(cx - 5.0) + 0.5;
                const qreal y = std::floor(cy - 3.0) + 0.5;
                painter.drawRect(QRectF(x, y, 7.0, 7.0));
                painter.drawLine(QPointF(x + 2.0, y - 2.0), QPointF(x + 9.0, y - 2.0));
                painter.drawLine(QPointF(x + 9.0, y - 2.0), QPointF(x + 9.0, y + 5.0));
                painter.drawLine(QPointF(x + 7.0, y + 5.0), QPointF(x + 9.0, y + 5.0));
                painter.drawLine(QPointF(x + 2.0, y - 2.0), QPointF(x + 2.0, y));
            }
        } else {
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(QPen(color, 1.15, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(cx - 4.5, cy - 4.5), QPointF(cx + 4.5, cy + 4.5));
            painter.drawLine(QPointF(cx + 4.5, cy - 4.5), QPointF(cx - 4.5, cy + 4.5));
        }
    }

private:
    Kind m_kind;
    bool m_maximized = false;
};
#endif

}  // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_decoder(new StreamDecoder(this))
    // 缓冲区大小在「设置」→「数据」里改，存在系统设置里(不跟布局走：它看的是这台电脑的内存)
    , m_store(new ChannelStore(QSettings().value(QStringLiteral("data/bufferFrames"),
                                                 qlonglong(ChannelStore::kDefaultCapacity)).toLongLong(), this))
    , m_functions(new FunctionManager(m_store, this))
    , m_channelSender(new ChannelSender(m_store, this))
    , m_commands(new CommandStore(this))
    , m_automation(new Automation::AutomationStore(this))
    , m_ruleEngine(new Automation::RuleEngine(this))
    , m_runner(new Automation::FlowRunner(this))
    , m_files(new FileStore(this))
    , m_recorder(new Recorder(this))
    , m_profiles(new Automation::ProfileStore(m_automation, m_files, m_commands, this))
{
    m_runner->setCommandStore(m_commands);  // 流程里的 send 可以直接写指令台里指令的名字
    m_runner->setFileStore(m_files);        // 计算校验、文件操作、遍历文件夹都要查文件区
    Automation::setChoiceSourceFiles(m_files);  // 变量可选值「文件区的文件夹」跟着文件区实时变
    // 自动化的「通道数值」条件、算式里的 ch() 按通道名读数据中心：frame 负数取最新的有效值(往回最多找 10000 帧)。
    // 名字找不到再按地址(Modbus 40001)、设备给的名字找：侧边栏改了名，写地址的流程照样能用
    const Automation::ChannelReader readChannel = [this](const QString &name, qint64 frame) -> std::optional<double> {
        const int index = m_store->findChannel(name);
        if (index < 0)
            return std::nullopt;
        if (frame >= 0) {
            const float value = m_store->valueAt(index, frame);
            return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
        }
        const qint64 newest = m_store->totalFrames() - 1;
        const qint64 oldest = qMax(m_store->sessionStart(), qMax(m_store->totalFrames() - m_store->bufferedFrames(), newest - 10000));
        for (qint64 f = newest; f >= oldest; --f) {
            const float value = m_store->valueAt(index, f);
            if (std::isfinite(value))
                return value;
        }
        return std::nullopt;
    };
    m_ruleEngine->setChannelReader(readChannel);
    MatchEditor::setChannelNameProvider([this] {
        QStringList names;
        for (int i = 0; i < m_store->count(); ++i)
            names.append(m_store->channel(i).name);
        names.removeDuplicates();
        return names;
    });
    m_runner->setChannelReader(readChannel);
    // function 里 ctx.var("名字")：最近一次运行流程时的值(流程用「设变量」改阈值、切阶段，function 跟着变)；
    // 没运行过的变量用「变量」里设的值
    // function 最长延时：默认放到后台线程算，输出最多落后 200 ms(设置 → 数据 里改；0 = 当场算)
    m_functions->setMaxDelayMs(QSettings().value(QStringLiteral("functions/maxDelayMs"),
                                                 FunctionManager::kDefaultMaxDelayMs).toInt());
    // 服务器转发：设备的数据上传、服务器下发的命令转给设备(「设置」→「服务器」)
    m_bridge = new ServerBridge(m_store, this);
    m_bridge->setRpcHandler([this](const QString &tool, const QJsonObject &arguments, ServerBridge::RpcDone done) {
        if (tool == QLatin1String("list_tools")) {
            QJsonArray list;
            for (const Ai::ToolSpec &spec : Ai::defaultTools())
                list.append(QJsonObject{{QStringLiteral("name"), spec.name}, {QStringLiteral("description"), spec.description}});
            done(true, QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact)));
            return;
        }
        m_console->appendInfo(tr("服务器远程调用：%1").arg(tool));
        const Ai::ToolCall call{QStringLiteral("bridge"), tool, arguments};
        Ai::executeTool(call, makeAgentHost(), [done = std::move(done)](Ai::ToolResult res) {
            done(res.ok, res.output);
        });
    });
    connect(m_bridge, &ServerBridge::commandReceived, this, [this](const QByteArray &data) {
        QByteArray body = data;
        while (body.endsWith('\n') || body.endsWith('\r'))
            body.chop(1);
        m_console->appendInfo(tr("服务器下发：%1").arg(Command::escapeForDisplay(body)));
        sendBytes(data, Command::escapeForDisplay(body));
    });
    connect(m_bridge, &ServerBridge::stateChanged, this, [this] {
        if (!m_bridgeLabel)
            return;
        const auto state = m_bridge->state();
        m_bridgeLabel->setVisible(state != ServerBridge::State::Off);
        m_bridgeLabel->setText(state == ServerBridge::State::Connected ? tr("☁ 服务器已连接")
                               : state == ServerBridge::State::Connecting ? tr("☁ 正在连服务器…")
                                                                          : tr("☁ 服务器没连上"));
        m_bridgeLabel->setToolTip(m_bridge->stateText());
    });
    // function 后台跳帧：每一次都攒进 m_skipLog，每秒汇总一行写进运行日志(见 flushSkipLog)；
    // 命令行一分钟提示一次，免得刷屏
    connect(m_functions, &FunctionManager::framesSkipped, this,
            [this](qint64 firstFrame, int count, int waitedMs, const QStringList &functions) {
        SkipLog &log = m_skipLog;
        log.count += count;
        if (firstFrame >= 0) {
            log.firstFrame = log.firstFrame < 0 ? firstFrame : qMin(log.firstFrame, firstFrame);
            log.lastFrame = qMax(log.lastFrame, firstFrame + count - 1);
        } else {
            log.idleCount += count;
        }
        log.maxWaitMs = qMax(log.maxWaitMs, waitedMs);
        for (const QString &name : functions) {
            if (!log.functions.contains(name))
                log.functions << name;
        }
        m_skippedFunctionFrames += count;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString key = QStringLiteral("function-skip");
        if (now - m_perfHinted.value(key, 0) < 60000)
            return;
        m_perfHinted.insert(key, now);
        m_console->appendInfo(tr("function 后台计算跟不上，已跳过 %L1 帧(这些帧的输出为空)。"
                                 "可简化脚本，或在「设置」→「数据」中调大「function 最长延时」")
                                  .arg(m_skippedFunctionFrames));
        m_skippedFunctionFrames = 0;
    });
    m_functions->setVariableSource([this] {
        FunctionVariables variables;
        const Automation::Variables &globals = m_automation->variables();
        for (auto it = globals.cbegin(); it != globals.cend(); ++it)
            variables.insert(it.key(), it.value());
        const Automation::Variables &running = m_runner->variables();  // 流程里的值优先
        for (auto it = running.cbegin(); it != running.cend(); ++it)
            variables.insert(it.key(), it.value());
        return variables;
    });
    m_channelSender->setCommandStore(m_commands);
    QSettings sendSettings;
    ChannelSender::Config sendConfig;
    sendConfig.channelName = sendSettings.value(QStringLiteral("channelSend/name")).toString();
    sendConfig.format = sendSettings.value(QStringLiteral("channelSend/format"), sendConfig.format).toString();
    sendConfig.intervalMs = sendSettings.value(QStringLiteral("channelSend/intervalMs"), 20).toInt();
    sendConfig.commandId = sendSettings.value(QStringLiteral("channelSend/commandId")).toString();
    sendConfig.mode = sendSettings.value(QStringLiteral("channelSend/mode")).toString() == QLatin1String("follow")
                          ? ChannelSender::Config::Mode::FollowData : ChannelSender::Config::Mode::Interval;
    m_channelSender->setConfig(sendConfig);
    m_channelSenders.insert(QStringLiteral("default"), m_channelSender);
    m_channelSendProfiles = sendSettings.value(QStringLiteral("channelSend/profiles")).toJsonArray();
    if (m_channelSendProfiles.isEmpty()) {
        m_channelSendProfiles.append(QJsonObject{{"id", "default"}, {"name", tr("默认发送配置")},
            {"channel", sendConfig.channelName}, {"format", sendConfig.format},
            {"intervalMs", sendConfig.intervalMs}, {"commandId", sendConfig.commandId},
            {"mode", sendConfig.mode == ChannelSender::Config::Mode::FollowData ? "follow" : "interval"}});
    } else {
        for (const QJsonValue &value : m_channelSendProfiles) {
            const QJsonObject profile = value.toObject();
            const QString id = profile.value("id").toString();
            if (id.isEmpty() || m_channelSenders.contains(id)) continue;
            auto *sender = new ChannelSender(m_store, this);
            sender->setCommandStore(m_commands);
            ChannelSender::Config config;
            config.channelName = profile.value("channel").toString();
            config.format = profile.value("format").toString(config.format);
            config.intervalMs = profile.value("intervalMs").toInt(20);
            config.commandId = profile.value("commandId").toString();
            config.mode = profile.value("mode").toString() == QLatin1String("follow")
                              ? ChannelSender::Config::Mode::FollowData : ChannelSender::Config::Mode::Interval;
            sender->setConfig(config);
            sender->setEchoLabel(profile.value("name").toString());
            m_channelSenders.insert(id, sender);
        }
        const QJsonObject defaultProfile = m_channelSendProfiles.first().toObject();
        if (defaultProfile.value("id").toString() == QLatin1String("default")) {
            ChannelSender::Config config;
            config.channelName = defaultProfile.value("channel").toString();
            config.format = defaultProfile.value("format").toString(config.format);
            config.intervalMs = defaultProfile.value("intervalMs").toInt(20);
            config.commandId = defaultProfile.value("commandId").toString();
            config.mode = defaultProfile.value("mode").toString() == QLatin1String("follow")
                              ? ChannelSender::Config::Mode::FollowData : ChannelSender::Config::Mode::Interval;
            m_channelSender->setConfig(config);
        }
    }
    setWindowTitle(tr("Velix 上位机"));

    // 连接方式：工具栏最左边的下拉框按这个顺序列出。加新的连接方式在这里加一行
    m_panels = {new SerialPanel(this), new TcpClientPanel(this), new TcpServerPanel(this), new UdpPanel(this)};
#ifdef VELIX_HAS_WEBSOCKETS
    m_panels.append(new WebSocketPanel(this));  // 装了 Qt WebSockets 模块才有
#endif
    m_panels.append(new MqttPanel(this));
    m_panels.append(new ModbusPanel(this));
    m_panels.append(new CanPanel(this));  // USB-CAN 适配器(SLCAN 虚拟串口)
#ifdef VELIX_HAS_SERIALBUS
    m_panels.append(new CanBusPanel(this));  // CAN 卡(Qt SerialBus：PCAN、Vector、SocketCAN……)
#endif
#ifdef VELIX_HAS_RTT
    m_panels.append(new RttPanel(this));  // J-Link RTT(网页版没有)
    m_panels.append(new MemoryPanel(this));  // J-Link 读内存里的变量
#endif
#ifdef VELIX_HAS_LIBSSH
    m_panels.append(new SshPanel(this));  // 装了 libssh 才有
#endif
    m_panels.append(new ReplayPanel(this));
    m_panels.append(new RemoteVelixPanel(this));
    m_panels.append(new CsvPanel(this));
    m_panels.append(new SimulatedPanel(this));
    resize(1200, 760);

    // 窗口毛玻璃(macOS、Windows 11)：窗口必须在创建之前就设成「可以透明」(WA_TranslucentBackground)，
    // 建好以后再改不了。所以开关是在启动时看的：打开开关后要重启程序才生效(外观对话框里有提示)
    if (Theme::glassSupported() && Theme::settings().systemGlass) {
        setAttribute(Qt::WA_TranslucentBackground);
        Theme::setGlassReady(true);
    }

    setupToolBar();
    setupCentralArea();
    registerChoiceApis();
    setupStatusBar();
    connectDataFlow();
    setupShortcuts();
    setupCommands();

    m_ambientRenderer = new AmbientRenderer(this);
    connect(m_ambientRenderer, &AmbientRenderer::frameReady, this, [this](QImage image) {
        m_ambientBackground = QPixmap::fromImage(std::move(image));
        update(); m_toolBar->update();
    });
    m_ambientClock.start();
    m_ambientTimer = new QTimer(this);
    m_ambientTimer->setInterval(66);
    connect(m_ambientTimer, &QTimer::timeout, this, [this] {
        const double elapsed = m_ambientClock.restart() / 1000.0;
        if (!isVisible() || isMinimized()) return;
        const double speed = 0.04 + Theme::settings().ambientSpeed * 0.003;
        m_ambientPhase += qMin(elapsed, 0.25) * speed;
        m_ambientRenderer->request(Theme::ambientRequest(m_ambientPhase / speed, size() * devicePixelRatioF()));
    });
    syncAmbientBackground();

    // 外观变了(换了背景图、调了暗化、开关毛玻璃)：重画一遍窗口底层，光晕颜色也跟着新配色换
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this] {
        syncAmbientBackground();
        updateGlass();
        updateBrandGlow();
        updateRecordButton();
        update();
    });
    updateGlass();  // 启动时按保存的设置显示 / 藏起毛玻璃

    restoreState();

    // 本地 MCP 服务：让外部 AI(Antigravity、Claude Code、Cursor 等)通过 127.0.0.1 直接调用 Velix 工具
    m_mcpBridge = new Ai::McpBridgeServer(this);
    m_mcpBridge->setHostProvider([this] { return makeAgentHost(); });
#ifndef __EMSCRIPTEN__
    m_mcpBridge->setConfig(Ai::McpBridgeServer::Config::load());
#else
    // 网页版(Qt WebAssembly)：自动连回提供本页面的桌面 Velix，同步布局/主题/实时数据并支持双向拖动控制
    QTimer::singleShot(0, this, &MainWindow::initWasmRemoteMode);
#endif

    // 检查更新：启动后等几秒再悄悄查(不跟启动抢网络和时间)，有新版本状态栏右边会出现提示
    m_updates = new UpdateChecker(this);
    connect(m_updates, &UpdateChecker::newVersion, this, [this](const ReleaseInfo &release) {
        m_updateButton->setText(tr("有新版本 %1").arg(release.version));
        m_updateButton->setToolTip(tr("单击查看更新说明并下载"));
        m_updateButton->disconnect();  // 去掉上一次查到时连的(再查一次可能是更新的版本)
        connect(m_updateButton, &QToolButton::clicked, this, [this, release] { showUpdate(release); });
        m_updateButton->show();
    });
#ifndef __EMSCRIPTEN__
    if (QSettings().value(QStringLiteral("checkUpdates"), true).toBool())
        QTimer::singleShot(5000, this, [this] { checkForUpdates(true); });
#endif
    updateConnectionState();

    // 程序退出前保存(关窗口、Cmd+Q 都会走到这里)
    connect(qApp, &QCoreApplication::aboutToQuit, this, &MainWindow::saveState);
    // 录着就退出：CSV 把最后这一点也写进去(录制文件每段都是马上写的，不用管)
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (m_csvStream.isActive()) {
            m_functions->finishPending();  // function 在后台算的最后一点也写进去
            m_csvStream.stop(*m_store, m_workspace->timeWindow()->frameIntervalUs());
        }
    });
}

void MainWindow::syncAmbientBackground()
{
    const auto settings = Theme::settings();
    m_ambientRenderer->invalidate();
    if (settings.ambientBackground) {
        const double speed = 0.04 + settings.ambientSpeed * 0.003;
        m_ambientClock.restart();
        m_ambientRenderer->request(Theme::ambientRequest(m_ambientPhase / speed, size() * devicePixelRatioF()));
        if (settings.ambientMotion) m_ambientTimer->start();
        else m_ambientTimer->stop();
    } else {
        m_ambientTimer->stop();
        m_ambientBackground = {};
    }
}

void MainWindow::updateGlass()
{
    // 启动时没开毛玻璃的话，窗口不是按可以透明的方式建的，加了也看不到，不用管
    if (!Theme::glassReady())
        return;
#ifdef Q_OS_MACOS
    MacWindow::setBehindWindowBlur(this, Theme::glassActive());
#elif defined(Q_OS_WIN)
    WinWindow::setBackdrop(this, Theme::glassActive(), Theme::isDark());
#endif
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    // 动画每帧会跟随新尺寸；静止背景只在缩放停顿后重新生成，避免拉窗口时反复计算。
    const QSize requested = size();
    if (m_ambientTimer && Theme::settings().ambientBackground && !m_ambientTimer->isActive())
        QTimer::singleShot(100, this, [this, requested] {
            if (size() == requested && Theme::settings().ambientBackground && !m_ambientTimer->isActive()) {
                syncAmbientBackground(); update(); m_toolBar->update();
            }
        });
}

void MainWindow::paintEvent(QPaintEvent *event)
{
    if (!Theme::settings().ambientBackground && Theme::backgroundImage().isNull())
        QMainWindow::paintEvent(event);  // 没设背景图：照常，底色由样式表画
    QPainter painter(this);
    paintBackground(painter);
}

void MainWindow::paintBackground(QPainter &painter)
{
    if (Theme::settings().ambientBackground) {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        if (m_ambientBackground.isNull()) painter.fillRect(rect(), Theme::color(QStringLiteral("windowBg")));
        else painter.drawPixmap(rect(), m_ambientBackground);
        painter.restore();
        return;
    }
    const QPixmap &image = Theme::backgroundImage();
    if (image.isNull())
        return;

    // 先取用户在「裁剪」里框的那一块，再按"铺满"缩放：等比放大到盖住整个窗口，多出来的部分裁掉
    // (框的长宽比是按当时的窗口定的，窗口拉长拉扁后两边或上下会再多裁一点)
    const QRectF crop = Theme::settings().imageCrop;
    const int blur = Theme::settings().imageBlur;
    if (m_scaledFor != size() || m_scaledKey != image.cacheKey() || m_scaledCrop != crop || m_scaledBlur != blur) {
        // 先裁剪、模糊(毛玻璃)，再缩放到窗口大小。模糊在缩小的图上做，很快
        const QPixmap part = ImageEffects::blurred(
            crop.isEmpty() ? image
                           : image.copy(QRectF(crop.x() * image.width(), crop.y() * image.height(),
                                               crop.width() * image.width(), crop.height() * image.height())
                                            .toRect()),
            blur);
        m_scaledBackground = part.scaled(size() * devicePixelRatioF(), Qt::KeepAspectRatioByExpanding,
                                         Qt::SmoothTransformation);
        m_scaledBackground.setDevicePixelRatio(devicePixelRatioF());
        m_scaledFor = size();
        m_scaledKey = image.cacheKey();
        m_scaledCrop = crop;
        m_scaledBlur = blur;
    }

    const QSizeF shown = m_scaledBackground.deviceIndependentSize();
    painter.drawPixmap(QPointF((width() - shown.width()) / 2, (height() - shown.height()) / 2), m_scaledBackground);

    // 暗化：盖一层窗口背景色。夜间是深色，图变暗；白天是浅色，图变淡。都是为了让上面的字看得清
    QColor veil = Theme::color(QStringLiteral("windowBg"));
    veil.setAlphaF(qBound(0, Theme::settings().imageDim, 90) / 100.0);
    painter.fillRect(rect(), veil);
}

void MainWindow::processCsvFunctions(const CsvImport::Result &data, bool appendFrames)
{
    const double secondsPerFrame = data.intervalUs * 1e-6;
    for (int i = 0; i < data.frames.size();) {
        const int count = i == 0 ? 1 : qMin(4096, data.frames.size() - i);
        const auto frames = data.frames.mid(i, count);
        if (appendFrames) m_store->appendFrames(frames);
        m_functions->processFramesAt(frames, double(i + count - 1) * secondsPerFrame, i);
        i += count;
    }
}

void MainWindow::setupToolBar()
{
    QToolBar *bar = addToolBar(tr("连接"));
    bar->setMovable(false);
    m_toolBar = bar;
    setupTitleBar(bar);

    // 左上角：应用图标 + VELIX 字样。
    // pixmap 按屏幕像素密度取图(Retina 屏是 2 倍)，缩小后不会糊
    auto *logo = new QLabel(bar);
    logo->setAttribute(Qt::WA_TransparentForMouseEvents);
    logo->setPixmap(QIcon(QStringLiteral(":/icon/app-icon.png"))
                        .pixmap(QSize(28, 28), devicePixelRatioF()));

    // 左上角的 VELIX 就是连接按钮：点一下连接 / 取消 / 断开。
    // 用 QToolButton 而不是 QLabel，因为它自带 hover / 点击；状态颜色见 theme.qss 的 QToolButton#brand
    auto *brand = new QToolButton(bar);
    m_brand = brand;
    brand->setObjectName(QStringLiteral("brand"));
    brand->setText(QStringLiteral("VELIX"));
    brand->setToolButtonStyle(Qt::ToolButtonTextOnly);
    brand->setCursor(Qt::PointingHandCursor);
    brand->setFocusPolicy(Qt::NoFocus);  // 点一下就连 / 断，不参与 Tab 键切换
    brand->setToolTip(tr("点击连接设备"));
    brand->setAccessibleName(tr("VELIX 连接按钮"));

    // 光晕：QGraphicsDropShadowEffect 默认在文字下面投一层影子，偏移设成 (0,0) 就变成四周一圈柔光。
    // 颜色跟着状态变，见 updateBrandGlow()；鼠标进出靠事件过滤器换颜色
    m_brandGlow = new QGraphicsDropShadowEffect(brand);
    m_brandGlow->setOffset(0, 0);
    m_brandGlow->setBlurRadius(30);
    m_brandGlow->setColor(Qt::transparent);
    brand->setGraphicsEffect(m_brandGlow);
    brand->installEventFilter(this);

    // 光晕的颜色、亮度、呼吸都交给 GlowFader 渐变：换状态、鼠标进出时不突变
    m_brandFader = new GlowFader(this);
    connect(m_brandFader, &GlowFader::changed, this, [this] {
        QColor color = m_brandFader->color();
        color.setAlphaF(float(m_brandFader->brightness()));
        m_brandGlow->setColor(color);
        m_brandGlow->setEnabled(m_brandFader->isOn());
    });
    // 字的颜色也渐变(样式表的 :hover 是一下切过去的)：只用它的颜色，不管亮灭
    m_brandTextFader = new GlowFader(this);
    connect(m_brandTextFader, &GlowFader::changed, this, [this] {
        m_brand->setStyleSheet(QStringLiteral("QToolButton#brand { color: %1; }")
                                   .arg(m_brandTextFader->color().name()));
    });

    // 连接：工具栏上只放一个固定宽度的「串口 · COM3 · 115200 ⌄」按钮，点开一张卡片选连接方式、改参数、连接。
    // 以前参数直接摆在工具栏上，每种连接方式长短不一，右边的协议、录制跟着跳，长的(测试数据的说明)还会把按钮挤进 »
    m_connectionChip = new ConnectionChip(bar);
    m_connectionPopover = new ConnectionPopover(this);
    m_connectionBox = new QComboBox(m_connectionPopover);
    m_connectionBox->setToolTip(tr("连接方式"));
    m_connectionStack = new QStackedWidget(m_connectionPopover);
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        m_connectionBox->addItem(panel->title(), panel->key());
        m_connectionStack->addWidget(panel);
        if (auto *remote = qobject_cast<RemoteVelixPanel *>(panel)) {
            connect(remote, &RemoteVelixPanel::layoutSizeChanged, this, [this, remote] {
                if (m_connectionStack->currentWidget() == remote) {
                    m_connectionStack->adjustSize();
                    if (m_connectionPopover->isVisible())
                        m_connectionPopover->reposition();
                }
            });
        }
    }
    // 每张卡片宽度不同：只按当前这张算大小(别的设成 Ignored，不参与计算)，不然卡片会被最宽的那种撑宽
    auto showPanel = [this](int index) {
        for (int i = 0; i < m_connectionStack->count(); ++i) {
            const QSizePolicy::Policy policy = i == index ? QSizePolicy::Preferred : QSizePolicy::Ignored;
            m_connectionStack->widget(i)->setSizePolicy(policy, policy);
        }
        m_connectionStack->setCurrentIndex(index);
        m_connectionStack->adjustSize();
        if (m_connectionPopover->isVisible())
            m_connectionPopover->reposition();
    };
    showPanel(0);
    connect(m_connectionBox, &QComboBox::currentIndexChanged, this, [this, showPanel](int index) {
        showPanel(index);
        updateConnectionState();
    });
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    m_reconnectTimer->setInterval(400);
    connect(m_reconnectTimer, &QTimer::timeout, this, &MainWindow::applyLiveReconnect);
    auto scheduleReconnect = [this] {
        if (m_connectionPopover->isVisible() && activeSource() != nullptr && !connectingSource())
            m_reconnectTimer->start();
    };
    connect(m_connectionBox, &QComboBox::activated, this, scheduleReconnect);
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        if (panel->key() == QLatin1String("remoteVelix") || panel->key() == QLatin1String("simulated"))
            continue;
        if (auto *modbus = qobject_cast<ModbusPanel *>(panel)) {
            connect(modbus, &ModbusPanel::pointsEdited, this, scheduleReconnect);
            connect(modbus, &ModbusPanel::addressBaseChanged, this, scheduleReconnect);
        }
        for (auto *box : panel->findChildren<QComboBox *>()) {
            if (box->objectName() == QLatin1String("modbusPointPreset"))
                continue;  // 点表切换由 pointsEdited 触发重连，重命名/取消不触发
            connect(box, &QComboBox::activated, this, scheduleReconnect);
        }
        for (auto *spin : panel->findChildren<QSpinBox *>())
            connect(spin, &QSpinBox::valueChanged, this, scheduleReconnect);
        for (auto *edit : panel->findChildren<QLineEdit *>())
            connect(edit, &QLineEdit::textEdited, this, scheduleReconnect);
        for (auto *check : panel->findChildren<QCheckBox *>())
            connect(check, &QCheckBox::clicked, this, scheduleReconnect);
    }

    m_popoverConnect = new QPushButton(tr("连接"), m_connectionPopover);
    m_popoverConnect->setObjectName(QStringLiteral("popoverConnect"));
    connect(m_popoverConnect, &QPushButton::clicked, this, [this] {
#ifdef __EMSCRIPTEN__
        if (m_web) {
            const bool connecting = m_webConnection.value("status") == "disconnected";
            submitWebConnection(true);
            if (connecting)
                m_connectionPopover->hide();
            return;
        }
#endif
        m_reconnectTimer->stop();
        const bool connecting = !activeSource() && !connectingSource();
        toggleConnection();
        if (connecting)
            m_connectionPopover->hide();
    });
    {
        auto *typeRow = new QHBoxLayout;
        typeRow->addWidget(new QLabel(tr("连接方式"), m_connectionPopover));
        typeRow->addWidget(m_connectionBox);
        typeRow->addStretch(1);
        auto *bottom = new QHBoxLayout;
        bottom->addStretch(1);
        bottom->addWidget(m_popoverConnect);
        auto *layout = new QVBoxLayout(m_connectionPopover);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(10);
        layout->addLayout(typeRow);
        layout->addWidget(m_connectionStack);
        layout->addLayout(bottom);
    }
    connect(m_connectionChip, &QPushButton::clicked, this, [this] {
        if (m_connectionPopover->isVisible())
            m_connectionPopover->hide();
        else
            m_connectionPopover->popUp(m_connectionChip);
    });
    // 参数只在卡片里改：收起时若有待应用修改先重连，再更新按钮上的文字
    connect(m_connectionPopover, &ConnectionPopover::hidden, this, [this] {
        if (m_reconnectTimer->isActive()) {
            m_reconnectTimer->stop();
            applyLiveReconnect();
        }
        updateConnectionChip();
    });

    // 协议：默认自动识别，同一条数据流里的波形帧和文字会自动分开；误判时可以手动锁定。
    // 用户保存的自定义协议也列在这里（设置 → 自定义协议…）
    m_customProtocols = new CustomProtocolStore(this);
    QString protocolError;
    if (!m_customProtocols->load(&protocolError))
        qWarning("自定义协议读取失败：%s", qPrintable(protocolError));

    m_protocolBox = new QComboBox(bar);
    m_protocolBox->setToolTip(tr("数据解析协议：默认自动识别，误判时可手动锁定"));
    refreshProtocolBox();

    // 录制：把收到的原始字节连同时间存成 .vxrec，以后连接方式选「回放文件」按原来的节奏重放
    m_recordButton = new QPushButton(bar);
    m_recordButton->setObjectName(QStringLiteral("recordButton"));
    m_recordButton->setFixedWidth(36);
    m_recordButton->setIconSize(QSize(20, 20));
    m_recordButton->setCheckable(true);
    m_recordButton->setToolTip(tr("把收到的数据原样录下来(.vxrec)，以后用连接方式里的「回放文件」重放"));
    m_recordAutomaticEvents = QSettings().value("recording/automaticEvents", true).toBool();
    m_recordButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_recordButton, &QPushButton::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu menu(this);
        menu.addAction(tr("添加录制事件标记…"), this, &MainWindow::addRecordingMarker)->setEnabled(m_recorder->isRecording());
        auto *automatic = menu.addAction(tr("自动标记警告和错误"));
        automatic->setCheckable(true); automatic->setChecked(m_recordAutomaticEvents);
        connect(automatic, &QAction::toggled, this, [this](bool on) {
            m_recordAutomaticEvents = on; QSettings().setValue("recording/automaticEvents", on);
        });
        menu.exec(m_recordButton->mapToGlobal(pos));
    });
    connect(m_recordButton, &QPushButton::clicked, this, &MainWindow::toggleRecording);
    updateRecordButton();

    bar->addWidget(logo);
    bar->addWidget(brand);
    bar->addWidget(m_connectionChip);
    bar->addSeparator();
    bar->addWidget(m_protocolBox);
    bar->addWidget(m_recordButton);
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    auto *audioTool = new QPushButton(tr("音频处理"), bar);
    audioTool->setToolTip(tr("预览系统声音、保存 WAV 或发送音频"));
    connect(audioTool, &QPushButton::clicked, this, [this] {
        showAudioProcessing(this, activeSource());
    });
    bar->addWidget(audioTool);
#endif

    // 空闲时右边留给拖动窗口，运行流程时借这块空间显示任务。
    auto *spacer = new ToolbarTaskSpace(bar, m_winControls);
    spacer->setAttribute(Qt::WA_TransparentForMouseEvents);
    bar->addWidget(spacer);

    auto *task = spacer->task;
    task->setObjectName(QStringLiteral("toolbarFlowTask"));

    auto *taskLayout = new QVBoxLayout(task);
    taskLayout->setSizeConstraint(QLayout::SetNoConstraint);
    taskLayout->setContentsMargins(0, 0, 0, 0);
    taskLayout->setSpacing(1);
    taskLayout->setAlignment(Qt::AlignVCenter);
    auto *taskTitle = new ElidedLabel({}, task);
    auto *taskDetail = new ElidedLabel({}, task);
    taskDetail->setObjectName(QStringLiteral("toolbarFlowDetail"));
    taskTitle->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    taskDetail->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *taskProgress = new QProgressBar(task);
    taskProgress->setTextVisible(false);
    taskProgress->setRange(0, 1000);
    taskProgress->setFixedHeight(3);
    taskLayout->addWidget(taskTitle);
    taskLayout->addWidget(taskDetail);
    taskLayout->addWidget(taskProgress);
    task->hide();

    auto *taskTimer = new QTimer(task);
    taskTimer->setInterval(200);
    const auto updateTask = [this, taskTitle, taskDetail, taskProgress] {
        const auto progress = m_runner->taskProgress();
        QStringList detail{progress.activity};
        int value = -1;
        if (progress.fileCount > 0) {
            detail.append(tr("文件 %1 / %2").arg(progress.fileNumber).arg(progress.fileCount));
            value = (progress.fileNumber - 1) * 1000 / progress.fileCount;
        }
        if (progress.remainingMs >= 0)
            detail.append(tr("剩余 %1 秒").arg((progress.remainingMs + 999) / 1000));
        if (m_transfer && m_transferFromFlow && m_transferProgress && m_transferProgress->value() > 0) {
            value = m_transferProgress->value();
            detail.append(tr("%1%").arg(value / 10));
        }
        const QString title = m_runner->currentPath();
        const QString status = detail.join(QStringLiteral(" · "));
        if (taskTitle->fullText() != title)
            taskTitle->setFullText(title);
        if (taskDetail->fullText() != status)
            taskDetail->setFullText(status);
        if (value >= 0)
            taskProgress->setValue(value);
        taskProgress->setVisible(value >= 0);
    };
    connect(taskTimer, &QTimer::timeout, this, updateTask);
    connect(m_runner, &Automation::FlowRunner::runningChanged, this,
            [spacer, task, taskTimer, updateTask](bool running) {
        if (running) {
            updateTask();
            taskTimer->start();
        } else {
            taskTimer->stop();
        }
        spacer->positionTask();
        task->setVisible(running);
        spacer->setAttribute(Qt::WA_TransparentForMouseEvents, !running);
    });

    // 窗口窄、按钮放不下时，右边的 » 展开：工具栏临时变高、盖在下面的内容上。
    // 平时工具栏底色可能是半透明的(背景图 / 毛玻璃 + 面板不透明度)，展开那部分会透出底下的标签页，
    // 所以工具栏的底色在 eventFilter 里自己画：先把这块换成窗口背景再画工具栏底色(跟顶部一样透明)。
    // » 是 Qt 自己建的按钮，名字固定叫 qt_toolbar_ext_button，点一下切换展开 / 收起(toggled)，切换时整条重画
    if (auto *extension = bar->findChild<QToolButton *>(QStringLiteral("qt_toolbar_ext_button")))
        connect(extension, &QToolButton::toggled, bar, qOverload<>(&QWidget::update));
    bar->installEventFilter(this);  // 工具栏的底色在 eventFilter 里画
}

void MainWindow::syncActivityBar()
{
    if (m_activityBar && m_sidebar)
        m_activityBar->syncFromSideBar(m_sidebar);
}

void MainWindow::openSettingsDialog(bool focusAi)
{
    SettingsActions actions;
    actions.loadProtocols = [this] { return m_customProtocols->toJson(); };
    actions.saveProtocols = [this](const QJsonArray &array, QString *error) {
        if (!m_customProtocols->fromJson(array, error))
            return false;
        m_customProtocols->save();
        refreshProtocolBox();
        m_console->appendInfo(tr("自定义协议已更新"));
        return true;
    };
    actions.checkUpdates = [this] { checkForUpdates(false); };
    actions.exportCsv = [this] { exportCsv(); };
    actions.editChannelProfiles = [this] {
        // 从设置窗口里打开：挂在当前的窗口(设置窗口)上，关了回到设置
        ChannelProfilesDialog profiles(m_workspace->channelProfiles(), m_store,
                                       QApplication::activeWindow() ? QApplication::activeWindow() : this);
        profiles.exec();
    };
    actions.bufferFrames = [this] { return m_store->capacity(); };
    actions.setBufferFrames = [this](qsizetype frames) {
        m_store->setCapacity(frames);
        QSettings().setValue(QStringLiteral("data/bufferFrames"), qlonglong(m_store->capacity()));
    };
    actions.pluginsLoaded = [this] { return m_plugins->loaded(); };
    actions.pluginErrors = [this] { return m_plugins->errors(); };
    actions.serverConfig = [this] { return m_bridge->config(); };
    actions.setServerConfig = [this](const ServerBridge::Config &config) {
        config.save();
        m_bridge->setConfig(config);
    };
    actions.serverState = [this] { return m_bridge->stateText(); };
    actions.mcpConfig = [this] { return m_mcpBridge->config(); };
    actions.setMcpConfig = [this](const Ai::McpBridgeServer::Config &config) {
        config.save();
        m_mcpBridge->setConfig(config);
    };
    actions.mcpListening = [this] { return m_mcpBridge->isListening(); };
    actions.mcpClients = [this] { return m_mcpBridge->activeClients(); };
    actions.mcpState = [this] { return m_mcpBridge->stateText(); };
    actions.functionMaxDelay = [this] { return m_functions->maxDelayMs(); };
    actions.setFunctionMaxDelay = [this](int ms) {
        m_functions->setMaxDelayMs(ms);
        QSettings().setValue(QStringLiteral("functions/maxDelayMs"), m_functions->maxDelayMs());
    };
    actions.setUserDirectory = [this](const QString &newPath, QString *warning, QString *error) {
        if (!UserDirectory::canUseDirectory(newPath, error))
            return false;
        const QString oldPath = UserDirectory::path();
        const bool moveLogs = !LogSettings::isCustomFolder();
        const UserDirectory::MigrationResult result = UserDirectory::migrate(
            oldPath, newPath, m_files, moveLogs,
            [this] {
                m_trafficLog.flush();
                m_trafficLog.close();
                AppLog::close();
            });
        UserDirectory::setPath(newPath);
        if (moveLogs)
            emit LogSettings::notifier()->changed();
        if (result.remoteEntriesUpdated > 0)
            saveState();
        const QString destLabel = newPath.isEmpty() ? tr("系统默认位置") : QDir::toNativeSeparators(newPath);
        if (result.filesMoved > 0 || result.remoteEntriesUpdated > 0) {
            m_console->appendInfo(tr("用户目录已更新为 %1（已迁移 %2 个文件，更新 %3 条在线文件缓存路径）")
                                      .arg(destLabel).arg(result.filesMoved).arg(result.remoteEntriesUpdated));
        } else {
            m_console->appendInfo(tr("用户目录已更新为 %1").arg(destLabel));
        }
        if (!result.errors.isEmpty() && warning) {
            *warning = tr("用户目录已切换为 %1，但有 %2 个项目未能迁移（可能正被其他程序占用）：\n%3")
                           .arg(destLabel)
                           .arg(result.errors.size())
                           .arg(result.errors.mid(0, 5).join(QLatin1Char('\n')));
        }
        return true;
    };
    actions.exportConfig = [this] { exportConfig(); };
    actions.importConfig = [this] { return importConfig(); };
    actions.restoreImport = [this] {
        return importConfigFile(layoutFilePath() + QStringLiteral(".before-import.velix"));
    };
    actions.restoreImportAvailable = QFile::exists(layoutFilePath() + QStringLiteral(".before-import.velix"));
    SettingsDialog dialog(actions, this);
    if (focusAi)
        dialog.selectAiPage();
    dialog.exec();
    if (m_agentPanel)
        m_agentPanel->refreshConfig();
}

void MainWindow::setupTitleBar(QToolBar *bar)
{
    // macOS(Qt 6.9+)：系统标题栏透明、工具栏顶到最上面，红黄绿按钮浮在左上角。
    // Windows：通过 WM_NCCALCSIZE 去掉系统标题栏，在工具栏右上角放最小化 / 最大化 / 关闭按钮，
    // 空白区返回 HTCAPTION 保留系统拖动、双击放大和贴边分屏(Aero Snap)
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    // ExpandedClientAreaHint：窗口内容延伸到标题栏底下；NoTitleBarBackgroundHint：标题栏不画背景(透明)。
    // 两个合起来，系统标题栏就只剩红黄绿三个按钮，浮在工具栏上
    setWindowFlag(Qt::ExpandedClientAreaHint);
    setWindowFlag(Qt::NoTitleBarBackgroundHint);
    // 顶层窗口默认把内容往里缩，躲开标题栏(「安全区」)；关掉它，工具栏才能顶到最上面
    setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
    // 标题栏透明后，系统还会在正中画窗口名，跟工具栏上的东西叠在一起：不画它；
    // 再让红黄绿按钮跟工具栏上下居中
    MacWindow::adjustTitleBar(this);

    // 红黄绿按钮在左上角，工具栏最左边空出这么宽给它们
    constexpr int kTrafficLightsWidth = 72;
    auto *inset = new QWidget(bar);
    inset->setFixedWidth(kTrafficLightsWidth);
    // 鼠标穿透：点在这段空白上等于点在工具栏上，照样能拖动窗口
    inset->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_titleBarInset = bar->addWidget(inset);  // 工具栏里的控件要通过它的 QAction 显示 / 隐藏

    // 标题栏没了，拖动窗口、双击放大要靠工具栏：事件先经过 MainWindow::eventFilter
    bar->installEventFilter(this);
#elif defined(Q_OS_WIN)
    WinWindow::enableCustomTitleBar(this);
    bar->setProperty("winTitleBar", true);
    // 工具栏在 addToolBar 时已经按默认样式初始化过，设完动态属性后重新 polish 才会生效右侧留空
    bar->style()->unpolish(bar);
    bar->style()->polish(bar);

    m_winControls = new QWidget(bar);
    auto *layout = new QHBoxLayout(m_winControls);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *minBtn = new WinCaptionButton(WinCaptionButton::Kind::Minimize, m_winControls);
    minBtn->setToolTip(tr("最小化"));
    connect(minBtn, &QToolButton::clicked, this, &QWidget::showMinimized);

    auto *maxBtn = new WinCaptionButton(WinCaptionButton::Kind::Maximize, m_winControls);
    maxBtn->setToolTip(tr("最大化"));
    connect(maxBtn, &QToolButton::clicked, this, [this] {
        isMaximized() ? showNormal() : showMaximized();
    });
    m_winMaxButton = maxBtn;

    auto *closeBtn = new WinCaptionButton(WinCaptionButton::Kind::Close, m_winControls);
    closeBtn->setToolTip(tr("关闭"));
    connect(closeBtn, &QToolButton::clicked, this, &QWidget::close);

    layout->addWidget(minBtn);
    layout->addWidget(maxBtn);
    layout->addWidget(closeBtn);
    m_winControls->raise();
#else
    Q_UNUSED(bar);
#endif
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    // VELIX 的鼠标进出：只换光晕颜色(字本身的 hover 变色由样式表管)，事件照常往下传
    if (watched == m_brand && (event->type() == QEvent::Enter || event->type() == QEvent::Leave)) {
        m_brandHovered = event->type() == QEvent::Enter;
        if (!m_brandHovered)
            m_brandPressed = false;
        updateBrandGlow();
    }
    // 按住 / 松开：没连时字变深一点的蓝(连上 / 连接中按住还是红色)
    if (watched == m_brand
        && (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
        && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
        m_brandPressed = event->type() == QEvent::MouseButtonPress;
        updateBrandGlow();
    }

    // 只有点在工具栏空白处(或者文字标签这种不处理鼠标的控件上)，事件才会传到工具栏本身；
    // 点在按钮、下拉框上的，它们自己就处理掉了，不会到这里
    // 工具栏的底色由这里画，不交给 QToolBar 自己画：
    //   - 点 » 展开、盖在下面的内容上时，先把自己这块"擦掉"再重画窗口背景，展开部分才跟顶部一样透明，
    //     透出的是背景图 / 毛玻璃，不是底下的标签页
    //   - QToolBar::paintEvent 在展开时(和展开 / 收起的动画中间)会先用调色板的窗口色把整块填一遍
    //     (Qt 源码里的注释说"有的风格需要")，样式表又把这个颜色设成了工具栏底色。底色是半透明的，
    //     叠两层就比收起时暗一截，点 » 时颜色会跳一下。所以整个底色都自己画，只画一层
    // 收起的时候也走这里：擦掉再画回来的窗口背景跟原来一模一样，展开、收起、动画中间颜色都不会变
#ifdef Q_OS_WIN
    if (watched == m_toolBar && m_winControls && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        m_winControls->setGeometry(m_toolBar->width() - kWinControlsWidth, 0,
                                   kWinControlsWidth, qMax(0, m_toolBar->height() - 1));
        m_winControls->raise();
    }
#endif
    if (watched == m_toolBar && event->type() == QEvent::Paint) {
        QPainter painter(m_toolBar);
        // CompositionMode_Source：直接用画的颜色替换掉原来的像素(包括已经画在这里的标签页)，不是叠在上面。
        // 换成全透明：开了毛玻璃时，透出的就是系统的毛玻璃
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(m_toolBar->rect(), Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        // 把主窗口本来画在这里的东西画回来：先是主窗口的底色(样式表里的 @mainWindowBg：
        // 普通窗口是窗口背景色，开了毛玻璃或设了背景图时是透明的)，再是背景图(坐标从窗口换到工具栏)
        painter.fillRect(m_toolBar->rect(), Theme::color(QStringLiteral("mainWindowBg")));
        painter.save();
        painter.translate(-m_toolBar->mapTo(this, QPoint(0, 0)));
        paintBackground(painter);
        painter.restore();
        // 再画样式表里的工具栏底色和下边线(@toolbarBg、@border)，只画这一层。
        // QStyleOptionToolBar：告诉风格"要画的是一条什么样的工具栏"(大小、横竖、在窗口哪一边)
        QStyleOptionToolBar option;
        option.initFrom(m_toolBar);
        option.state |= QStyle::State_Horizontal;
        option.toolBarArea = Qt::TopToolBarArea;
        option.lineWidth = m_toolBar->style()->pixelMetric(QStyle::PM_ToolBarFrameWidth, nullptr, m_toolBar);
        m_toolBar->style()->drawControl(QStyle::CE_ToolBar, &option, &painter, m_toolBar);
        return true;  // 拦下：QToolBar 自己的 paintEvent 不再画(按钮这些子控件各画各的，不受影响)
    }
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    if (watched == m_toolBar) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        if (event->type() == QEvent::MouseButtonDblClick && mouse->button() == Qt::LeftButton) {
            isMaximized() ? showNormal() : showMaximized();  // 跟双击系统标题栏一样：放大 / 还原
            return true;
        }
        if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
            // startSystemMove：让系统接手拖动窗口，跟拖标题栏的手感一样(贴边、分屏都照常)
            if (windowHandle() && windowHandle()->startSystemMove())
                return true;
        }
    }
#endif
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::WindowStateChange && m_titleBarInset) {
        m_titleBarInset->setVisible(!isFullScreen());
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        MacWindow::setTitleBarToolbarVisible(this, !isFullScreen() && !m_presenting);
#endif
    }
#ifdef Q_OS_WIN
    if (event->type() == QEvent::WindowStateChange && m_winMaxButton)
        static_cast<WinCaptionButton *>(m_winMaxButton)->setMaximized(isMaximized());
#endif
    // 全屏显示页面时被系统退出了全屏(macOS 绿色按钮、切桌面)：界面也还原
    if (event->type() == QEvent::WindowStateChange && m_presenting && !isFullScreen())
        QTimer::singleShot(0, this, [this] {
            if (m_presenting && !isFullScreen())
                setPresenting(false);
        });
    QMainWindow::changeEvent(event);
}

#ifdef Q_OS_WIN
bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    const auto isCaptionAt = [this](const QPoint &localPos) {
        if (!m_toolBar || !m_toolBar->isVisible())
            return false;
        if (m_connectionPopover && m_connectionPopover->isVisible())
            return false;
        const QPoint barPos = m_toolBar->mapFrom(this, localPos);
        if (!m_toolBar->rect().contains(barPos))
            return false;
        if (m_winControls && m_winControls->isVisible() && m_winControls->geometry().contains(barPos))
            return false;
        // 空白处(以及设置了鼠标穿透的图标 / 占位区)归系统标题栏，按钮、下拉框照常响应点击
        return m_toolBar->childAt(barPos) == nullptr;
    };
    if (WinWindow::handleCustomTitleBarEvent(this, eventType, message, result, isCaptionAt))
        return true;
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void MainWindow::registerChoiceApis()
{
    using Automation::registerChoiceApi;
    registerChoiceApi({"ctx.files.currentFolder()", "获取当前目录", "", "字符串",
                       "return ctx.files.tags(ctx.files.currentFolder());",
                       "文件区当前打开的目录，根目录为空字符串", "() => read()", this,
                       [this] { return m_filePanel->folder(); }});
    registerChoiceApi({"ctx.files.selected()", "获取选中文件", "", "对象数组",
                       "return ctx.files.selected().map(f => f.name);",
                       "当前选中的文件", R"JS(() => {
                           const ids = new Set(read());
                           return ctx.files.list().filter(f => ids.has(f.id));
                       })JS", this, [this] {
        return QJsonArray::fromStringList(m_filePanel->selectedFileIds());
    }});
    registerChoiceApi({"ctx.channels.list()", "获取通道列表", "", "对象数组",
                       "return ctx.channels.list().map(c => c.name);",
                       "通道名称、编号、单位、地址及最近值", "() => read()", this, [this] {
        QJsonArray channels;
        for (int i = 0; i < m_store->count(); ++i) {
            const auto &channel = m_store->channel(i);
            const double value = m_store->latestValue(i);
            channels.append(QJsonObject{{"name", channel.name}, {"index", i}, {"unit", channel.unit},
                                        {"address", channel.address}, {"stale", channel.stale},
                                        {"value", std::isfinite(value) ? QJsonValue(value) : QJsonValue()}});
        }
        return channels;
    }});
    registerChoiceApi({"ctx.channels.value(\"CH0\")", "读取通道值", "nameOrIndex", "数字或空值",
                       "const value = ctx.channels.value(\"CH0\");\nreturn value == null ? [] : [value];",
                       "按名称或编号读取最近值，无有效数据时返回 null", R"JS(name => {
                           const channel = ctx.channels.list().find(c => c.name === name || c.index === name);
                           return channel && !channel.stale ? channel.value : null;
                       })JS", {}, {}});
    registerChoiceApi({"ctx.connection.info()", "获取连接信息", "", "对象",
                       "return [ctx.connection.info().kind];",
                       "当前连接类型、状态和描述", "() => read()", this, [this] {
        auto *active = activeSource();
        auto *source = active ? active : connectingSource();
        const QString status = active ? "connected" : source ? "connecting" : "disconnected";
        return QJsonObject{{"kind", currentPanel()->key()}, {"status", status},
                           {"description", source ? source->description() : QString()}};
    }});
    registerChoiceApi({"ctx.modbus.registers()", "列出已配置点位", "", "对象数组",
                       "return ctx.modbus.registers().map(r => r.address);",
                       "address 跟随寻址方式，rawAddress 为协议地址，modscan 为完整编号", "() => read()", this, [this] {
        const bool remote = m_workspace && m_workspace->remoteGroupSelected();
        for (auto *panel : std::as_const(m_panels)) {
            QJsonObject settings;
            if (remote) {
                auto *source = qobject_cast<RemoteVelixPanel *>(panel);
                if (!source) continue;
                settings = source->remoteModbusSettings();
            } else {
                if (!qobject_cast<ModbusPanel *>(panel)) continue;
                settings = panel->saveSettings();
            }
            const auto config = ModbusConfig::fromJson(settings);
            QJsonArray entries;
            for (const auto &point : config.points) {
                auto entry = point.toJson();
                entry.insert("rawAddress", point.address);
                entry.insert("address", point.address + config.addressBase);
                entry.insert("addressBase", config.addressBase);
                entry.insert("modscan", Modbus::modscanName(point.function, point.address));
                entries.append(entry);
            }
            return entries;
        }
        return QJsonArray{};
    }});
    registerChoiceApi({"ctx.commands.list()", "获取指令列表", "", "对象数组",
                       "return ctx.commands.list().map(c => c.name);",
                       "快捷指令的名称和编号", "() => read()", this, [this] {
        QJsonArray commands;
        for (int i = 0; i < m_commands->count(); ++i) {
            const auto &cmd = m_commands->at(i);
            commands.append(QJsonObject{{"id", cmd.id}, {"name", cmd.name}});
        }
        return commands;
    }});
    registerChoiceApi({"ctx.flows.list()", "获取流程列表", "", "对象数组",
                       "return ctx.flows.list().map(f => ({label: f.name, value: f.id}));",
                       "当前方案中已保存的流程", "() => read()", this, [this] {
        QJsonArray flows;
        for (const auto &flow : m_automation->flows())
            flows.append(QJsonObject{{"id", flow.id}, {"name", flow.name}});
        return flows;
    }});
    registerChoiceApi({"ctx.profile.name()", "获取方案名称", "", "字符串",
                       "return [ctx.profile.name()];", "当前方案名称",
                       "() => read()", this, [this] { return m_profiles->currentName(); }});
}

// 布局：
//   ┌──────────────────────────────┬────────────────┐
//   │                              │通道│命令行│指令│流程│文件│
//   │   工作台(一个或多个页面)       ├────────────────┤
//   │                              │  当前标签的内容  │
//   └──────────────────────────────┴────────────────┘
// 通道列表、命令行、指令列表、流程放在右边切换，工作台占满左边整个高度；侧边栏收起后工作台占满整个窗口。
// 中间用 QSplitter 分隔，分隔条可以用鼠标拖动调整侧边栏宽度
void MainWindow::setupCentralArea()
{
    // 命令行的"本体"：不显示出来，只负责记录收发、提示和流程日志；工作台上的命令行控件都照着它显示
    // (见 ConsolePanel::followConsole)。主窗口往命令行写东西、改设置都对着它
    m_console = new ConsolePanel(this);
    m_console->hide();
    m_workspace = new Workspace(m_store, m_functions, this);
    m_workspace->setConsole(m_console);  // 工作台的「命令行」控件都照着它显示
    m_workspace->setCommandStore(m_commands);  // 滑条可以绑定侧边栏「指令」里的指令
    m_workspace->setAutomationStore(m_automation);
    m_workspace->setProfileStore(m_profiles);
    m_workspace->setFrameLog(m_frameLog);
    m_workspace->setFileStore(m_files);
    // 插件：启动时扫一遍插件文件夹，读布局之前就要加载好(布局里可能有插件做的控件)
    m_plugins = new PluginManager(this);
    // 崩溃检测：上次在某个插件里崩溃了，先问用户要不要停用它，再加载。
    // 启动时按住 Shift 是安全模式：这次一个插件都不加载(插件让程序一启动就崩时用)
    PluginCrashGuard::install(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                  .filePath(QStringLiteral("crash")));
    const PluginCrashGuard::Report crash = PluginCrashGuard::takeReport();
    const bool safeMode = QGuiApplication::queryKeyboardModifiers() & Qt::ShiftModifier;
    QStringList disabled = PluginManager::disabledPlugins();
    if (!safeMode && !crash.path.isEmpty() && !disabled.contains(crash.path) && QFileInfo::exists(crash.path)) {
        QMessageBox box;
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(tr("插件异常"));
        box.setText(crash.duringLoad ? tr("上次启动时，加载插件「%1」导致程序异常退出。").arg(QFileInfo(crash.path).fileName())
                                     : tr("上次运行时，插件「%1」发生错误，导致程序异常退出。").arg(QFileInfo(crash.path).fileName()));
        box.setInformativeText(tr("%1\n\n停用后不再加载此插件，可在「设置」→「插件」中重新启用。").arg(crash.path));
        QPushButton *disable = box.addButton(tr("停用此插件"), QMessageBox::AcceptRole);
        box.addButton(tr("继续使用"), QMessageBox::RejectRole);
        box.setDefaultButton(disable);
        box.exec();
        if (box.clickedButton() == disable) {
            disabled << crash.path;
            PluginManager::setDisabledPlugins(disabled);
        }
    }
    m_plugins->setDisabled(disabled);
    // 上次装的、卸载的插件安装包在这时生效(库还没加载，Windows 上也能替换、删除)
    PluginPackage::applyPending(PluginManager::defaultFolders().value(0));
    if (!safeMode)
        m_plugins->load(PluginManager::loadFolders());
    m_workspace->setPlugins(m_plugins);
    refreshProtocolBox();  // 协议插件进「协议」下拉框(工具栏这时可能还没建，没建就等它建时再列)
    if (safeMode) {
        qInfo().noquote() << tr("安全模式：启动时按住了 Shift，本次未加载插件");
        m_console->appendInfo(tr("安全模式：启动时按住了 Shift，本次未加载插件"));
    }
    for (const QString &line : m_plugins->loaded())
        qInfo().noquote() << tr("已加载插件：%1").arg(line);
    for (const QString &line : m_plugins->skipped())
        qInfo().noquote() << tr("已停用的插件，未加载：%1").arg(line);
    for (const QString &line : m_plugins->errors()) {
        qWarning().noquote() << tr("插件加载不了：%1").arg(line);
        m_console->appendInfo(tr("插件加载不了：%1").arg(line));
    }
    m_decoder->setFrameLog(m_frameLog);
    m_commandPanel = new CommandPanel(m_commands, this);
    m_flowPanel = new FlowPanel(m_automation, m_profiles, m_commands, m_files, this);
    m_filePanel = new FilePanel(m_files, this);
    m_runner->setRemoteOps(m_filePanel->remoteOps());  // 流程用到在线文件时自动下载、刷新在线文件夹(#13)
    m_console->setFileStore(m_files);
    m_console->setCommandStore(m_commands);
    auto *channelPanel = new ChannelPanel(m_store, m_functions, this);
    channelPanel->setChannelProfiles(m_workspace->channelProfiles());
    connect(m_workspace->channelProfiles(), &ChannelProfiles::selectionChanged, this, [this] {
        if (!m_csvNamesSaved)
            return;
        const auto *profiles = m_workspace->channelProfiles();
        if (const auto *current = profiles->profile(profiles->current())) {
            m_savedAliases = current->names;
            m_savedUnits = current->units;
        } else if (profiles->current().isEmpty()) {
            m_savedAliases.clear();
            m_savedUnits.clear();
        }
    });
    channelPanel->setTimeWindow(m_workspace->timeWindow());  // 设了 Δt 时列表里多一行「帧间隔」
    m_agentPanel = new AgentPanel(makeAgentHost(), this);
    connect(m_agentPanel, &AgentPanel::configureRequested, this, [this] { openSettingsDialog(true); });

    m_sidebar = new SideBar(channelPanel, m_commandPanel, m_flowPanel,
                            m_filePanel, m_agentPanel, this);
    // 工作台收起时，侧边栏左上角放展开工作台按钮
    auto *expandWorkspace = new QToolButton(this);
    expandWorkspace->setObjectName(QStringLiteral("sidebarToggle"));
    expandWorkspace->setAutoRaise(true);
    Theme::setButtonIcon(expandWorkspace, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    expandWorkspace->setToolTip(tr("展开工作台(示波器、按钮、数值……)"));
    connect(expandWorkspace, &QToolButton::clicked, this, [this] { m_workspace->setCollapsed(false); });
    m_expandWorkspace = expandWorkspace;
    m_expandWorkspace->hide();
    m_sidebar->setLeftCornerWidget(m_expandWorkspace);

    m_activityBar = new ActivityBar(this);
    m_settingsButton = m_activityBar->settingsButton();
    connect(m_activityBar, &ActivityBar::builtinTabClicked, this, [this](int tab) {
        if (m_presenting)
            setPresenting(false);
        if (!m_sidebar->isCollapsed() && m_sidebar->currentTab() == tab) {
            m_sidebar->setCollapsed(true);
        } else {
            m_sidebar->setCollapsed(false);
            m_sidebar->setCurrentTab(tab);
        }
        syncActivityBar();
    });
    connect(m_activityBar, &ActivityBar::settingsRequested, this, [this] { openSettingsDialog(false); });

    connect(m_sidebar, &SideBar::collapsedChanged, this, &MainWindow::syncActivityBar);
    connect(m_sidebar, &SideBar::currentTabChanged, this, &MainWindow::syncActivityBar);
    connect(m_sidebar, &SideBar::channelCountChanged, this, &MainWindow::syncActivityBar);
    syncActivityBar();

    m_mainSplitter = new QSplitter(Qt::Horizontal, this);
    // 分隔条透明，宽度就是两边之间的间距。工作台的滚动条就放在这条缝(侧边栏收起时是右边距)里，
    // 改这里的 12 也要改 Workspace::addPage 里 OverlayScrollBar 的 12
    m_mainSplitter->setHandleWidth(12);
    m_mainSplitter->setContentsMargins(12, 12, 12, 12);
    m_mainSplitter->addWidget(m_workspace);
    m_mainSplitter->addWidget(m_sidebar);
    m_mainSplitter->setSizes({1000 - m_sidebarWidth, m_sidebarWidth});
    m_mainSplitter->setStretchFactor(0, 1);  // 窗口变宽时，多出来的宽度只给工作台
    m_mainSplitter->setChildrenCollapsible(false);

    auto *central = new QWidget(this);
    auto *centralLayout = new QHBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    centralLayout->addWidget(m_mainSplitter, 1);
    centralLayout->addWidget(m_activityBar);
    setCentralWidget(central);
}

// 重新分配分隔条两边的宽度：展开时侧边栏回到记下的宽度，收起时整个藏掉，右侧 ActivityBar 始终保留唤醒入口。
// 工作台收起时反过来：工作台藏掉，展开按钮放在侧边栏标题栏最左边。
void MainWindow::applySidebarWidth()
{
    const bool workspaceCollapsed = m_workspace->isCollapsed();
    const bool sidebarCollapsed = m_sidebar->isCollapsed();
    if (workspaceCollapsed && sidebarCollapsed) {
        m_workspace->setCollapsed(false);
        return;
    }
    m_workspace->setVisible(!workspaceCollapsed);
    m_sidebar->setVisible(!sidebarCollapsed);
    m_expandWorkspace->setVisible(workspaceCollapsed && !sidebarCollapsed);
    syncActivityBar();
    if (workspaceCollapsed != sidebarCollapsed)
        return;  // 只剩一边显示着，整个宽度都是它的

    const int available = m_mainSplitter->contentsRect().width() - m_mainSplitter->handleWidth();
    m_mainSplitter->setSizes({available - m_sidebarWidth, m_sidebarWidth});
}

void MainWindow::setupStatusBar()
{
    m_stateLabel = new QLabel(this);
    m_stateLabel->setObjectName(QStringLiteral("connectionState"));
    m_statsLabel = new QLabel(this);
    m_statsLabel->setObjectName(QStringLiteral("linkStats"));
    m_statsLabel->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_statsLabel, &QLabel::customContextMenuRequested, this, [this](const QPoint &pos) {
        auto *modbus = modbusForStats();
        if (!modbus) return;
        auto *menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(tr("清零 Modbus 统计"), this, [this, modbus] {
            if (modbusForStats() != modbus) return;
            modbus->resetStatistics();
            m_lastStats = m_decoder->stats();
            m_modbusRate = {};
            if (modbus->isOpen())
                m_modbusRate.clock.start();
            showModbusStats(modbus);
        });
        menu->popup(m_statsLabel->mapToGlobal(pos));
    });
    QFont statusMonoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (m_statsLabel->font().pointSizeF() > 0)
        statusMonoFont.setPointSizeF(m_statsLabel->font().pointSizeF());
    m_statsLabel->setFont(statusMonoFont);
    statusBar()->addWidget(m_stateLabel);
    m_channelSendLabel = new QLabel(tr("● 通道发送中"), this);
    m_channelSendLabel->setToolTip(tr("右键通道可以停止或修改通道发送"));
    statusBar()->addWidget(m_channelSendLabel);
    m_channelSendLabel->hide();
    // 卡顿提示放在链路统计左边，平时不显示
    m_perfLabel = new QLabel(this);
    m_perfLabel->setProperty("role", "perfWarning");
    m_perfLabel->hide();
    statusBar()->addPermanentWidget(m_perfLabel);
    // 服务器转发的状态：开了才显示，悬停看详细(连到哪、多少秒后重连、为什么)
    m_bridgeLabel = new QLabel(this);
    m_bridgeLabel->setProperty("role", "hint");
    m_bridgeLabel->hide();
    statusBar()->addPermanentWidget(m_bridgeLabel);
    m_bridge->setConfig(ServerBridge::Config::load());  // 上次开着的话现在就连
    auto *latency = new QLabel(this);
    latency->setObjectName("remoteLatency");
    latency->setToolTip(tr("RTT 为应用层往返时间。波形落后按半程 RTT、最新采样帧和当前绘制位置估算，不含设备内部延迟。"));
    latency->hide();
    statusBar()->addPermanentWidget(latency);
    auto *latencyTimer = new QTimer(latency);
    connect(latencyTimer, &QTimer::timeout, this, [this, latency] {
        for (auto *panel : std::as_const(m_panels)) {
            auto *remote = qobject_cast<RemoteVelixSource *>(panel->source());
            if (!remote || !remote->online()) continue;
            if (remote->reconnecting()) {
                latency->setText(tr("WS 重连中"));
                latency->show();
                return;
            }
            QString text = remote->streaming() ? QStringLiteral("WS") : QStringLiteral("HTTP");
            if (remote->roundTripMs() >= 0) text += tr(" · RTT %1 ms").arg(remote->roundTripMs());
            auto *window = m_workspace->timeWindow();
            const double lag = remote->lagMs(window->presentationEnd());
            if (window->isPaused()) text += tr(" · 暂停");
            else if (lag >= 0) text += tr(" · 落后约 %1 ms").arg(qRound64(lag));
            latency->setText(text);
            latency->show();
            return;
        }
        latency->hide();
    });
    latencyTimer->start(250);
    statusBar()->addPermanentWidget(m_statsLabel);  // 靠右，不会被临时消息盖住

    // 命令行看不见的时候，设备的最新一条回复显示在这里，点一下切到命令行
    m_replyButton = new QToolButton(this);
    m_replyButton->setObjectName(QStringLiteral("latestReply"));
    m_replyButton->setToolTip(tr("单击打开终端"));
    m_replyButton->hide();
    statusBar()->addWidget(m_replyButton);

    // 有新版本时显示，点了看更新说明(查更新在 checkForUpdates)
    m_updateButton = new QToolButton(this);
    m_updateButton->setObjectName(QStringLiteral("updateNotice"));
    m_updateButton->setCursor(Qt::PointingHandCursor);
    m_updateButton->hide();
    statusBar()->addPermanentWidget(m_updateButton);

    // 传文件时的进度：「固件 · YMODEM  ▓▓▓▓░░  21.6 / 48.0 KB  取消」，靠右放，不会被临时消息盖住
    m_transferBar = new QWidget(this);
    m_transferText = new QLabel(m_transferBar);
    m_transferText->setFont(statusMonoFont);
    m_transferProgress = new QProgressBar(m_transferBar);
    m_transferProgress->setTextVisible(false);  // 数字写在旁边的文字里
    auto *cancel = new QPushButton(tr("取消"), m_transferBar);
    cancel->setProperty("size", "small");
    connect(cancel, &QPushButton::clicked, this, [this] {
        if (m_transfer)
            m_transfer->cancel();
    });
    auto *transferLayout = new QHBoxLayout(m_transferBar);
    transferLayout->setContentsMargins(0, 0, 8, 0);
    transferLayout->addWidget(m_transferText);
    transferLayout->addWidget(m_transferProgress);
    transferLayout->addWidget(cancel);
    m_transferBar->hide();
    statusBar()->addPermanentWidget(m_transferBar);

    // 每秒刷新一次链路统计
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MainWindow::updateLinkStats);
    timer->start(1000);
    connect(timer, &QTimer::timeout, this, &MainWindow::updateRecordButton);
    connect(timer, &QTimer::timeout, this, &MainWindow::updatePerfHint);
    connect(timer, &QTimer::timeout, this, &MainWindow::flushSkipLog);
    m_perfClock.start();
}

// 这一秒 function 后台跳过的帧，汇总一行写进运行日志：哪几帧、多少帧、排队最久等了多久、哪些 function。
// 这几帧 function 的输出是空的，事后对数据时能从日志里查到为什么
void MainWindow::flushSkipLog()
{
    if (m_skipLog.count <= 0)
        return;
    const SkipLog log = m_skipLog;
    m_skipLog = {};
    QStringList parts;
    if (log.firstFrame >= 0)
        parts << tr("设备数据第 %L1 ~ %L2 帧里 %L3 帧").arg(log.firstFrame).arg(log.lastFrame).arg(log.count - log.idleCount);
    if (log.idleCount > 0)
        parts << tr("没有设备数据时补的 %L1 帧").arg(log.idleCount);
    QStringList names;
    for (const QString &name : log.functions)
        names << tr("「%1」").arg(name);
    // 排队等过头的写等了多久；补帧欠太多直接跳过的没有排队，不写
    const QString why = log.maxWaitMs > 0
        ? tr("排队最久 %1 ms，最长延时 %2 ms").arg(log.maxWaitMs).arg(m_functions->maxDelayMs())
        : tr("算不过来，只补最新的，最长延时 %1 ms").arg(m_functions->maxDelayMs());
    qInfo().noquote() << tr("function 后台跳帧：%1没算，输出留空(%2)；function：%3")
                             .arg(parts.join(tr("、")), why, names.isEmpty() ? tr("无") : names.join(tr("、")));
}

// 卡顿提示。function、波形图画图、规则、流程都在主线程上算，每样把花的时间交给 PerfMonitor；
// 这里每秒取一次：哪一样一秒里占了 300 ms 以上(界面已经明显一顿一顿)，或者主线程被一个事件卡住很久，
// 就在状态栏标出来，悬停看是谁、占了多少、怎么减轻；同一个原因一分钟内在命令行和运行日志里只写一次
void MainWindow::updatePerfHint()
{
    const double seconds = qMax(0.001, m_perfClock.restart() / 1000.0);
    const QList<PerfMonitor::Usage> usage = PerfMonitor::take();
    const QList<PerfMonitor::Stall> stalls = PerfMonitor::takeStalls();

    auto describe = [](const PerfMonitor::Usage &item) {
        switch (item.kind) {
        case PerfMonitor::Kind::Function:
            return tr("function「%1」").arg(item.name);
        case PerfMonitor::Kind::Waveform:
            return item.name.isEmpty() ? tr("示波器") : tr("示波器(%1)").arg(item.name);
        case PerfMonitor::Kind::Rules:
            return tr("触发规则");
        case PerfMonitor::Kind::Flow:
            return item.name.isEmpty() ? tr("自动化流程") : tr("流程「%1」").arg(item.name);
        }
        return QString();
    };
    auto advice = [](PerfMonitor::Kind kind) {
        switch (kind) {
        case PerfMonitor::Kind::Function:
            return tr("每收到一帧数据(持续生成时为每个采样点)都会运行一次脚本：请简化脚本(循环、大数组放入 ctx.state 中只计算一次)，"
                      "降低设备的发送帧率 / 持续生成的采样率，或在「设置」→「数据」中为 function 设置最长延时(改为后台计算)");
        case PerfMonitor::Kind::Waveform:
            return tr("绘制的点过多：请减少横轴显示点数、减少显示的通道，或缩小此示波器；"
                      "若屏幕为 120 / 144 Hz，在「设置」→「常规」→「示波器刷新率」中设为最高 60 Hz 可显著降低开销");
        case PerfMonitor::Kind::Rules:
            return tr("每一行数据都要跟每条规则比一遍：停用用不着的规则，正则写简单些");
        case PerfMonitor::Kind::Flow:
            return tr("流程在等的条件每行 / 每帧都要检查：正则写简单些");
        }
        return QString();
    };

    QString cause;    // 状态栏上的短句
    QString detail;   // 悬停提示和命令行里的完整说明
    QString key;      // 同一个原因不重复写进命令行
    const int busy = m_busyJudge.pick(usage, seconds);
    if (busy >= 0) {
        const PerfMonitor::Usage &top = usage.at(busy);
        const int percent = qRound(top.ms / seconds / 10.0);  // 一秒 1000 ms，占百分之几
        cause = tr("⚠ 卡顿：%1").arg(describe(top));
        detail = tr("%1每秒占主线程 %2 ms(%3%)，界面会一顿一顿。%4")
                     .arg(describe(top)).arg(qRound(top.ms / seconds)).arg(percent).arg(advice(top.kind));
        key = describe(top);
    } else if (!stalls.isEmpty()) {
        const auto worst = std::max_element(stalls.cbegin(), stalls.cend(),
                                            [](const auto &a, const auto &b) { return a.ms < b.ms; });
        if (worst->ms >= 300) {
            cause = tr("⚠ 界面卡住了 %1 ms").arg(worst->ms);
            detail = tr("主线程处理一件事(%1)用了 %2 ms，这段时间界面没有反应。").arg(worst->what).arg(worst->ms);
            key = QStringLiteral("stall:") + worst->what;
        }
    }

    if (cause.isEmpty()) {
        if (m_perfLabel->isVisible() && ++m_perfQuietSeconds >= 5)
            m_perfLabel->hide();  // 连着 5 秒正常了才收起，免得一闪一闪
        return;
    }
    m_perfQuietSeconds = 0;
    // 悬停提示里再列出这一秒占得最多的几样，方便对比
    QStringList top;
    for (int i = 0; i < usage.size() && i < 4; ++i)
        top << tr("%1：%2 ms").arg(describe(usage.at(i))).arg(qRound(usage.at(i).ms / seconds));
    m_perfLabel->setText(cause);
    m_perfLabel->setToolTip(top.isEmpty() ? detail : detail + tr("\n\n这一秒主线程上：\n") + top.join(QLatin1Char('\n')));
    m_perfLabel->show();

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_perfHinted.value(key, 0) >= 60000) {
        m_perfHinted.insert(key, now);
        m_console->appendInfo(detail);  // 命令行的提示也会记进运行日志
    }
}

// 导出 CSV、停止录制写 CSV 前：等 function 在后台把已经交过去的算完、写回来，最后一点的输出才不是空的。
// 只等现在这一刻之前交过去的(设备数据还在来，新的不等，不然等不完)；等的时候排队再久也不跳帧。
// 等超过 0.3 秒弹进度框，显示还剩多少帧；点「不等了」就直接写，没算完的那几帧 function 输出留空。
// 返回 false = 用户点了不等
bool MainWindow::waitForFunctions(const QString &what)
{
    if (!m_functions->computesInBackground())
        return true;
    const quint64 target = m_functions->postedJobs();
    if (m_functions->appliedJobs() >= target)
        return true;
    const qint64 startFrames = m_functions->appliedFrames();
    const qint64 totalFrames = qMax<qint64>(1, m_functions->postedFrames() - startFrames);
    m_functions->setFinishing(true);
    QProgressDialog progress(this);
    progress.setWindowTitle(what);
    progress.setCancelButtonText(tr("不等了，直接写"));
    progress.setRange(0, int(qMin<qint64>(totalFrames, INT_MAX)));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);  // 一闪而过的等待不弹框
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    QEventLoop loop;
    bool canceled = false;
    auto update = [&] {
        if (m_functions->appliedJobs() >= target) {
            loop.quit();
            return;
        }
        const qint64 done = m_functions->appliedFrames() - startFrames;
        progress.setValue(int(qBound<qint64>(0, done, totalFrames)));
        progress.setLabelText(tr("等 function 在后台算完再写(还剩 %L1 帧)…\n"
                                 "点「不等了」也能马上写，没算完的那几帧 function 的输出是空的")
                                  .arg(qMax<qint64>(0, totalFrames - done)));
    };
    update();
    const auto applied = connect(m_functions, &FunctionManager::resultApplied, &loop, update);
    connect(&progress, &QProgressDialog::canceled, &loop, [&] {
        canceled = true;
        loop.quit();
    });
    if (m_functions->appliedJobs() < target)
        loop.exec();
    disconnect(applied);
    m_functions->setFinishing(false);
    if (canceled)
        m_console->appendInfo(tr("%1：没等 function 算完，最后 %L2 帧 function 的输出是空的")
                                  .arg(what).arg(qMax<qint64>(0, totalFrames - (m_functions->appliedFrames() - startFrames))));
    return !canceled;
}

void MainWindow::setupShortcuts()
{
    TimeWindow *window = m_workspace->timeWindow();
    const QHash<QString, std::function<void()>> handlers = {
        {QStringLiteral("commandPalette"), [this] { openCommandPalette(); }},
        {QStringLiteral("connect"), [this] { toggleConnection(); }},
        {QStringLiteral("pause"), [window] { window->setPaused(!window->isPaused()); }},
        {QStringLiteral("clear"), [this] { m_store->clear(); }},
        {QStringLiteral("cursors"), [window] { window->setCursorsShown(!window->cursorsShown()); }},
        {QStringLiteral("record"), [this] { toggleRecording(); }},
        {QStringLiteral("recordMarker"), [this] { addRecordingMarker(); }},
        {QStringLiteral("exportCsv"), [this] { exportCsv(); }},
        {QStringLiteral("settings"), [this] { if (m_settingsButton) m_settingsButton->click(); }},
        {QStringLiteral("checkUpdates"), [this] { checkForUpdates(false); }},
        {QStringLiteral("fullScreen"), [this] { setPresenting(!m_presenting); }},
    };
    for (const Shortcuts::Action &action : Shortcuts::actions()) {
        QAction *qaction = m_workspace->tileCatalogAction();
        if (action.id != QLatin1String("tileCatalog")) {
            qaction = new QAction(action.title, this);
            const auto handler = handlers.value(action.id);
            connect(qaction, &QAction::triggered, this, [handler] {
                if (handler)
                    handler();
            });
        }
        // 窗口级：焦点在命令行、侧边栏、控件里都能用(对话框开着时不触发)
        qaction->setShortcutContext(Qt::WindowShortcut);
        addAction(qaction);
        m_shortcutActions.insert(action.id, qaction);
    }
    applyShortcuts();
    connect(Shortcuts::notifier(), &Shortcuts::Notifier::changed, this, &MainWindow::applyShortcuts);

    // Esc 退出全屏：只在全屏时启用，平时 Esc 照常给输入框、对话框用
    m_exitPresent = new QAction(this);
    m_exitPresent->setShortcut(QKeySequence(Qt::Key_Escape));
    m_exitPresent->setShortcutContext(Qt::WindowShortcut);
    m_exitPresent->setEnabled(false);
    connect(m_exitPresent, &QAction::triggered, this, [this] { setPresenting(false); });
    addAction(m_exitPresent);
    connect(m_workspace, &Workspace::presentRequested, this, &MainWindow::setPresenting);
}

void MainWindow::setPresenting(bool on)
{
    if (on == m_presenting)
        return;
    if (on && m_workspace->isCollapsed())
        m_workspace->setCollapsed(false);  // 工作台收着时先展开，不然全屏了什么都看不到
    m_presenting = on;
    m_exitPresent->setEnabled(on);
    m_toolBar->setVisible(!on);
    statusBar()->setVisible(!on);
    m_workspace->setPresenting(on);
    if (on) {
        m_wasMaximized = isMaximized();
        m_sidebar->hide();
        if (m_activityBar)
            m_activityBar->hide();
        m_mainSplitter->setContentsMargins(0, 0, 0, 0);
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        MacWindow::setTitleBarToolbarVisible(this, false);
#endif
        showFullScreen();
        return;
    }
    if (m_activityBar)
        m_activityBar->show();
    m_mainSplitter->setContentsMargins(12, 12, 12, 12);
    applySidebarWidth();  // 侧边栏、主区、活动栏照状态恢复回来
    m_wasMaximized ? showMaximized() : showNormal();
#if defined(Q_OS_MACOS) && QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    if (!isFullScreen())
        MacWindow::setTitleBarToolbarVisible(this, true);
#endif
}

void MainWindow::applyShortcuts()
{
    const QHash<QString, QKeySequence> keys = Shortcuts::load();
    for (auto it = m_shortcutActions.cbegin(); it != m_shortcutActions.cend(); ++it)
        it.value()->setShortcut(keys.value(it.key()));
}

void MainWindow::sendToDevice(const QByteArray &data)
{
    // 命令行里显示发了什么：末尾的行尾不显示(跟以前一样)，中间的控制字符写成 \r、\x1B 这样看得见
    QByteArray body = data;
    while (body.endsWith('\n') || body.endsWith('\r'))
        body.chop(1);
    sendManual(data, Command::escapeForDisplay(body));
}

void MainWindow::sendManual(const QByteArray &data, const QString &shown)
{
    if (confirmManualSend(shown) && sendBytes(data, shown)) {
        const auto *modbus = qobject_cast<ModbusSource *>(activeSource());
        emit m_workspace->manualCommandSent(data, modbus ? &modbus->config() : nullptr);
    }
}

// 流程正在等设备回复时，手动插一条命令可能让设备回别的东西，流程就等不到了。
// 设成「发送前确认」时弹窗确认；勾上"不再询问"就改成「直接发送」(在「自动化」→「运行设置」里能改回来)
bool MainWindow::confirmManualSend(const QString &shown)
{
    if (!m_runner->isRunning() || m_automation->manualSend() == Automation::AutomationStore::ManualSend::Allow)
        return true;

    // 这里不用 QMessageBox::question() 那种一行的写法，因为要往对话框里加一个勾选框
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("流程正在运行"));
    box.setText(tr("流程「%1」正在运行，手动发送「%2」可能影响流程的执行。\n是否继续发送？").arg(m_runningFlowName, shown));
    QPushButton *send = box.addButton(tr("发送"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(send);
    auto *dontAsk = new QCheckBox(tr("不再询问(可在「自动化」→「运行设置」中更改)"), &box);
    box.setCheckBox(dontAsk);  // QMessageBox 自带一个放勾选框的位置
    box.exec();

    if (box.clickedButton() != send)
        return false;
    if (dontAsk->isChecked())
        m_automation->setManualSend(Automation::AutomationStore::ManualSend::Allow);
    return true;
}

// shown：命令行里怎么显示。十六进制指令传 "AA 55 01" 进来，不然显示出来是一堆乱码
bool MainWindow::sendBytes(const QByteArray &data, const QString &shown)
{
    DataSource *source = activeSource();
    if (!source) {
        m_console->appendInfo(tr("未连接，没有发送：%1").arg(shown));
        // 从「指令」标签或者按钮控件发的时候命令行可能看不见，状态栏也提示一下
        statusBar()->showMessage(tr("未连接，没有发送：%1").arg(shown), 3000);
        return false;
    }
    const auto written = source->write(data);
    if (written != data.size()) {
        if (written > 0)
            m_console->countSent(written);
        m_console->appendInfo(tr("指令未完整发送：%1").arg(shown));
        statusBar()->showMessage(tr("指令未发送：%1").arg(shown), 4000);
        return false;
    }
    m_console->countSent(data.size());
    m_console->appendSent(shown);
    return true;
}

// 日志：收发记录写文件、流程报告。文件夹和开关在「设置」→「日志」，改了马上生效
void MainWindow::wireLogs()
{
    m_trafficLog.setMaxBytes(LogSettings::kMaxFileBytes);
    m_trafficLog.setDirectory(LogSettings::trafficFolder());
    connect(LogSettings::notifier(), &LogSettings::Notifier::changed, this, [this] {
        m_trafficLog.flush();
        m_trafficLog.setDirectory(LogSettings::trafficFolder());
        AppLog::setDirectory(LogSettings::appLogFolder());
        if (!LogSettings::saveTraffic())
            m_trafficLog.close();
        m_trafficLogFailed = false;
    });
    m_logFlushTimer = new QTimer(this);
    m_logFlushTimer->start(1000);
    connect(m_logFlushTimer, &QTimer::timeout, this, [this] { m_trafficLog.flush(); });

    connect(AppLog::notifier(), &AppLog::Notifier::appended, this,
            [this](quint64, const QDateTime &, const QString &text) { maybeRecordEvent(text); }, Qt::QueuedConnection);
    connect(m_console, &ConsolePanel::logLine, this, [this](const QString &marker, const QString &text) {
        m_recentTerminalLines.append(marker + QLatin1Char(' ') + text);
        if (m_recentTerminalLines.size() > 200)
            m_recentTerminalLines.remove(0, m_recentTerminalLines.size() - 200);
        maybeRecordEvent(text);
        // 流程运行中：自动化的日志也记进这次的报告
        if (marker == QStringLiteral("⚙"))
            m_flowReport.addLine(text, QDateTime::currentDateTime());
        // 上位机的提示(已连接、断开、导出、出错……)也记进运行日志，排查问题时知道当时发生了什么
        if (marker == QStringLiteral("•"))
            qInfo().noquote() << text;
        if (!LogSettings::saveTraffic() || m_trafficLogFailed)
            return;
        if (!m_trafficLog.append(marker + QLatin1Char(' ') + text)) {
            m_trafficLogFailed = true;  // 先标上，下面这条提示自己也会进来，不能再提示一次
            m_console->appendInfo(tr("收发记录写不进文件：%1(在「设置」→「日志」里换个文件夹)").arg(m_trafficLog.lastError()));
        }
    });

    // 流程报告：开始时记下流程名、方案、触发的那一行；结束时写文件
    connect(m_runner, &Automation::FlowRunner::runningChanged, this, [this](bool running) {
        if (!running)
            return;
        const QDateTime now = QDateTime::currentDateTime();
        m_flowReport.start(m_runner->currentPath().section(QStringLiteral(" › "), 0, 0),
                           m_profiles ? m_profiles->currentName() : QString(), now);
        if (!m_reportTrigger.isEmpty())
            m_flowReport.addLine(tr("规则触发：收到「%1」").arg(m_reportTrigger), now);
    });
    connect(m_runner, &Automation::FlowRunner::finished, this,
            [this](Automation::FlowRunner::Result result, const QString &message) {
        m_flowReport.finish(result == Automation::FlowRunner::Result::Success,
                            Automation::FlowRunner::resultText(result), message, QDateTime::currentDateTime());
        qInfo().noquote() << QStringLiteral("流程「%1」%2%3").arg(m_runningFlowName, Automation::FlowRunner::resultText(result),
                                                             message.isEmpty() ? QString() : QStringLiteral("：") + message);
        writeFlowReport();
    });
}

void MainWindow::writeFlowReport()
{
    if (!LogSettings::saveFlowReports() || !m_flowReport.isFinished())
        return;
    // 按月分文件夹：流程报告/2026-11/2026-11-10_093000_固件更新_成功.txt
    const QString folder = QDir(LogSettings::flowReportFolder())
                               .filePath(QDate::currentDate().toString(QStringLiteral("yyyy-MM")));
    QString error;
    if (!QDir().mkpath(folder)) {
        error = tr("建不了文件夹 %1").arg(folder);
    } else {
        QFile file(QDir(folder).filePath(m_flowReport.fileName()));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || file.write(m_flowReport.text().toUtf8()) < 0)
            error = tr("写不了 %1：%2").arg(file.fileName(), file.errorString());
    }
    if (!error.isEmpty())
        m_console->appendInfo(tr("流程报告没存下来：%1").arg(error));
}

bool MainWindow::startFlow(const QString &flowId, int delayMs, const QString &triggerLine, const QString &triggerValue,
                           int fromStep, bool offline, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
#ifdef __EMSCRIPTEN__
    if (m_web) {
        webTool("run_flow", {{"flow_id", flowId}, {"from_step", fromStep}});
        return true;
    }
#endif
    const Automation::Flow *flow = m_automation->findFlow(flowId);
    if (!flow)
        return fail(tr("找不到指定流程"));
    if (fromStep < 0 || (fromStep > 0 && size_t(fromStep) >= flow->steps.size()))
        return fail(tr("起始步骤超出流程范围"));
    const QString flowName = flow->name;
    // 只做本机操作(计算校验、文件标签……)的流程不用连接设备
    if (!offline && !activeSource() && !Automation::flowNeedsDevice(m_automation->flows(), flowId))
        offline = true;
    if (!activeSource() && !offline) {
        m_console->appendAutomation(tr("未连接，没有运行流程「%1」").arg(flowName));
        statusBar()->showMessage(tr("先连接设备(或者连接方式选「测试数据」再连接)再运行流程"), 3000);
        return fail(tr("未连接设备，无法运行流程"));
    }
    if (m_startingFlow || m_runner->isRunning())
        return fail(tr("已有流程正在准备或运行"));

    m_startingFlow = true;
    m_ruleEngine->setBusy(true);
    const auto unlock = qScopeGuard([this] {
        m_startingFlow = false;
        m_ruleEngine->setBusy(m_runner->isRunning());
    });

    // 流程里用到了「运行前询问」的变量(序列号、型号……)：先弹窗问，取消就不运行
    const QStringList asked = m_automation->askVariables(flowId);
    if (!asked.isEmpty() && !VariablePrompt::ask(this, m_automation, flowName, asked, flowId)) {
        m_console->appendAutomation(tr("取消了，没有运行流程「%1」").arg(flowName));
        return fail(tr("已取消运行流程"));
    }
    if ((!offline && !activeSource()) || !m_automation->findFlow(flowId) || m_runner->isRunning())
        return fail(tr("流程或设备状态已变化，未启动流程"));

    // 关联本机目录的文件夹先按电脑上的目录同步一遍(监视器可能还没来得及刷新，或目录太多没监视)
    if (m_filePanel && Automation::flowUsesFileArea(m_automation->flows(), flowId))
        m_filePanel->refreshAllLinkedFolders();
    // 要传的文件先查一遍(变量已经换成刚填的值)：文件区里没有、电脑上找不到的，跑到一半才失败(可能已经擦了一半)
    const QStringList problems =
        Automation::transferProblems(m_automation->runtimeFlows(), flowId, *m_files, m_automation->variables());
    if (!problems.isEmpty()) {
        m_console->appendAutomation(tr("流程「%1」要传的文件对不上：%2").arg(flowName, problems.join(QStringLiteral("；"))));
#ifdef __EMSCRIPTEN__
        // 浏览器没有桌面文件区。不要在网络回调里进入嵌套事件循环，也不要带着缺失文件开始刷写。
        const QString message = tr("未运行流程「%1」。请在桌面端检查文件并运行流程。\n\n%2")
                                    .arg(flowName, problems.join('\n'));
        auto *warning = new QMessageBox(QMessageBox::Warning, tr("要传的文件对不上"), message, QMessageBox::Ok, this);
        warning->setAttribute(Qt::WA_DeleteOnClose);
        warning->open();
        return fail(message);
#else
        QMessageBox box(QMessageBox::Warning, tr("要传的文件对不上"),
                        tr("流程「%1」要传的文件在这台电脑上对不上：\n\n%2\n\n"
                           "到「文件」标签添加文件、打好标签，或者点「在文件夹里找…」找回；也可能是变量的值写错了。")
                            .arg(flowName, problems.join('\n')),
                        QMessageBox::NoButton, this);
        QPushButton *runAnyway = box.addButton(tr("仍然运行"), QMessageBox::AcceptRole);
        box.addButton(tr("不运行"), QMessageBox::RejectRole);
        box.setDefaultButton(qobject_cast<QPushButton *>(box.buttons().last()));
        box.exec();
        if (box.clickedButton() != runAnyway)
            return fail(tr("已取消运行流程"));
#endif
    }
    if ((!offline && !activeSource()) || !m_automation->findFlow(flowId) || m_runner->isRunning())
        return fail(tr("流程或设备状态已变化，未启动流程"));

    m_runner->setRecordFolder(LogSettings::recordFolder());  // 日志文件夹在设置里可能改过
    m_reportTrigger = triggerLine;  // 流程报告开头写上是哪一行触发的
    const bool started = m_runner->start(flowId, delayMs, triggerLine, triggerValue, fromStep);
    m_reportTrigger.clear();
    return started || fail(tr("流程执行器未接受启动请求"));
}

// 状态栏：命令行看不见时显示最新一条回复和未读条数；count 为 0(都看过了)就藏起来
void MainWindow::showUnreadReply(int count, const QString &line)
{
    m_replyButton->setVisible(count > 0);
    if (count == 0)
        return;
    // elidedText：太长就截断，末尾加"…"，免得一行很长的回复把状态栏撑开
    const QString shown = m_replyButton->fontMetrics().elidedText(line, Qt::ElideRight, 360);
    m_replyButton->setText(count > 1 ? tr("← %1 · %2 条未读").arg(shown).arg(count) : tr("← %1").arg(shown));
}
