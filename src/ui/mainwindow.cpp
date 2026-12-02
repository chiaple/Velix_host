#include "ui/mainwindow.h"
#include "automation/describe.h"
#include "ui/variableprompt.h"
#include "comm/pluginprotocol.h"
#include "comm/recordingframes.h"
#include "data/pluginregistry.h"
#include "data/perfmonitor.h"
#include "ui/ambientrenderer.h"
#include "ui/connectionpopover.h"

#include "ui/glowfader.h"

#include "comm/replaysource.h"
#include "comm/serverbridge.h"
#include "ui/pluginmanager.h"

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
#include <QFileDialog>
#include <QFontDatabase>
#include <QSaveFile>
#include <QIcon>
#include <QInputDialog>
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
#include <QScopeGuard>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionToolBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QStatusBar>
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
#include "comm/customprotocol.h"
#include "comm/customprotocolstore.h"
#include "comm/modbussource.h"
#include "comm/filetransfer.h"
#include "comm/datasource.h"
#include "comm/recording.h"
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
#endif
#ifdef Q_OS_WIN
#include "ui/winwindow.h"
#endif
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/channelprofilesdialog.h"
#include "ui/customprotocoldialog.h"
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
#include "ui/sidebar.h"
#include "ui/soundplayer.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/workspace.h"
#include "ui/helptext.h"
#include "ui/logsettings.h"
#include "data/applog.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <utility>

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
        const qint64 oldest = qMax(m_store->totalFrames() - m_store->bufferedFrames(), newest - 10000);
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
        m_console->appendInfo(tr("function 在后台算不过来，跳过了 %L1 帧没算(这些帧的输出留空)。"
                                 "可以把脚本写简单些，或者在「设置」→「数据」里把「function 最长延时」调大")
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
    setupStatusBar();
    connectDataFlow();
    setupShortcuts();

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

    // 检查更新：启动后等几秒再悄悄查(不跟启动抢网络和时间)，有新版本状态栏右边会出现提示
    m_updates = new UpdateChecker(this);
    connect(m_updates, &UpdateChecker::newVersion, this, [this](const ReleaseInfo &release) {
        m_updateButton->setText(tr("有新版本 %1").arg(release.version));
        m_updateButton->setToolTip(tr("点一下看更新说明，去下载"));
        m_updateButton->disconnect();  // 去掉上一次查到时连的(再查一次可能是更新的版本)
        connect(m_updateButton, &QToolButton::clicked, this, [this, release] { showUpdate(release); });
        m_updateButton->show();
    });
    if (QSettings().value(QStringLiteral("checkUpdates"), true).toBool())
        QTimer::singleShot(5000, this, [this] { checkForUpdates(true); });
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
    m_popoverConnect = new QPushButton(tr("连接"), m_connectionPopover);
    m_popoverConnect->setObjectName(QStringLiteral("popoverConnect"));
    connect(m_popoverConnect, &QPushButton::clicked, this, [this] {
        m_connectionPopover->hide();
        toggleConnection();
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
    // 参数只在卡片里改：收起时更新按钮上的文字
    connect(m_connectionPopover, &ConnectionPopover::hidden, this, &MainWindow::updateConnectionChip);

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

    // 最右边：设置。外观、导出 / 导入、检查更新都收在这一个菜单里，工具栏少一个按钮
    auto *spacer = new QWidget(bar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *config = new QPushButton(tr("设置"), bar);
    config->setObjectName(QStringLiteral("settingsButton"));
    m_settingsButton = config;
    config->setToolTip(tr("打开设置窗口"));
    connect(config, &QPushButton::clicked, this, [this] {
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
        actions.functionMaxDelay = [this] { return m_functions->maxDelayMs(); };
        actions.setFunctionMaxDelay = [this](int ms) {
            m_functions->setMaxDelayMs(ms);
            QSettings().setValue(QStringLiteral("functions/maxDelayMs"), m_functions->maxDelayMs());
        };
        actions.exportConfig = [this] { exportConfig(); };
        actions.importConfig = [this] { importConfig(); };
        actions.restoreImport = [this] {
            importConfigFile(layoutFilePath() + QStringLiteral(".before-import.velix"));
        };
        actions.restoreImportAvailable = QFile::exists(layoutFilePath() + QStringLiteral(".before-import.velix"));
        SettingsDialog dialog(actions, this);
        dialog.exec();
    });


    bar->addWidget(spacer);
    bar->addWidget(config);

    // 窗口窄、按钮放不下时，右边的 » 展开：工具栏临时变高、盖在下面的内容上。
    // 平时工具栏底色可能是半透明的(背景图 / 毛玻璃 + 面板不透明度)，展开那部分会透出底下的标签页，
    // 所以工具栏的底色在 eventFilter 里自己画：先把这块换成窗口背景再画工具栏底色(跟顶部一样透明)。
    // » 是 Qt 自己建的按钮，名字固定叫 qt_toolbar_ext_button，点一下切换展开 / 收起(toggled)，切换时整条重画
    if (auto *extension = bar->findChild<QToolButton *>(QStringLiteral("qt_toolbar_ext_button")))
        connect(extension, &QToolButton::toggled, bar, qOverload<>(&QWidget::update));
    bar->installEventFilter(this);  // 工具栏的底色在 eventFilter 里画
}

void MainWindow::setupTitleBar(QToolBar *bar)
{
    // 只在 macOS 上做，要 Qt 6.9 以上(这两个窗口标志是 6.9 新加的)。
    // Windows 上标题栏照常显示，颜色跟着白天 / 夜间(在 Theme 里设置)；以后再做合并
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
    if (event->type() == QEvent::WindowStateChange && m_titleBarInset)
        m_titleBarInset->setVisible(!isFullScreen());
    // 全屏显示页面时被系统退出了全屏(macOS 绿色按钮、切桌面)：界面也还原
    if (event->type() == QEvent::WindowStateChange && m_presenting && !isFullScreen())
        QTimer::singleShot(0, this, [this] {
            if (m_presenting && !isFullScreen())
                setPresenting(false);
        });
    QMainWindow::changeEvent(event);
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
    m_workspace->setFrameLog(m_frameLog);
    // 插件：启动时扫一遍插件文件夹，读布局之前就要加载好(布局里可能有插件做的控件)
    m_plugins = new PluginManager(this);
    m_plugins->load(PluginManager::defaultFolders());
    m_workspace->setPlugins(m_plugins);
    refreshProtocolBox();  // 协议插件进「协议」下拉框(工具栏这时可能还没建，没建就等它建时再列)
    for (const QString &line : m_plugins->loaded())
        qInfo().noquote() << tr("已加载插件：%1").arg(line);
    for (const QString &line : m_plugins->errors()) {
        qWarning().noquote() << tr("插件加载不了：%1").arg(line);
        m_console->appendInfo(tr("插件加载不了：%1").arg(line));
    }
    m_decoder->setFrameLog(m_frameLog);
    m_commandPanel = new CommandPanel(m_commands, this);
    m_flowPanel = new FlowPanel(m_automation, m_profiles, m_commands, m_files, this);
    m_filePanel = new FilePanel(m_files, this);
    m_console->setFileStore(m_files);
    m_console->setCommandStore(m_commands);
    auto *channelPanel = new ChannelPanel(m_store, m_functions, this);
    channelPanel->setChannelProfiles(m_workspace->channelProfiles());
    channelPanel->setTimeWindow(m_workspace->timeWindow());  // 设了 Δt 时列表里多一行「帧间隔」
    m_sidebar = new SideBar(channelPanel, m_commandPanel, m_flowPanel,
                            m_filePanel, this);

    // 只收起一边时用的展开按钮：工作台收起时 » 在侧边栏左上角，侧边栏收起时 « 在工作台右上角
    auto *expandWorkspace = new QToolButton(this);
    expandWorkspace->setObjectName(QStringLiteral("sidebarToggle"));
    expandWorkspace->setAutoRaise(true);
    Theme::setButtonIcon(expandWorkspace, QStringLiteral("chevrons-right"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    expandWorkspace->setToolTip(tr("展开工作台(示波器、按钮、数值……)"));
    connect(expandWorkspace, &QToolButton::clicked, this, [this] { m_workspace->setCollapsed(false); });
    m_expandWorkspace = expandWorkspace;
    m_expandWorkspace->hide();
    m_sidebar->setLeftCornerWidget(m_expandWorkspace);

    m_expandSidebar = new QWidget(this);
    auto *expandSidebar = new QToolButton(m_expandSidebar);
    expandSidebar->setObjectName(QStringLiteral("sidebarToggle"));
    expandSidebar->setAutoRaise(true);
    Theme::setButtonIcon(expandSidebar, QStringLiteral("chevrons-left"), QStringLiteral("mutedText"), 14, QStringLiteral("text"));
    expandSidebar->setToolTip(tr("展开侧边栏(通道、指令、自动化、文件)"));
    connect(expandSidebar, &QToolButton::clicked, this, [this] { m_sidebar->setCollapsed(false); });
    auto *expandLayout = new QHBoxLayout(m_expandSidebar);
    expandLayout->setContentsMargins(0, 0, 0, 0);
    expandLayout->addWidget(expandSidebar);
    m_expandSidebar->hide();
    m_workspace->addHeaderWidget(m_expandSidebar);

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

    setCentralWidget(m_mainSplitter);
}

// 重新分配分隔条两边的宽度：展开时侧边栏回到记下的宽度，收起时只留窄边，其余都给工作台。
// 侧边栏收起后自己变窄了，但 QSplitter 不会自动把空出来的宽度分给工作台，要这里分一次
// 工作台收起时反过来：工作台只留窄边，其余都给侧边栏
//
// 只收起一边时，收起的那边整个藏起来(QSplitter 不给藏起来的控件分地方)，
// 展开按钮放到另一边的标题栏里；两边都收起时才留两条窄边(不然展开按钮没地方放)
void MainWindow::applySidebarWidth()
{
    const bool workspaceCollapsed = m_workspace->isCollapsed();
    const bool sidebarCollapsed = m_sidebar->isCollapsed();
    m_workspace->setVisible(!workspaceCollapsed || sidebarCollapsed);
    m_sidebar->setVisible(!sidebarCollapsed || workspaceCollapsed);
    m_expandWorkspace->setVisible(workspaceCollapsed && !sidebarCollapsed);
    m_expandSidebar->setVisible(sidebarCollapsed && !workspaceCollapsed);
    if (workspaceCollapsed != sidebarCollapsed)
        return;  // 只剩一边显示着，整个宽度都是它的

    const int available = m_mainSplitter->contentsRect().width() - m_mainSplitter->handleWidth();
    if (workspaceCollapsed && sidebarCollapsed) {
        // 两边都收着：两边都限宽的话整块地方会被挤窄，所以让工作台这边不限宽，窄边靠左、其余空着
        m_workspace->setMaximumWidth(QWIDGETSIZE_MAX);
        m_mainSplitter->setSizes({available - m_sidebar->minimumWidth(), m_sidebar->minimumWidth()});
        return;
    }
    m_mainSplitter->setSizes({available - m_sidebarWidth, m_sidebarWidth});
}

void MainWindow::setupStatusBar()
{
    m_stateLabel = new QLabel(this);
    m_stateLabel->setObjectName(QStringLiteral("connectionState"));
    m_statsLabel = new QLabel(this);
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
    statusBar()->addPermanentWidget(m_statsLabel);  // 靠右，不会被临时消息盖住

    // 命令行看不见的时候，设备的最新一条回复显示在这里，点一下切到命令行
    m_replyButton = new QToolButton(this);
    m_replyButton->setObjectName(QStringLiteral("latestReply"));
    m_replyButton->setToolTip(tr("点一下打开终端"));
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
            return tr("每来一帧数据(持续生成时每个采样点)都要跑一遍脚本：把脚本写简单些(循环、大数组放到 ctx.state 里只算一次)，"
                      "降低设备的发送帧率 / 持续生成的采样率，或者在「设置」→「数据」里给 function 设一个最长延时(放到后台算)");
        case PerfMonitor::Kind::Waveform:
            return tr("画的点太多：减少横轴显示的点数、少显示几个通道，或者把这个示波器缩小一些；"
                      "屏幕是 120 / 144 Hz 的话，在「设置」→「常规」→「示波器刷新率」设成最高 60 Hz 能省一大半");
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

void MainWindow::toggleRecording()
{
    if (m_recorder->isRecording()) {
        m_recorder->stop();
        m_console->appendInfo(tr("录制结束，存在 %1(%L2 字节)").arg(m_recorder->path()).arg(m_recorder->bytesRecorded()));
        if (m_csvStream.isActive()) {
            m_csvTimer->stop();
            waitForFunctions(tr("停止录制"));  // 等 function 在后台算完，最后一点的输出才不是空的
            m_csvStream.stop(*m_store, m_workspace->timeWindow()->frameIntervalUs());
            m_console->appendInfo(m_csvStream.framesLost() > 0
                                      ? tr("CSV 存在 %1(%L2 行；%L3 帧来不及写，被挤出了缓冲区)")
                                            .arg(m_csvStream.path()).arg(m_csvStream.rowsWritten())
                                            .arg(m_csvStream.framesLost())
                                      : tr("CSV 存在 %1(%L2 行)").arg(m_csvStream.path()).arg(m_csvStream.rowsWritten()));
        }
        updateRecordButton();
        return;
    }
    const QString name = QCoreApplication::translate("MainWindow", "/Velix 录制 %1.vxrec").arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"));
    const QString path = QFileDialog::getSaveFileName(this, tr("录制到"), QDir::homePath() + name, tr("Velix 录制 (*.vxrec)"));
    QString error;
    QJsonObject metadata;
    // 名字沿用 virtualTimeOrigin：老版本的录制文件也是这个键
    metadata.insert(QStringLiteral("virtualTimeOrigin"), m_functions->currentTime());
    metadata.insert(QStringLiteral("functions"), m_functions->functions());
    metadata.insert("frameIntervalUs", m_workspace->timeWindow()->frameIntervalUs());
    QJsonArray channelMeta;
    for (int c = 0; c < m_store->actualChannelCount(); ++c) {
        const auto &channel = m_store->channel(m_store->actualChannelIndex(c));
        channelMeta.append(QJsonObject{{"name", channel.deviceName}, {"unit", channel.deviceUnit}});
    }
    metadata.insert("channelMeta", channelMeta);
    // 录制时选的协议：参考波形直接读录制文件时按它解析(RecordingFrames)
    {
        const QString key = m_protocolBox ? m_protocolBox->currentData().toString() : QString();
        QJsonObject custom;
        if (key.startsWith(QLatin1String("custom:")) && m_customProtocols) {
            if (const CustomProtocolDefinition *definition = m_customProtocols->find(key.mid(7)))
                custom = definition->toJson();
        }
        const QJsonObject protocol = RecordingFrames::protocolMetadata(key, custom);
        for (auto it = protocol.begin(); it != protocol.end(); ++it)
            metadata.insert(it.key(), it.value());
    }
    if (path.isEmpty() || !m_recorder->start(path, metadata, &error)) {
        if (!error.isEmpty())
            QMessageBox::warning(this, tr("录制"), tr("开始不了录制：%1").arg(error));
        updateRecordButton();
        return;
    }
    m_lastRecordedEvent.clear(); m_lastRecordedEventMs = -1000;
    m_console->appendInfo(tr("开始录制到 %1").arg(path));
    // 「设置」→「数据」里打开了：同时把解析后的通道数据边收边写进同名的 .csv
    if (QSettings().value(QStringLiteral("data/recordCsv"), false).toBool()) {
        const QFileInfo info(path);
        const QString csvPath = info.dir().filePath(info.completeBaseName() + QStringLiteral(".csv"));
        QString csvError;
        if (m_csvStream.start(csvPath, *m_store, &csvError)) {
            if (!m_csvTimer) {
                m_csvTimer = new QTimer(this);
                connect(m_csvTimer, &QTimer::timeout, this, &MainWindow::flushCsvStream);
            }
            m_csvTimer->start(200);
            m_console->appendInfo(tr("同时把通道数据写进 %1").arg(csvPath));
        } else {
            m_console->appendInfo(tr("CSV 开不了：%1(录制照常)").arg(csvError));
        }
    }
    updateRecordButton();
}

void MainWindow::addRecordingMarker()
{
    if (!m_recorder->isRecording()) {
        statusBar()->showMessage(tr("请先开始录制"), 3000);
        return;
    }
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("录制事件标记"), tr("标记内容"), QLineEdit::Normal, {}, &ok);
    if (!ok || text.trimmed().isEmpty()) return;
    QString error;
    if (!m_recorder->addMarker(text, "manual", &error)) QMessageBox::warning(this, tr("录制标记"), error);
    else statusBar()->showMessage(tr("已标记：%1").arg(text.trimmed()), 3000);
    updateRecordButton();
}

void MainWindow::maybeRecordEvent(const QString &text)
{
    if (!m_recordAutomaticEvents || !m_recorder->isRecording()) return;
    const bool error = text.contains("[ERROR]", Qt::CaseInsensitive) || text.contains(QStringLiteral("[错误]"));
    const bool warning = text.contains("[WARN]", Qt::CaseInsensitive) || text.contains(QStringLiteral("[警告]"));
    if (!error && !warning) return;
    const qint64 now = m_recorder->elapsedMs();
    if (text == m_lastRecordedEvent && now - m_lastRecordedEventMs < 1000) return;
    m_lastRecordedEvent = text; m_lastRecordedEventMs = now;
    m_recorder->addMarker(text, error ? "error" : "warning");
}

void MainWindow::flushCsvStream()
{
    QString error;
    // 只写到 function 输出都写好的那一帧：后台算时最近几帧的输出还没回来，先不写，下次再写
    if (!m_csvStream.flush(*m_store, m_workspace->timeWindow()->frameIntervalUs(), &error, m_functions->readyFrames())) {
        m_csvTimer->stop();
        m_console->appendInfo(tr("CSV 写不进去了，停了：%1(录制照常)").arg(error));
    }
}

void MainWindow::updateRecordButton()
{
    const bool recording = m_recorder->isRecording();
    m_recordButton->setChecked(recording);
    const qint64 seconds = m_recorder->elapsedMs() / 1000;
    const qreal ratio = m_recordButton->devicePixelRatioF();
    QPixmap icon(QSize(qRound(20 * ratio), qRound(20 * ratio)));
    icon.setDevicePixelRatio(ratio);
    icon.fill(Qt::transparent);
    {
        QPainter painter(&icon);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::color(recording ? QStringLiteral("danger") : QStringLiteral("text")));
        if (recording) painter.drawRoundedRect(QRectF(4, 4, 12, 12), 1.5, 1.5);
        else painter.drawEllipse(QRectF(4, 4, 12, 12));
    }
    m_recordButton->setIcon(QIcon(icon));
    m_recordButton->setText(QString());
    m_recordButton->setAccessibleName(recording ? tr("停止录制") : tr("开始录制"));
    const QString tip = recording
        ? tr("正在录制 %1:%2，点击停止录制").arg(seconds / 60, 2, 10, QLatin1Char('0'))
                                               .arg(seconds % 60, 2, 10, QLatin1Char('0'))
        : tr("开始录制：保存收到的原始数据为 .vxrec，可通过「回放文件」重放");
    m_recordButton->setToolTip(tip + tr("\n右键可添加事件标记、设置自动标记警告和错误"));
    m_recordButton->setAccessibleDescription(tip);
}

void MainWindow::setupShortcuts()
{
    TimeWindow *window = m_workspace->timeWindow();
    const QHash<QString, std::function<void()>> handlers = {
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
        auto *qaction = new QAction(action.title, this);
        // 窗口级：焦点在命令行、侧边栏、控件里都能用(对话框开着时不触发)
        qaction->setShortcutContext(Qt::WindowShortcut);
        const auto handler = handlers.value(action.id);
        connect(qaction, &QAction::triggered, this, [handler] {
            if (handler)
                handler();
        });
        addAction(qaction);  // 加到窗口上快捷键才生效(不放进任何菜单)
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
        m_expandSidebar->hide();
        m_mainSplitter->setContentsMargins(0, 0, 0, 0);
        showFullScreen();
        return;
    }
    m_mainSplitter->setContentsMargins(12, 12, 12, 12);
    applySidebarWidth();  // 侧边栏、展开按钮照收起状态显示回来
    m_wasMaximized ? showMaximized() : showNormal();
}

void MainWindow::applyShortcuts()
{
    const QHash<QString, QKeySequence> keys = Shortcuts::load();
    for (auto it = m_shortcutActions.cbegin(); it != m_shortcutActions.cend(); ++it)
        it.value()->setShortcut(keys.value(it.key()));
}

// 信号与槽：左边的对象发出信号时，自动调用右边的函数
ConnectionPanel *MainWindow::currentPanel() const
{
    return m_panels.value(m_connectionBox->currentIndex(), m_panels.first());
}

DataSource *MainWindow::activeSource() const
{
    for (ConnectionPanel *panel : m_panels) {
        if (panel->source()->isOpen())
            return panel->source();
    }
    return nullptr;
}

DataSource *MainWindow::connectingSource() const
{
    for (ConnectionPanel *panel : m_panels) {
        if (panel->source()->isConnecting())
            return panel->source();
    }
    return nullptr;
}

void MainWindow::toggleConnection()
{
    // 连着就断开(不管是哪种)；正在连就取消；没连就按下拉框选的方式打开。
    // 正在连的时候不能再开别的：不然两个都连上，数据混在一起，后连上的还会把通道名清掉
    if (DataSource *source = activeSource()) {
        source->close();
        return;
    }
    if (DataSource *source = connectingSource()) {
        source->close();
        m_console->appendInfo(tr("已取消连接"));
        updateConnectionState();
        return;
    }
    // 测试数据固定发 JustFloat / 文字。如果协议下拉框还停在某个自定义协议，
    // 自定义解析器会一帧都认不出来，看起来就像"测试数据没数据"。连测试数据时切回自动识别
    if (currentPanel()->key() == QLatin1String("simulated")
        && m_protocolBox->currentData().toString().startsWith(QLatin1String("custom:"))) {
        const int automatic = m_protocolBox->findData(QStringLiteral("auto"));
        if (automatic >= 0) {
            m_protocolBox->setCurrentIndex(automatic);
            m_console->appendInfo(tr("测试数据固定发 JustFloat / 文字，协议已切回自动识别"));
        }
    }

    QString error;
    if (!currentPanel()->open(&error) && !error.isEmpty())
        statusBar()->showMessage(error, 3000);
}

QJsonObject MainWindow::panelSettings() const
{
    QJsonObject panels;
    for (ConnectionPanel *panel : m_panels)
        panels.insert(panel->key(), panel->saveSettings());
    return panels;
}

void MainWindow::loadPanelSettings(const QJsonObject &panels, const QString &kind)
{
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        if (panels.contains(panel->key()))
            panel->loadSettings(panels.value(panel->key()).toObject());
    }
    const int index = m_connectionBox->findData(kind);
    if (index >= 0 && !activeSource())  // 连着的时候不换(导入配置时可能正连着)
        m_connectionBox->setCurrentIndex(index);
    updateConnectionChip();
}

void MainWindow::updateConnectionChip()
{
    const ConnectionPanel *panel = currentPanel();
    const QString brief = panel->brief();
    m_connectionChip->setFullText(brief.isEmpty() ? panel->title() : tr("%1 · %2").arg(panel->title(), brief));
    // 卡片里的按钮：没连是蓝色「连接」，正在连「取消」，连上了是红框「断开」(红色只给危险操作)
    const char *state = activeSource() ? "connected" : connectingSource() ? "connecting" : "idle";
    m_popoverConnect->setText(activeSource() ? tr("断开") : connectingSource() ? tr("取消连接") : tr("连接"));
    m_popoverConnect->setProperty("state", QString::fromLatin1(state));
    Theme::repolish(m_popoverConnect);
}

void MainWindow::updateConnectionState()
{
    const DataSource *source = activeSource();
    const DataSource *pending = source ? nullptr : connectingSource();
    const bool open = source != nullptr;

    // VELIX 就是连接按钮：颜色表示状态(没连白、正在连橙、连上绿)，点一下连接 / 取消 / 断开
    m_connectionBox->setEnabled(!open && !pending);
    updateConnectionChip();
    for (ConnectionPanel *panel : std::as_const(m_panels))
        panel->setConnected(panel->source()->isOpen() || panel->source()->isConnecting());

    if (source) {
        updateReceiveStatus();
        m_brand->setToolTip(tr("已连接 %1，点一下断开").arg(source->description()));
    } else if (pending) {
        m_stateLabel->setText(tr("● 正在连接 %1…").arg(pending->description()));
        m_brand->setToolTip(tr("正在连接 %1… 点一下取消").arg(pending->description()));
    } else {
        m_commandPanel->stopAllLoops();  // 断开了：循环发送停掉，重新连上不会自己接着发
        m_stateLabel->setText(tr("● 未连接"));
        m_brand->setToolTip(tr("点击连接设备"));
    }

    // 样式表里按 connected / connecting 属性给 VELIX 和状态文字换颜色，改完属性要刷新样式
    m_brand->setProperty("connected", open);
    m_brand->setProperty("connecting", pending != nullptr);
    m_stateLabel->setProperty("connected", source != nullptr);
    statusBar()->setProperty("connected", source != nullptr);  // 连上了整条状态栏变绿(像 VS Code 那样)
    Theme::repolish(m_brand);
    Theme::repolishTree(statusBar());
    updateBrandGlow();  // 字色变了，外面的光晕也跟着换颜色

    m_statsLabel->clear();
}

// 「协议」下拉框：内置三项 + 用户保存的自定义协议。
// 重建时保留当前选择；如果选中的自定义协议被删了，退回自动识别
void MainWindow::refreshProtocolBox()
{
    if (!m_protocolBox || !m_customProtocols)
        return;

    const QString current = m_protocolBox->currentData().toString();
    {
        const QSignalBlocker blocker(m_protocolBox);  // 重建时别触发 currentIndexChanged
        m_protocolBox->clear();
        m_protocolBox->addItem(tr("自动识别"), QStringLiteral("auto"));
        m_protocolBox->addItem(tr("仅 JustFloat"), QStringLiteral("justfloat"));
        m_protocolBox->addItem(tr("仅文字 / FireWater"), QStringLiteral("text"));
        for (const CustomProtocolDefinition &definition : m_customProtocols->definitions())
            m_protocolBox->addItem(definition.name, QStringLiteral("custom:") + definition.name);
        for (const VelixProtocolPlugin *plugin : PluginRegistry::protocols())  // 协议插件
            m_protocolBox->addItem(tr("%1(插件)").arg(plugin->name()), QStringLiteral("plugin:") + plugin->type());

        int index = m_protocolBox->findData(current);
        if (index < 0)
            index = 0;
        m_protocolBox->setCurrentIndex(index);
    }
    applyProtocol();  // 信号被挡住了，这里手动应用一次
}

void MainWindow::applyProtocol()
{
    if (!m_protocolBox || !m_decoder)
        return;

    const QString key = m_protocolBox->currentData().toString();
    if (key.startsWith(QLatin1String("custom:")) && m_customProtocols) {
        const QString name = key.mid(int(QLatin1String("custom:").size()));
        if (const CustomProtocolDefinition *definition = m_customProtocols->find(name)) {
            m_decoder->setCustomParser(definition->makeParser());
            m_decoder->setDescriptorSyntax(definition->descriptors);
            m_decoder->setMode(StreamDecoder::Mode::Custom);
            applyCustomChannels();
            return;
        }
    }

    if (key.startsWith(QLatin1String("plugin:"))) {
        if (const VelixProtocolPlugin *plugin = PluginRegistry::protocol(key.mid(7))) {
            m_decoder->setCustomParser(std::make_unique<PluginProtocolParser>(plugin));
            m_decoder->setDescriptorSyntax({});
            m_decoder->setMode(StreamDecoder::Mode::Custom);
            applyCustomChannels();
            return;
        }
    }

    // 内置格式（或者选中的自定义协议已经不在了：退回自动识别）
    m_decoder->setDescriptorSyntax({});
    m_decoder->setCustomParser(nullptr);
    if (key == QLatin1String("justfloat"))
        m_decoder->setMode(StreamDecoder::Mode::JustFloatOnly);
    else if (key == QLatin1String("text"))
        m_decoder->setMode(StreamDecoder::Mode::TextOnly);
    else
        m_decoder->setMode(StreamDecoder::Mode::Auto);
}

// 自定义协议的通道名 / 单位。连接时 ChannelStore 会 reset，所以连上之后要再套一次
void MainWindow::applyCustomChannels()
{
    if (!m_protocolBox || !m_customProtocols || !m_store)
        return;
    const QString key = m_protocolBox->currentData().toString();
    if (key.startsWith(QLatin1String("plugin:"))) {
        if (const VelixProtocolPlugin *plugin = PluginRegistry::protocol(key.mid(7)))
            m_store->applyMeta(PluginProtocolParser(plugin).channels());
        return;
    }
    if (!key.startsWith(QLatin1String("custom:")))
        return;
    if (const CustomProtocolDefinition *definition =
            m_customProtocols->find(key.mid(int(QLatin1String("custom:").size())))) {
        m_store->applyMeta(definition->channels());
    }
}

// 设置 → 自定义协议…：列表 + 表单 + 解析测试；保存前检查格式，改完刷新协议下拉框
void MainWindow::editCustomProtocols()
{
    if (!m_customProtocols)
        return;

    CustomProtocolDialog dialog(m_customProtocols->toJson(), this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    QString error;
    if (!m_customProtocols->fromJson(dialog.protocols(), &error)) {
        QMessageBox::warning(this, tr("自定义协议"), error);
        return;
    }
    m_customProtocols->save();
    refreshProtocolBox();
    m_console->appendInfo(tr("自定义协议已更新"));
}

// VELIX 外面那圈光晕的颜色：
//   没连、鼠标不在上面 -> 不发光；移上去 -> 强调蓝(告诉用户能点)
//   正在连接 -> 橙色；连上 -> 绿色(不用移鼠标也看得见)
//   连上 / 连接中鼠标移上去 -> 红色(点一下会断开 / 取消)
void MainWindow::updateBrandGlow()
{
    if (!m_brand || !m_brandGlow)
        return;

    const bool connected = m_brand->property("connected").toBool();
    const bool connecting = m_brand->property("connecting").toBool();

    QString key;
    if (connected)
        key = m_brandHovered ? QStringLiteral("danger") : QStringLiteral("success");
    else if (connecting)
        key = m_brandHovered ? QStringLiteral("danger") : QStringLiteral("warning");
    else if (m_brandHovered)
        key = QStringLiteral("accent");

    QColor color = key.isEmpty() ? QColor() : Theme::color(key);
    if (color.isValid()) {
        color = color.lighter(135);  // 光晕比字本身亮一点，在深色底上才看得出来
        color.setAlpha(255);
    }
    // 连上 / 连接中、鼠标不在上面时让光晕“呼吸”：一眼就看得出现在是活的。
    // 颜色、亮灭、呼吸的开关都是渐变的(GlowFader)；没连、鼠标不在上面就慢慢熄灭
    const bool pulse = !m_brandHovered && (connected || connecting);
    m_brandFader->setTarget(color, pulse);

    // 字的颜色：跟光晕同一个状态，没连、鼠标不在上面是普通文字色
    QString textKey = key.isEmpty() ? QStringLiteral("text") : key;
    if (m_brandPressed && textKey == QLatin1String("accent"))
        textKey = QStringLiteral("accentPressed");
    m_brandTextFader->setTarget(Theme::color(textKey), false);
}

// 状态栏右侧：这一秒收到多少帧、多少行文字、多少认不出的字节、多少数据量
void MainWindow::updateLinkStats()
{
    updateReceiveStatus();
    const StreamDecoder::Stats now = m_decoder->stats();
    const StreamDecoder::Stats &last = m_lastStats;

    if (activeSource()) {
        QString text = tr("%L1 帧/s · 文字 %L2 行/s · 未识别 %L3 B/s · %4 KB/s")
                           .arg(now.frames - last.frames)
                           .arg(now.lines - last.lines)
                           .arg(now.unknownBytes - last.unknownBytes)
                           .arg((now.bytes - last.bytes) / 1024.0, 0, 'f', 1);
        if (m_decoder->lockedChannels() > 0)
            text.prepend(tr("JustFloat %1 通道 · ").arg(m_decoder->lockedChannels()));

        // 认不出的字节每秒 1 KB 以上、占收到的一半以上，连着 3 秒：多半是协议或波特率选错了。
        // 只看状态栏的「未识别 xxx B/s」很容易漏掉，在状态栏标出来，命令行里也提示一次。
        // 终端模式下设备发的颜色、光标控制字符本来就不是波形，不提示
        const qint64 bytes = now.bytes - last.bytes;
        const qint64 unknown = now.unknownBytes - last.unknownBytes;
        if (!m_console->terminalMode() && unknown >= 1024 && unknown * 2 >= bytes)
            ++m_garbledSeconds;
        else
            m_garbledSeconds = 0;
        QString hint;
        if (m_garbledSeconds >= 3) {
            hint = m_decoder->mode() == StreamDecoder::Mode::Auto
                ? tr("收到的数据一大半认不出来(每秒约 %L1 字节)：检查波特率、串口参数对不对；"
                     "设备发的是自己的格式的话，在「设置」→「协议」里配置自定义协议").arg(unknown)
                : tr("收到的数据一大半认不出来(每秒约 %L1 字节)：协议选的是「%2」，可能选错了，试试「自动识别」")
                      .arg(unknown).arg(m_protocolBox->currentText());
            text += tr(" · ⚠ 大多认不出来");
            if (!m_garbledHinted) {
                m_garbledHinted = true;
                m_console->appendInfo(hint);
            }
        }
        m_statsLabel->setText(text);
        m_statsLabel->setToolTip(hint);
    }
    m_lastStats = now;
}

void MainWindow::updateReceiveStatus()
{
    const DataSource *source = activeSource();
    if (!source)
        return; // 未连接/正在连接由 updateConnectionState 处理
    const QString state = !m_lastReceive.isValid() ? tr("等待数据")
        : m_lastReceive.elapsed() >= 2000 ? tr("暂无新数据") : tr("正在接收");
    m_stateLabel->setText(tr("● 已连接 %1 · %2").arg(source->description(), state));
    m_stateLabel->setToolTip(tr("连接状态与图表暂停互不影响；暂无新数据不代表连接已断开"));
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
    if (confirmManualSend(shown))
        sendBytes(data, shown);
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
void MainWindow::sendBytes(const QByteArray &data, const QString &shown)
{
    DataSource *source = activeSource();
    if (!source) {
        m_console->appendInfo(tr("未连接，没有发送：%1").arg(shown));
        // 从「指令」标签或者按钮控件发的时候命令行可能看不见，状态栏也提示一下
        statusBar()->showMessage(tr("未连接，没有发送：%1").arg(shown), 3000);
        return;
    }
    source->write(data);
    m_console->appendSent(shown);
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

void MainWindow::startFlow(const QString &flowId, int delayMs, const QString &triggerLine, const QString &triggerValue,
                           int fromStep, bool offline)
{
    const Automation::Flow *flow = m_automation->findFlow(flowId);
    if (!flow)
        return;
    const QString flowName = flow->name;
    if (!activeSource() && !offline) {
        m_console->appendAutomation(tr("未连接，没有运行流程「%1」").arg(flowName));
        statusBar()->showMessage(tr("先连接设备(或者连接方式选「测试数据」再连接)再运行流程"), 3000);
        return;
    }
    if (m_startingFlow || m_runner->isRunning())
        return;  // 正在弹确认框或已经有流程在跑：不重入启动

    m_startingFlow = true;
    m_ruleEngine->setBusy(true);
    const auto unlock = qScopeGuard([this] {
        m_startingFlow = false;
        m_ruleEngine->setBusy(m_runner->isRunning());
    });

    // 流程里用到了「运行前询问」的变量(序列号、型号……)：先弹窗问，取消就不运行
    const QStringList asked = m_automation->askVariables(flowId);
    if (!asked.isEmpty() && !VariablePrompt::ask(this, m_automation, flowName, asked)) {
        m_console->appendAutomation(tr("取消了，没有运行流程「%1」").arg(flowName));
        return;
    }
    if ((!offline && !activeSource()) || !m_automation->findFlow(flowId) || m_runner->isRunning())
        return;

    // 要传的文件先查一遍(变量已经换成刚填的值)：文件区里没有、电脑上找不到的，跑到一半才失败(可能已经擦了一半)
    const QStringList problems = Automation::transferProblems(m_automation->runtimeFlows(), flowId, *m_files);
    if (!problems.isEmpty()) {
        m_console->appendAutomation(tr("流程「%1」要传的文件对不上：%2").arg(flowName, problems.join(QStringLiteral("；"))));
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
            return;
    }
    if ((!offline && !activeSource()) || !m_automation->findFlow(flowId) || m_runner->isRunning())
        return;

    m_runner->setRecordFolder(LogSettings::recordFolder());  // 日志文件夹在设置里可能改过
    m_reportTrigger = triggerLine;  // 流程报告开头写上是哪一行触发的
    m_runner->start(flowId, delayMs, triggerLine, triggerValue, fromStep);  // 已经有流程在跑就不启动(返回 false)
    m_reportTrigger.clear();
}

// 手动发文件(文件区的「发送」、命令行的「文件」菜单)：每次弹窗口选传输方式再发，传错方式板子那边没反应、容易误会。
// 窗口里先填上次手动发用的；第一次用老版本在这个文件上设的；都没有用默认的(YMODEM)。
// 流程的「传输文件」步骤在步骤里设好，不弹
void MainWindow::sendFile(const QString &fileId)
{
    const int index = m_files->indexOf(fileId);
    if (index < 0)
        return;
    const FileEntry file = m_files->at(index);  // 拷一份：窗口开着时文件区可能变

    TransferOptions options;
    QSettings settings;
    const QJsonObject last = QJsonDocument::fromJson(settings.value(QStringLiteral("transfer/lastManual")).toByteArray()).object();
    if (!last.isEmpty())
        TransferOptions::fromJson(last, options, nullptr);
    else if (file.hasLegacyOptions)
        options = file.legacyOptions;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("发送文件"));
    auto *what = new QLabel(tr("「%1」 · %2").arg(file.name, QDir::toNativeSeparators(file.path)), &dialog);
    what->setProperty("role", "commandContent");
    what->setWordWrap(true);
    auto *editor = new TransferOptionsEditor(&dialog);
    editor->setObjectName(QStringLiteral("manualTransferOptions"));
    editor->setValue(options);
    auto *note = new QLabel(tr("按设备那边怎么收来选(Bootloader 用的协议)。下次手动发会先填上这次选的；"
                               "流程的「传输文件」步骤在步骤里设"),
                            &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("发送"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(what);
    layout->addWidget(editor);
    layout->addWidget(note);
    layout->addWidget(buttons);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    if (dialog.exec() != QDialog::Accepted)
        return;
    options = editor->value();
    settings.setValue(QStringLiteral("transfer/lastManual"), QJsonDocument(options.toJson()).toJson(QJsonDocument::Compact));

    const QString label = tr("%1 · %2").arg(file.name, options.describe());
    if (!confirmManualSend(label))  // 流程正在跑时，跟手动发命令一样先问一下
        return;

    QByteArray data;
    QString error;
    if (!file.read(&data, &error) || !startTransfer(data, file.fileName(), options, label, false, &error)) {
        m_console->appendInfo(tr("没有发送文件：%1").arg(error));
        statusBar()->showMessage(tr("没有发送文件：%1").arg(error), 5000);
    }
}

bool MainWindow::startTransfer(const QByteArray &data, const QString &fileName, const TransferOptions &options,
                               const QString &label, bool fromFlow, QString *error)
{
    // 外部烧录工具自己连调试器 / USB：没连接也能烧
    DataSource *source = activeSource();
    if (!source && options.protocol != TransferOptions::Protocol::Programmer) {
        *error = tr("未连接");
        return false;
    }
    if (m_transfer) {
        *error = tr("「%1」还没传完").arg(m_transferLabel);
        return false;
    }

    m_transfer = FileTransfer::create(options, this);
    m_transferLabel = label;
    m_transferFromFlow = fromFlow;
    m_decoder->discardPending();  // 解码器里攒着的半截文字(比如设备一直发的 CCC)不要了

    // 传输协议要发的字节直接写给设备，不进命令行(都是二进制)；进度、结果显示在状态栏和命令行
    connect(m_transfer, &FileTransfer::sendRequested, this, [this](const QByteArray &bytes) {
        if (DataSource *current = activeSource())
            current->write(bytes);
    });
    connect(m_transfer, &FileTransfer::logMessage, m_console, &ConsolePanel::appendInfo);
    connect(m_transfer, &FileTransfer::received, m_console, &ConsolePanel::appendReceived);
    connect(m_transfer, &FileTransfer::progress, this, [this](qint64 done, qint64 total) {
        m_transferProgress->setValue(total > 0 ? int(done * 1000 / total) : 1000);
        m_transferText->setText(tr("%1  %2 / %3").arg(m_transferLabel, QLocale().formattedDataSize(done),
                                                        QLocale().formattedDataSize(total)));
    });
    connect(m_transfer, &FileTransfer::finished, this, [this](FileTransfer::Result result, const QString &message) {
        onTransferFinished(int(result), message);
    });

    m_transferProgress->setRange(0, 1000);
    m_transferProgress->setValue(0);
    m_transferText->setText(tr("%1  %2").arg(label, QLocale().formattedDataSize(data.size())));
    m_transferBar->show();
    m_statsLabel->hide();  // 传输时链路统计没什么用，状态栏的位置让给进度
    m_console->appendInfo(tr("开始传输 %1(%2，%3 字节)").arg(label, fileName).arg(data.size()));
    m_transfer->start(data, fileName);
    m_console->flushPending();  // 传输开始了：这几行提示马上显示，排在设备之后的回复前面
    return true;
}

void MainWindow::onTransferFinished(int result, const QString &message)
{
    const auto outcome = FileTransfer::Result(result);
    const QString text = tr("传输 %1 %2：%3").arg(m_transferLabel, FileTransfer::resultText(outcome), message);
    m_console->appendInfo(text);
    m_console->flushPending();  // 传输结果马上显示，设备紧接着打印的文字(收完的报告)排在它后面
    statusBar()->showMessage(text, 8000);
    m_transferBar->hide();
    m_statsLabel->show();

    // 传输对象正在发 finished 信号，不能马上 delete，等这次事件处理完再删
    m_transfer->deleteLater();
    m_transfer = nullptr;

    // 流程发起的：告诉执行引擎结果，流程接着往下走(放在最后：它可能马上又发起下一次传输)
    if (std::exchange(m_transferFromFlow, false))
        m_runner->transferFinished(outcome == FileTransfer::Result::Success, message);
}

void MainWindow::startFlowTransfer(const QString &file, bool ownOptions, const QJsonObject &options,
                                   FileStore::Match fileBy)
{
    // 按编号、名字、标签依次找；找不到或者有好几个对得上，流程这一步失败并说明原因
    QString error;
    const int index = m_files->find(file, fileBy, &error);
    if (index < 0) {
        m_runner->transferFinished(false, error);
        return;
    }
    const FileEntry &entry = m_files->at(index);
    // 步骤里设了传输方式就用它；老流程没设的，用老版本在文件上设的(都没有就是默认的)
    TransferOptions transfer = entry.legacyOptions;
    if (ownOptions && !TransferOptions::fromJson(options, transfer, &error)) {
        m_runner->transferFinished(false, error);
        return;
    }
    QByteArray data;
    const QString label = tr("%1 · %2").arg(entry.name, transfer.describe());
    if (!entry.read(&data, &error) || !startTransfer(data, entry.fileName(), transfer, label, true, &error))
        m_runner->transferFinished(false, error);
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
