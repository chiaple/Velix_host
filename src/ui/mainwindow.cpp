#include "ui/mainwindow.h"
#include "ui/ambientrenderer.h"
#include "ui/focuslogview.h"
#include "ui/connectionpopover.h"

#include "ui/glowfader.h"

#include "comm/replaysource.h"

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
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QMenu>
#include <QMouseEvent>
#include <QFileDialog>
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
#include "ui/backgroundlog.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/connection/modbuspanel.h"
#ifdef VELIX_HAS_RTT
#include "ui/connection/rttpanel.h"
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
#include "ui/workspace.h"
#include "ui/helptext.h"
#include "ui/logsettings.h"
#include "data/applog.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace {

// 工作台布局文件：macOS 上在 ~/Library/Application Support/Velix/VelixHost/workspace.json
QString layoutFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/workspace.json");
}

// 老版本的设置 / .velix 里，协议存的是一个整数(StreamDecoder::Mode)。读旧文件时换成新的字符串键
QString protocolKeyFromLegacyMode(int mode)
{
    switch (mode) {
    case 1:
        return QStringLiteral("justfloat");
    case 2:
        return QStringLiteral("text");
    default:
        return QStringLiteral("auto");
    }
}

} // namespace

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
    m_functions->setVariableReader([this](const QString &name) -> std::optional<QString> {
        const Automation::Variables &running = m_runner->variables();
        if (running.contains(name))
            return running.value(name);
        const Automation::Variables &globals = m_automation->variables();
        if (globals.contains(name))
            return globals.value(name);
        return std::nullopt;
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
#ifdef VELIX_HAS_RTT
    m_panels.append(new RttPanel(this));  // J-Link RTT(网页版没有)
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
        if (m_csvStream.isActive())
            m_csvStream.stop(*m_store, m_workspace->timeWindow()->frameIntervalUs());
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
    // 背景日志：在背景图 / 毛玻璃上面、所有控件下面
    const Theme::Settings settings = Theme::settings();
    const bool focused = logsFocused();
    if (!focused && settings.backgroundLog) {
        m_backgroundLogDamage = m_backgroundLog->repaintRegion(
            rect(), settings.backgroundLogDetailed, settings.backgroundLogHacker);
        m_backgroundLog->paint(painter, rect(), settings.backgroundLogDetailed,
                               settings.backgroundLogOpacity, settings.backgroundLogHacker);
    }
}

bool MainWindow::logsFocused() const
{
    return m_workspace && m_sidebar && m_workspace->isCollapsed() && m_sidebar->isCollapsed();
}

void MainWindow::syncBackgroundLog()
{
    const auto settings = Theme::settings();
    m_backgroundLog->setSource(settings.logSource());
    if (m_focusLogView) {
        m_focusLogView->setVisible(logsFocused());
        if (logsFocused()) {
            positionFocusLog();
            m_focusLogView->refresh();
            m_focusLogView->raise();
        }
    }
    m_backgroundLog->setAnimated(settings.backgroundLog && settings.backgroundLogHacker && !logsFocused());
    update();
}

void MainWindow::positionFocusLog()
{
    if (m_focusLogView && m_mainSplitter)
        m_focusLogView->setGeometry(m_mainSplitter->geometry().adjusted(44, 4, -44, -4));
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

// 按勾选的部分收集配置，每部分一个 JSON(格式见 ConfigBundle)
QJsonObject MainWindow::collectConfig(const QList<ConfigBundle::Part> &parts) const
{
    using ConfigBundle::Part;
    QJsonObject profiles;
    {
        QJsonObject layout;
        m_profiles->save(&layout);  // 所有方案的流程和文件区
        profiles = layout.value("profiles").toObject();
    }

    QJsonObject result;
    for (Part part : parts) {
        QJsonValue value;
        switch (part) {
        case Part::Appearance: {
            QJsonObject appearance = Theme::settings().toJson();
            // 背景图直接塞进文件里(base64 是把二进制换成文字的编码)，到别的电脑上导入也有图
            QFile image(Theme::settings().backgroundImage);
            if (!Theme::settings().backgroundImage.isEmpty() && image.open(QIODevice::ReadOnly)) {
                appearance.insert("imageData", QString::fromLatin1(image.readAll().toBase64()));
                appearance.insert("imageSuffix", QFileInfo(image.fileName()).suffix());
            }
            value = appearance;
            break;
        }
        case Part::Workspace:
            value = layoutForSaving();
            break;
        case Part::Commands:
            value = m_commands->toJson();
            break;
        case Part::Flows:
            value = ConfigBundle::flowsPart(profiles);
            break;
        case Part::Files:
            value = ConfigBundle::filesPart(profiles);
            break;
        case Part::Protocols:
            value = m_customProtocols->toJson();
            break;
        case Part::Connection:
            value = QJsonObject{{"kind", currentPanel()->key()},
                                {"panels", panelSettings()},
                                {"protocol", m_protocolBox->currentData().toString()},
                                {"console", m_console->saveSettings()}};
            break;
        }
        result.insert(ConfigBundle::key(part), value);
    }
    return result;
}

void MainWindow::checkForUpdates(bool quiet)
{
    if (quiet) {
        // 启动时自动查：只在第一次看到某个新版本时弹一次说明。
        // 用户点「以后再说」后，右下角提示还在，下次启动不重复弹。
        auto *context = new QObject(this);
        auto done = [context] { context->deleteLater(); };
        connect(m_updates, &UpdateChecker::newVersion, context, [this, done](const ReleaseInfo &release) {
            done();
            QSettings settings;
            const QString key = QStringLiteral("notifiedUpdateVersion");
            if (settings.value(key).toString() == release.version)
                return;
            settings.setValue(key, release.version);
            showUpdate(release);
        });
        connect(m_updates, &UpdateChecker::upToDate, context, [done](const QString &) { done(); });
        connect(m_updates, &UpdateChecker::failed, context, [done](const QString &) { done(); });
        m_updates->check(QCoreApplication::applicationVersion());
        return;
    }
    // 从菜单点的：查完不管结果都说一声。这三个连接只用这一次：都挂在 context 这个临时对象上，
    // 哪个结果先来都把 context 删掉，三个连接就一起断了(connect 的第三个参数：这个对象没了，连接自动断开)
    auto *context = new QObject(this);
    auto done = [context] { context->deleteLater(); };
    connect(m_updates, &UpdateChecker::newVersion, context, [this, done](const ReleaseInfo &release) {
        done();
        showUpdate(release);
    });
    connect(m_updates, &UpdateChecker::upToDate, context, [this, done](const QString &latest) {
        done();
        QMessageBox::information(this, tr("检查更新"),
                                 tr("已经是最新版本(v%1，最新发布的是 %2)").arg(QCoreApplication::applicationVersion(), latest));
    });
    connect(m_updates, &UpdateChecker::failed, context, [this, done](const QString &error) {
        done();
        QMessageBox::warning(this, tr("检查更新"),
                             tr("没查到最新版本：%1\n可以直接打开 %2 看").arg(error, UpdateChecker::website().toString()));
    });
    m_updates->check(QCoreApplication::applicationVersion());
}

// 有新版本：显示版本号和更新说明，「去下载」打开下载页面(不在程序里下载、替换，自己下载解压覆盖)
void MainWindow::showUpdate(const ReleaseInfo &release)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("有新版本"));
    auto *title = new QLabel(tr("<b>%1</b>  %2<br>现在用的是 v%3")
                                 .arg(release.version, release.date, QCoreApplication::applicationVersion()),
                             &dialog);
    // QTextBrowser：只读的富文本框，setMarkdown 直接把 Markdown 显示成标题、列表、粗体
    auto *notes = new QTextBrowser(&dialog);
    notes->setOpenExternalLinks(true);
    if (release.notes.isEmpty())
        notes->setPlainText(tr("这个版本没有写更新说明，下载页面上可能有"));
    else
        notes->setMarkdown(release.notes);
    auto *buttons = new QDialogButtonBox(&dialog);
    const UpdateAsset package = UpdateChecker::packageFor(release, AppUpdater::platform());
    const bool inApp = !package.url.isEmpty();
    QPushButton *download = buttons->addButton(inApp ? tr("下载并更新，完成后重启") : tr("去下载"), QDialogButtonBox::AcceptRole);
    download->setProperty("role", "primary");
    buttons->addButton(tr("以后再说"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(title);
    layout->addWidget(notes, 1);
    layout->addWidget(buttons);
    dialog.resize(560, 480);
    if (dialog.exec() != QDialog::Accepted) return;
    if (!inApp) { QDesktopServices::openUrl(release.page); return; }
    QString error;
    if (AppUpdater::installationTarget(&error).isEmpty()) {
        QMessageBox::information(this, tr("更新"), error);
        return;
    }
    AppUpdater updater;
    QProgressDialog progress(tr("正在下载更新…完成后将断开连接并重启，配置会自动保存。"), tr("取消"), 0, 100, this);
    progress.setWindowTitle(tr("更新 Velix"));
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    bool ready = false;
    connect(&updater, &AppUpdater::progress, &progress, [&progress](qint64 received, qint64 total) {
        if (total > 0) progress.setValue(int(qMin<qint64>(99, received * 100 / total)));
    });
    connect(&updater, &AppUpdater::ready, &progress, [&] { ready = true; progress.accept(); });
    connect(&updater, &AppUpdater::failed, &progress, [&](const QString &message) { error = message; progress.reject(); });
    connect(&progress, &QProgressDialog::canceled, &updater, &AppUpdater::cancel);
    QTimer::singleShot(0, &updater, [&] { updater.download(package); });
    progress.exec();
    if (!ready) {
        updater.cancel();
        if (!error.isEmpty()) QMessageBox::warning(this, tr("更新失败"), error);
        return;
    }
    if (!updater.install(&error)) {
        QMessageBox::warning(this, tr("更新失败"), error);
        return;
    }
    QCoreApplication::quit();
}

void MainWindow::exportConfig()
{
    ConfigDialog dialog(ConfigDialog::Mode::Export, ConfigBundle::allParts(), this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    QString path = QFileDialog::getSaveFileName(this, tr("导出配置"),
                                                QDir::homePath() + QStringLiteral("/Velix 配置.velix"),
                                                tr("Velix 配置 (*.velix)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QLatin1String(".velix"), Qt::CaseInsensitive))
        path += QStringLiteral(".velix");

    const QJsonObject data = ConfigBundle::makeFile(collectConfig(dialog.selected()));
    QString error;
    if (!SafeConfigFile::write(path, data, &error, false)) {
        QMessageBox::warning(this, tr("导出配置"), error);
        return;
    }
    m_console->appendInfo(tr("配置已导出到 %1").arg(path));
}

// 导出 CSV：先选范围和通道，再选存到哪。
// QSaveFile：先写进一个临时文件，全部写成功才换成正式文件名，写到一半出错不会留下半截文件
void MainWindow::exportCsv()
{
    CsvExportDialog dialog(m_store, m_workspace->timeWindow(), this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString path = QFileDialog::getSaveFileName(this, tr("导出数据"),
                                                QDir::homePath() + QStringLiteral("/Velix 数据 %1.csv").arg(stamp),
                                                tr("CSV 表格 (*.csv)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QLatin1String(".csv"), Qt::CaseInsensitive))
        path += QStringLiteral(".csv");

    // 对话框打开期间数据还在进来，最老的帧可能被挤出缓冲区：再截一次，保证每一行都有数据
    const CsvExport::Range range = CsvExport::clampToBuffer(*m_store, dialog.range());
    const QList<int> channels = dialog.channels();
    QSaveFile file(path);
    QString error;
    if (!file.open(QIODevice::WriteOnly))
        error = file.errorString();
    else if (!CsvExport::write(*m_store, channels, range, &file, &error, m_workspace->timeWindow()->frameIntervalUs())
             || !file.commit())
        error = error.isEmpty() ? file.errorString() : error;
    if (!error.isEmpty()) {
        QMessageBox::warning(this, tr("导出数据"), tr("没能写入 %1：%2").arg(path, error));
        return;
    }
    m_console->appendInfo(tr("已导出 %1 帧 × %2 个通道到 %3").arg(range.count()).arg(channels.size()).arg(path));
}

ChannelSender *MainWindow::channelSenderFor(const QString &id) const
{
    return m_channelSenders.value(id.isEmpty() ? QStringLiteral("default") : id, nullptr);
}

void MainWindow::saveChannelSendProfiles()
{
    QSettings().setValue(QStringLiteral("channelSend/profiles"), m_channelSendProfiles);
}

void MainWindow::loadChannelSendProfiles(const QJsonArray &profiles)
{
    if (profiles.isEmpty()) return;
    for (auto it = m_channelSenders.begin(); it != m_channelSenders.end(); ++it) {
        if (it.key() == QLatin1String("default")) continue;
        it.value()->stop();
        it.value()->deleteLater();
    }
    m_channelSenders.clear();
    m_channelSenders.insert(QStringLiteral("default"), m_channelSender);
    m_channelSender->stop();
    m_flowSenders.clear();
    m_channelSendProfiles = profiles;
    for (const QJsonValue &value : profiles) {
        const QJsonObject item = value.toObject();
        const QString id = item.value("id").toString();
        if (id.isEmpty()) continue;
        ChannelSender *sender = id == QLatin1String("default") ? m_channelSender : new ChannelSender(m_store, this);
        if (id != QLatin1String("default")) sender->setCommandStore(m_commands);
        ChannelSender::Config config;
        config.channelName = item.value("channel").toString();
        config.format = item.value("format").toString(config.format);
        config.intervalMs = item.value("intervalMs").toInt(20);
        config.commandId = item.value("commandId").toString();
        config.mode = item.value("mode").toString() == QLatin1String("follow")
                          ? ChannelSender::Config::Mode::FollowData : ChannelSender::Config::Mode::Interval;
        sender->setConfig(config);
        if (id != QLatin1String("default")) {
            sender->setEchoLabel(item.value("name").toString());
            m_channelSenders.insert(id, sender);
            wireChannelSender(sender);
        }
    }
    saveChannelSendProfiles();
}

void MainWindow::wireChannelSender(ChannelSender *sender)
{
    connect(m_functions, &FunctionManager::framesReady, sender, &ChannelSender::onFramesReady);
    connect(sender, &ChannelSender::failed, this, [this](const QString &error) {
        m_console->appendInfo(tr("通道发送已停止：%1").arg(error));
        statusBar()->showMessage(error, 5000);
    });
    connect(sender, &ChannelSender::runningChanged, this, [this, sender](bool running) {
        m_console->appendInfo(running ? tr("通道发送已启动") : tr("通道发送已停止"));
        if (!running) m_flowSenders.remove(sender);
        bool anyRunning = false;
        for (ChannelSender *item : m_channelSenders)
            anyRunning |= item->isRunning();
        m_channelSendLabel->setVisible(anyRunning);
    });
}

void MainWindow::configureChannelSend(int channelIndex)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("通道发送"));
    auto *form = new QFormLayout(&dialog);
    auto *profiles = new QComboBox(&dialog);
    for (const QJsonValue &value : m_channelSendProfiles) {
        const QJsonObject item = value.toObject();
        profiles->addItem(item.value("name").toString(), item.value("id").toString());
    }
    auto *newProfile = new QPushButton(tr("新建"), &dialog);
    auto *renameProfile = new QPushButton(tr("改名"), &dialog);
    auto *deleteProfile = new QPushButton(tr("删除"), &dialog);
    auto *profileRow = new QHBoxLayout;
    profileRow->addWidget(profiles, 1);
    profileRow->addWidget(newProfile);
    profileRow->addWidget(renameProfile);
    profileRow->addWidget(deleteProfile);
    form->addRow(tr("发送配置"), profileRow);
    auto currentSender = [this, profiles] { return channelSenderFor(profiles->currentData().toString()); };
    auto *channel = new QComboBox(&dialog);
    for (int i = 0; i < m_store->count(); ++i) {
        if (!ChannelSender::isEchoChannelName(m_store->channel(i).name))  // 「… · 已发送」不能再拿来发送
            channel->addItem(m_store->channel(i).name, i);
    }
    if (channelIndex >= 0 && channelIndex < m_store->count())
        channel->setCurrentIndex(channel->findData(channelIndex));
    else
        channel->setCurrentText(m_channelSender->config().channelName);
    auto *interval = new QSpinBox(&dialog);
    interval->setRange(10, 60000);
    interval->setSuffix(tr(" ms"));
    interval->setValue(qBound(10, m_channelSender->config().intervalMs, 60000));
    auto *sendMode = new QComboBox(&dialog);
    sendMode->addItem(tr("跟随通道数据"));
    sendMode->addItem(tr("手动间隔"));
    sendMode->setToolTip(tr("跟随通道数据：每个有效点发送一次\n手动间隔：每隔一段时间取最新的一个点发送"));
    sendMode->setCurrentIndex(m_channelSender->config().mode == ChannelSender::Config::Mode::FollowData ? 0 : 1);
    interval->setToolTip(tr("最短发送间隔"));
    connect(sendMode, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
            [interval, sendMode](int) { interval->setVisible(sendMode->currentIndex() == 1); });
    auto *format = new QLineEdit(m_channelSender->config().format, &dialog);
    format->setPlaceholderText(QStringLiteral("SET,{value}\\n"));
    format->setToolTip(tr("{value} 是通道值，{name} 是通道名；支持 \\n、\\r、\\t。按下位机协议填写。"));
    auto *templateSource = new QComboBox(&dialog);
    templateSource->addItem(tr("自定义模板"));
    templateSource->addItem(tr("预设指令"));
    templateSource->setToolTip(tr("自定义模板：直接写发送的内容\n预设指令：用侧边栏「指令」里的一条文本指令"));
    auto *preset = new QComboBox(&dialog);
    for (int i = 0; i < m_commands->count(); ++i) {
        const Command &command = m_commands->at(i);
        if (command.format == Command::Format::Text)
            preset->addItem(command.name, command.id);
    }
    const QString savedCommandId = m_channelSender->config().commandId;
    if (!savedCommandId.isEmpty()) {
        int index = preset->findData(savedCommandId);
        if (index < 0) {
            preset->addItem(tr("原预设指令已删除或不再是文本指令"), savedCommandId);
            index = preset->count() - 1;
        }
        preset->setCurrentIndex(index);
        templateSource->setCurrentIndex(1);
    }
    auto *presetNote = new QLabel(tr("预设指令的内容需包含 {value}；发送时沿用指令的行尾设置。修改预设后下次发送即生效。"), &dialog);
    presetNote->setWordWrap(true);
    auto updateTemplateSource = [form, templateSource, preset, format, presetNote] {
        const bool usePreset = templateSource->currentIndex() == 1;
        format->setVisible(!usePreset);
        preset->setVisible(usePreset);
        form->setRowVisible(presetNote, usePreset && HelpText::shown());
    };
    connect(templateSource, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
            [updateTemplateSource](int) { updateTemplateSource(); });
    auto *note = new QLabel(tr("跟随模式逐点发送；手动间隔只取检查时最新的有效点。无有效值时跳过，连接断开后自动停止。\n"
                               "发出去的值记在「通道名 · 已发送」通道里(开始发送时自动出现)，加到波形里能跟原通道对比。"), &dialog);
    note->setWordWrap(true);
    HelpText::attach(note);
    form->addRow(tr("通道"), channel);
    // 方式和间隔、内容来源和内容各放一行：左边选哪种，右边填那一种要的
    auto *modeRow = new QHBoxLayout;
    modeRow->addWidget(sendMode);
    modeRow->addWidget(interval, 1);
    form->addRow(tr("发送方式"), modeRow);
    auto *contentRow = new QHBoxLayout;
    contentRow->addWidget(templateSource);
    contentRow->addWidget(format, 1);
    contentRow->addWidget(preset, 1);
    form->addRow(tr("发送内容"), contentRow);
    form->addRow(presetNote);
    form->addRow(note);
    updateTemplateSource();
    interval->setVisible(sendMode->currentIndex() == 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    buttons->button(QDialogButtonBox::Close)->setText(tr("关闭"));
    auto *save = buttons->addButton(tr("保存配置"), QDialogButtonBox::ActionRole);
    auto *start = buttons->addButton(tr("开始发送"), QDialogButtonBox::ActionRole);
    auto *once = buttons->addButton(tr("发送一次"), QDialogButtonBox::ActionRole);
    auto *stop = buttons->addButton(tr("停止发送"), QDialogButtonBox::ActionRole);
    stop->setEnabled(m_channelSender->isRunning());
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    auto loadProfile = [=] {
        ChannelSender *sender = currentSender();
        if (!sender) return;
        const ChannelSender::Config config = sender->config();
        // 上一个配置留下的「原通道已不存在」去掉，不然来回切换会越积越多
        for (int i = channel->count() - 1; i >= 0; --i)
            if (channel->itemData(i, Qt::UserRole + 1).isValid())
                channel->removeItem(i);
        int index = channel->findText(config.channelName);
        if (index < 0 && !config.channelName.isEmpty()) {
            channel->addItem(tr("原通道已不存在：%1").arg(config.channelName), -1);
            index = channel->count() - 1;
            channel->setItemData(index, config.channelName, Qt::UserRole + 1);
        }
        if (index >= 0) channel->setCurrentIndex(index);
        interval->setValue(qBound(10, config.intervalMs, 60000));
        sendMode->setCurrentIndex(config.mode == ChannelSender::Config::Mode::FollowData ? 0 : 1);
        format->setText(config.format);
        templateSource->setCurrentIndex(config.commandId.isEmpty() ? 0 : 1);
        int presetIndex = preset->findData(config.commandId);
        if (presetIndex < 0 && !config.commandId.isEmpty()) {
            preset->addItem(tr("原预设指令已删除"), config.commandId);
            presetIndex = preset->count() - 1;
        }
        preset->setCurrentIndex(presetIndex);
        updateTemplateSource();
        stop->setEnabled(sender->isRunning());
        deleteProfile->setEnabled(profiles->currentData().toString() != QLatin1String("default"));
    };
    connect(profiles, &QComboBox::currentIndexChanged, &dialog, [loadProfile](int) { loadProfile(); });
    QString selectedId = QStringLiteral("default");
    bool matchedChannel = false;
    if (channelIndex >= 0 && channelIndex < m_store->count()) {
        const QString name = m_store->channel(channelIndex).name;
        for (const QJsonValue &value : m_channelSendProfiles) {
            const QJsonObject item = value.toObject();
            if (item.value("channel").toString() == name) {
                selectedId = item.value("id").toString();
                matchedChannel = true;
                break;
            }
        }
    }
    profiles->setCurrentIndex(qMax(0, profiles->findData(selectedId)));
    loadProfile();
    if (!matchedChannel && channelIndex >= 0 && channelIndex < m_store->count())
        channel->setCurrentIndex(channel->findData(channelIndex));
    auto saveConfig = [this, &dialog, profiles, currentSender, channel, interval, sendMode, format,
                       templateSource, preset]() -> bool {
        ChannelSender::Config config;
        config.channelName = channel->currentData(Qt::UserRole + 1).toString();
        if (config.channelName.isEmpty()) config.channelName = channel->currentText();
        config.intervalMs = interval->value();
        config.mode = sendMode->currentIndex() == 0 ? ChannelSender::Config::Mode::FollowData
                                                     : ChannelSender::Config::Mode::Interval;
        config.format = format->text();
        if (templateSource->currentIndex() == 1) {
            config.commandId = preset->currentData().toString();
            if (config.commandId.isEmpty() || m_commands->indexOf(config.commandId) < 0) {
                QMessageBox::warning(&dialog, tr("通道发送"), tr("请选择可用的文本预设指令"));
                return false;
            }
        }
        ChannelSender *sender = currentSender();
        if (!sender) return false;
        const auto old = sender->config();
        if (old.channelName != config.channelName || old.intervalMs != config.intervalMs
            || old.format != config.format || old.commandId != config.commandId || old.mode != config.mode)
            sender->stop();
        sender->setConfig(config);
        const QString id = profiles->currentData().toString();
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            QJsonObject item = m_channelSendProfiles.at(i).toObject();
            if (item.value("id").toString() != id) continue;
            item.insert("channel", config.channelName);
            item.insert("format", config.format);
            item.insert("intervalMs", config.intervalMs);
            item.insert("commandId", config.commandId);
            item.insert("mode", config.mode == ChannelSender::Config::Mode::FollowData ? "follow" : "interval");
            m_channelSendProfiles.replace(i, item);
            break;
        }
        saveChannelSendProfiles();
        if (id != QLatin1String("default")) return true;
        QSettings settings;
        settings.setValue(QStringLiteral("channelSend/name"), config.channelName);
        settings.setValue(QStringLiteral("channelSend/intervalMs"), config.intervalMs);
        settings.setValue(QStringLiteral("channelSend/format"), config.format);
        settings.setValue(QStringLiteral("channelSend/commandId"), config.commandId);
        settings.setValue(QStringLiteral("channelSend/mode"), config.mode == ChannelSender::Config::Mode::FollowData
                                                         ? QStringLiteral("follow") : QStringLiteral("interval"));
        return true;
    };
    connect(newProfile, &QPushButton::clicked, &dialog, [this, &dialog, profiles, currentSender, channel] {
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr("新建发送配置"), tr("名称"),
                                                   QLineEdit::Normal, channel->currentText(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        if (profiles->findText(name) >= 0) {
            QMessageBox::warning(&dialog, tr("通道发送"), tr("已经有同名发送配置"));
            return;
        }
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto *sender = new ChannelSender(m_store, this);
        sender->setCommandStore(m_commands);
        ChannelSender::Config config = currentSender() ? currentSender()->config() : ChannelSender::Config{};
        config.channelName = channel->currentData(Qt::UserRole + 1).toString();
        if (config.channelName.isEmpty()) config.channelName = channel->currentText();
        sender->setConfig(config);
        sender->setEchoLabel(name);
        m_channelSenders.insert(id, sender);
        wireChannelSender(sender);
        m_channelSendProfiles.append(QJsonObject{{"id", id}, {"name", name}, {"channel", config.channelName},
            {"format", config.format}, {"intervalMs", config.intervalMs}, {"commandId", config.commandId},
            {"mode", config.mode == ChannelSender::Config::Mode::FollowData ? "follow" : "interval"}});
        saveChannelSendProfiles();
        profiles->addItem(name, id);
        profiles->setCurrentIndex(profiles->count() - 1);
    });
    connect(renameProfile, &QPushButton::clicked, &dialog, [this, &dialog, profiles, currentSender] {
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr("发送配置改名"), tr("名称"),
                                                   QLineEdit::Normal, profiles->currentText(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        const int duplicate = profiles->findText(name);
        if (duplicate >= 0 && duplicate != profiles->currentIndex()) {
            QMessageBox::warning(&dialog, tr("通道发送"), tr("已经有同名发送配置"));
            return;
        }
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            QJsonObject item = m_channelSendProfiles.at(i).toObject();
            if (item.value("id").toString() != profiles->currentData().toString()) continue;
            item.insert("name", name);
            m_channelSendProfiles.replace(i, item);
            break;
        }
        profiles->setItemText(profiles->currentIndex(), name);
        if (profiles->currentData().toString() != QLatin1String("default"))
            currentSender()->setEchoLabel(name);
        saveChannelSendProfiles();
    });
    connect(deleteProfile, &QPushButton::clicked, &dialog, [this, profiles, currentSender] {
        const QString id = profiles->currentData().toString();
        if (id == QLatin1String("default")) return;
        ChannelSender *sender = currentSender();
        if (sender) {
            sender->stop();
            sender->removeEchoChannel();  // 它的「… · 配置名 · 已发送」也没用了
            m_flowSenders.remove(sender);
            sender->deleteLater();
        }
        m_channelSenders.remove(id);
        for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
            if (m_channelSendProfiles.at(i).toObject().value("id").toString() == id) {
                m_channelSendProfiles.removeAt(i); break;
            }
        }
        profiles->removeItem(profiles->currentIndex());
        saveChannelSendProfiles();
    });
    auto physicalSource = [this]() -> DataSource * {
        DataSource *source = activeSource();
        return qobject_cast<CsvSource *>(source) || qobject_cast<ReplaySource *>(source) ? nullptr : source;
    };
    connect(save, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig] {
        if (saveConfig()) dialog.accept();
    });
    connect(start, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig, physicalSource, currentSender] {
        if (!confirmManualSend(tr("启动通道发送"))) return;
        if (!saveConfig()) return;
        QString error;
        ChannelSender *sender = currentSender();
        if (!sender->start(physicalSource(), &error))
            QMessageBox::warning(&dialog, tr("通道发送"), error);
        else { m_flowSenders.remove(sender); dialog.accept(); }
    });
    connect(once, &QPushButton::clicked, &dialog, [this, &dialog, saveConfig, physicalSource, currentSender] {
        if (!confirmManualSend(tr("发送一次通道值"))) return;
        if (!saveConfig()) return;
        QString error;
        if (!currentSender()->sendOnce(physicalSource(), &error))
            QMessageBox::warning(&dialog, tr("通道发送"), error.isEmpty() ? tr("当前没有新的有效值") : error);
        else dialog.accept();
    });
    connect(stop, &QPushButton::clicked, &dialog, [this, &dialog, currentSender] {
        ChannelSender *sender = currentSender();
        sender->stop();
        m_flowSenders.remove(sender);
        dialog.accept();
    });
    dialog.exec();
}

QJsonObject MainWindow::layoutForSaving() const
{
    QJsonObject layout = m_workspace->saveLayout();
    layout.insert("channelSendProfiles", m_channelSendProfiles);
    if (!m_csvNamesSaved)
        return layout;
    // 正在看 CSV：通道名 / 单位写用户原来改的那份(CSV 的通道名是文件里的，不存)；
    // function 的位置是按 CSV 的通道算的，不存，下次连设备时排在设备通道后面
    auto toJson = [](const QHash<int, QString> &map) {
        QJsonObject object;
        for (auto it = map.cbegin(); it != map.cend(); ++it)
            object.insert(QString::number(it.key()), it.value());
        return object;
    };
    layout.remove("channelNames");
    layout.remove("channelUnits");
    if (!m_savedAliases.isEmpty())
        layout.insert("channelNames", toJson(m_savedAliases));
    if (!m_savedUnits.isEmpty())
        layout.insert("channelUnits", toJson(m_savedUnits));
    if (layout.contains("functions"))
        layout.insert("functions", FunctionDefinition::withoutChannelSlots(layout.value("functions").toArray()));
    return layout;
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

void MainWindow::importConfig()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("导入配置"), QDir::homePath(),
                                                      tr("Velix 配置 (*.velix);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    importConfigFile(path);
}

void MainWindow::importConfigFile(const QString &path)
{
    QFile file(path);
    QJsonParseError parseError;
    const QJsonDocument document =
        file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll(), &parseError) : QJsonDocument();
    QString error = file.isOpen() ? parseError.errorString() : file.errorString();
    file.close();
    const QJsonObject parts = document.isObject() ? ConfigBundle::parts(document.object(), &error) : QJsonObject();
    if (parts.isEmpty()) {
        QMessageBox::warning(this, tr("导入配置"), tr("读不出 %1：%2").arg(path, error));
        return;
    }

    // 文件里有哪几部分，只有这些能勾
    QList<ConfigBundle::Part> available;
    for (ConfigBundle::Part part : ConfigBundle::allParts()) {
        if (parts.contains(ConfigBundle::key(part)))
            available.append(part);
    }
    ConfigDialog dialog(ConfigDialog::Mode::Import, available, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString backupPath = layoutFilePath() + QStringLiteral(".before-import.velix");
    QDir().mkpath(QFileInfo(backupPath).absolutePath());
    if (!SafeConfigFile::write(backupPath, ConfigBundle::makeFile(collectConfig(ConfigBundle::allParts())),
                               &error, false)) {
        QMessageBox::warning(this, tr("导入配置"), tr("未能备份当前配置，导入已取消。\n%1").arg(error));
        return;
    }
    m_console->appendInfo(tr("导入前配置已备份到 %1，可通过「设置 → 恢复导入前配置」恢复").arg(backupPath));
    applyConfig(parts, dialog.selected());
    saveState();  // 马上存下来，万一程序异常退出也不丢
    m_console->appendInfo(tr("已从 %1 导入配置").arg(path));
}

void MainWindow::applyConfig(const QJsonObject &parts, const QList<ConfigBundle::Part> &selected)
{
    using ConfigBundle::Part;
    auto value = [&parts](Part part) { return parts.value(ConfigBundle::key(part)); };

    if (selected.contains(Part::Appearance)) {
        const QJsonObject appearance = value(Part::Appearance).toObject();
        Theme::Settings settings = Theme::Settings::fromJson(appearance);
        settings.backgroundImage.clear();  // 文件里的路径是别人电脑上的，不能用
        const QByteArray image = QByteArray::fromBase64(appearance.value("imageData").toString().toLatin1());
        if (!image.isEmpty()) {
            // 先写到临时文件，再走跟「选择图片」一样的流程复制到程序数据目录
            QTemporaryDir temp;
            const QString imagePath = temp.filePath(QStringLiteral("background.") + appearance.value("imageSuffix").toString());
            QFile out(imagePath);
            if (temp.isValid() && out.open(QIODevice::WriteOnly) && out.write(image) == image.size()) {
                out.close();
                settings.backgroundImage = Theme::importBackgroundImage(imagePath);
            }
        }
        Theme::setSettings(settings);
    }

    // 自定义协议要在 Connection 前面：Connection 里可能选着一个自定义协议，定义得先就位
    if (selected.contains(Part::Protocols)) {
        QString protocolsError;
        if (!m_customProtocols->fromJson(value(Part::Protocols).toArray(), &protocolsError)) {
            m_console->appendInfo(tr("自定义协议导入失败：%1").arg(protocolsError));
        } else {
            m_customProtocols->save();
            refreshProtocolBox();
        }
    }

    if (selected.contains(Part::Connection)) {
        const QJsonObject connection = value(Part::Connection).toObject();
        // 老版本导出的文件只有串口参数(baud、serialOptions)，照样认
        QJsonObject panels = connection.value("panels").toObject();
        if (panels.isEmpty() && connection.contains("baud"))
            panels.insert("serial", QJsonObject{{"baud", connection.value("baud")},
                                                {"options", connection.value("serialOptions")}});
        loadPanelSettings(panels, connection.value("kind").toString());
        // 新文件里 protocol 是字符串（"auto" / "justfloat" / "text" / "custom:名字"）；
        // 老文件里是整数，按旧的 StreamDecoder::Mode 换算
        const QJsonValue protocolValue = connection.value("protocol");
        const QString protocolKey = protocolValue.isString() ? protocolValue.toString()
                                                             : protocolKeyFromLegacyMode(protocolValue.toInt());
        const int protocol = m_protocolBox->findData(protocolKey);
        m_protocolBox->setCurrentIndex(protocol >= 0 ? protocol : 0);
        m_console->loadSettings(connection.value("console").toObject());
    }

    // 指令要在流程前面：流程里的 send 可以引用指令的名字
    if (selected.contains(Part::Commands))
        m_commands->loadJson(value(Part::Commands).toArray());
    if (selected.contains(Part::Workspace)) {
        const QJsonObject workspace = value(Part::Workspace).toObject();
        loadChannelSendProfiles(workspace.value("channelSendProfiles").toArray());
        m_workspace->restoreLayout(workspace);
    }

    const bool flows = selected.contains(Part::Flows);
    const bool files = selected.contains(Part::Files);
    if (flows || files) {
        QJsonObject layout;
        m_profiles->save(&layout);
        const QJsonObject merged = ConfigBundle::mergeProfiles(layout.value("profiles").toObject(),
                                                               flows ? value(Part::Flows).toObject() : QJsonObject(),
                                                               files ? value(Part::Files).toObject() : QJsonObject());
        const QStringList errors = m_profiles->restore(QJsonObject{{"profiles", merged}});
        for (const QString &error : errors)
            m_console->appendInfo(tr("流程配置读不进来：%1").arg(error));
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
        auto *hint = new QLabel(tr("也可以直接点左上角的 VELIX 连接 / 断开"), m_connectionPopover);
        hint->setProperty("role", "note");
        bottom->addWidget(hint);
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
    bar->addWidget(new QLabel(tr("协议"), bar));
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
        actions.bufferFrames = [this] { return m_store->capacity(); };
        actions.setBufferFrames = [this](qsizetype frames) {
            m_store->setCapacity(frames);
            QSettings().setValue(QStringLiteral("data/bufferFrames"), qlonglong(m_store->capacity()));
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
    if (watched == m_mainSplitter && (event->type() == QEvent::Resize || event->type() == QEvent::Move))
        positionFocusLog();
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
    m_decoder->setFrameLog(m_frameLog);
    m_commandPanel = new CommandPanel(m_commands, this);
    m_flowPanel = new FlowPanel(m_automation, m_profiles, m_commands, m_files, this);
    m_filePanel = new FilePanel(m_files, this);
    m_console->setFileStore(m_files);
    m_console->setCommandStore(m_commands);
    m_sidebar = new SideBar(new ChannelPanel(m_store, m_functions, this), m_commandPanel, m_flowPanel,
                            m_filePanel, this);

    // 只收起一边时用的展开按钮：工作台收起时 » 在侧边栏左上角，侧边栏收起时 « 在工作台右上角
    auto *expandWorkspace = new QToolButton(this);
    expandWorkspace->setObjectName(QStringLiteral("sidebarToggle"));
    expandWorkspace->setText(QStringLiteral("»"));
    expandWorkspace->setToolTip(tr("展开工作台(波形、按钮、数值……)"));
    connect(expandWorkspace, &QToolButton::clicked, this, [this] { m_workspace->setCollapsed(false); });
    m_expandWorkspace = expandWorkspace;
    m_expandWorkspace->hide();
    m_sidebar->setLeftCornerWidget(m_expandWorkspace);

    m_expandSidebar = new QWidget(this);
    auto *expandSidebar = new QToolButton(m_expandSidebar);
    expandSidebar->setObjectName(QStringLiteral("sidebarToggle"));
    expandSidebar->setText(QStringLiteral("«"));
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
    m_focusLogView = new FocusLogView(m_backgroundLog, this);
    m_focusLogView->hide();
    m_mainSplitter->installEventFilter(this);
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
    syncBackgroundLog();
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
    statusBar()->addWidget(m_stateLabel);
    m_channelSendLabel = new QLabel(tr("● 通道发送中"), this);
    m_channelSendLabel->setToolTip(tr("右键通道可以停止或修改通道发送"));
    statusBar()->addWidget(m_channelSendLabel);
    m_channelSendLabel->hide();
    statusBar()->addPermanentWidget(m_statsLabel);  // 靠右，不会被临时消息盖住

    // 命令行看不见的时候，设备的最新一条回复显示在这里，点一下切到命令行
    m_replyButton = new QToolButton(this);
    m_replyButton->setObjectName(QStringLiteral("latestReply"));
    m_replyButton->setToolTip(tr("点一下打开命令行"));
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
}

void MainWindow::toggleRecording()
{
    if (m_recorder->isRecording()) {
        m_recorder->stop();
        m_console->appendInfo(tr("录制结束，存在 %1(%L2 字节)").arg(m_recorder->path()).arg(m_recorder->bytesRecorded()));
        if (m_csvStream.isActive()) {
            m_csvTimer->stop();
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
    const QString name = QStringLiteral("/Velix 录制 %1.vxrec").arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"));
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
    if (!m_csvStream.flush(*m_store, m_workspace->timeWindow()->frameIntervalUs(), &error)) {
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
void MainWindow::connectDataFlow()
{
    wireLogs();
    connect(m_decoder, &StreamDecoder::imageReceived, m_workspace, [this](const ImageFrame &frame) {
        const QImage image = frame.toImage();
        if (!image.isNull()) emit m_workspace->imageReceived(frame.id, image);
    });
    // 直接连接：右键菜单弹出前工作台就要把目标波形填进子菜单
    connect(findChild<ChannelPanel *>(), &ChannelPanel::waveformMenuRequested,
            m_workspace, &Workspace::fillWaveformMenu, Qt::DirectConnection);
    connect(findChild<ChannelPanel *>(), &ChannelPanel::channelSendRequested,
            this, &MainWindow::configureChannelSend);
    for (ChannelSender *sender : m_channelSenders) wireChannelSender(sender);
    connect(m_runner, &Automation::FlowRunner::channelSendRequested, this,
            [this](const QString &action, const QString &profile, bool *ok, QString *error) {
        ChannelSender *sender = channelSenderFor(profile);
        if (!sender) {
            *error = tr("找不到通道发送配置「%1」").arg(profile);
            *ok = false;
            return;
        }
        if (action == QLatin1String("stop")) {
            sender->stop();
            m_flowSenders.remove(sender);
            *ok = true;
            return;
        }
        DataSource *source = activeSource();
        if (qobject_cast<CsvSource *>(source) || qobject_cast<ReplaySource *>(source)) source = nullptr;
        if (action == QLatin1String("once")) {
            *ok = sender->sendOnce(source, error);
            if (!*ok && error->isEmpty()) *error = tr("通道还没有有效值");
        } else {
            *ok = sender->start(source, error);
            if (*ok) m_flowSenders.insert(sender);
        }
    }, Qt::DirectConnection);
    // 流程启动的通道发送：流程正常跑完后继续发(可以用一个只有 start 的流程开、另一个只有 stop 的流程关，
    // 配合规则做到「温度 > 80 时发、< 70 时停」)；流程失败、超时、被手动停止时多半出了问题，顺便停掉
    connect(m_runner, &Automation::FlowRunner::finished, this,
            [this](Automation::FlowRunner::Result result, const QString &) {
        if (m_flowSenders.isEmpty())
            return;
        if (result == Automation::FlowRunner::Result::Success) {
            m_console->appendAutomation(tr("流程已结束，通道发送继续(用「停止通道发送」步骤、通道列表右键或断开连接来停)"));
            m_flowSenders.clear();  // 已完成的流程不再拥有发送；后续其他流程失败不应停掉它
            return;
        }
        const auto senders = m_flowSenders;
        for (ChannelSender *sender : senders) sender->stop();
    });
    // function 出错(脚本抛异常、执行超过 100 ms)：暂停，命令行里说一声，改好代码保存就恢复
    connect(m_functions, &FunctionManager::functionStateChanged, this, [this](int index, const QString &error) {
        if (!error.isEmpty())
            m_console->appendInfo(tr("function「%1」已暂停：%2").arg(m_functions->definition(index).name, error));
    });
    connect(m_functions, &FunctionManager::definitionsChanged, this, [this] {
        if (!m_csvDataLoaded || m_csvRebuilding || m_csvReprocessQueued) return;
        m_csvReprocessQueued = true;
        QTimer::singleShot(0, this, [this] {
            m_csvReprocessQueued = false;
            auto *csv = qobject_cast<CsvSource *>(activeSource());
            if (!csv || !m_csvDataLoaded) return;
            m_csvRebuilding = true;
            m_functions->setDefinitions(m_functions->functions()); // 从第一帧重算滤波器的状态
            m_functions->setInputTimestamp(0.0);
            processCsvFunctions(csv->data(), false);
            m_csvRebuilding = false;
        });
    });
    // 工具栏
    connect(m_brand, &QToolButton::clicked, this, &MainWindow::toggleConnection);
    connect(m_protocolBox, &QComboBox::currentIndexChanged, this, &MainWindow::applyProtocol);

    // 每种连接方式的数据源接法完全一样：用基类指针 DataSource* 统一处理，这就是多态的用处
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        DataSource *source = panel->source();
        if (auto *replayPanel = qobject_cast<ReplayPanel *>(panel)) {
            auto *replay = qobject_cast<ReplaySource *>(source);
            connect(replayPanel, &ReplayPanel::seekRequested, this, [this, replay](quint32 timeMs) {
                if ((activeSource() && activeSource() != replay) || m_recorder->isRecording()) {
                    m_console->appendInfo(tr("请先断开当前设备并停止录制，再定位回放事件"));
                    return;
                }
                replay->seekToMs(timeMs);
            });
            connect(replay, &ReplaySource::seekFinished, this, [this](quint32 timeMs) {
                auto *window = m_workspace->timeWindow();
                window->setPaused(false); window->setPaused(true);
                if (auto *replay = qobject_cast<ReplaySource *>(activeSource()))
                    window->setPlaybackScrollEnabled(replay->hasPlaybackTiming());
                statusBar()->showMessage(tr("已定位录制事件：%1 s").arg(timeMs / 1000.0, 0, 'f', 3), 5000);
            });
        }
        connect(panel, &ConnectionPanel::message, m_console, &ConsolePanel::appendInfo);
        connect(panel, &ConnectionPanel::summaryChanged, this, &MainWindow::updateConnectionState);
        // 数据源 -> 解码器。传文件时改交给传输协议：接收方回的 ACK、NAK、'C' 是单个字节，不是一行文字
        connect(source, &DataSource::bytesReceived, m_decoder, [this, source](const QByteArray &data) {
            if (!data.isEmpty())
                m_lastReceive.start();
            const auto *replay = qobject_cast<ReplaySource *>(source);
            m_functions->setInputTimestamp(replay ? replay->timestampSeconds() : -1.0);
            if (!replay || !replay->isSeeking()) m_recorder->record(data);  // 在录制的话原样存一份(没在录什么都不做)
            m_console->appendReceivedBytes(data);  // 命令行开着 HEX 时按十六进制显示(没开什么都不做)
            qsizetype used = 0;
            if (m_transfer)
                used = m_transfer->feed(data);  // 传输可能在这一批中间结束，m_transfer 会被清空
            if (used < data.size())
                m_decoder->feed(QByteArrayView(data).sliced(used));  // 剩下的(比如设备打印的结果)照常显示
        });

        // 连接状态
        connect(source, &DataSource::opened, this, [this, source] {
            m_lastReceive.invalidate();
            const bool csvFile = qobject_cast<CsvSource *>(source);
            m_csvDataLoaded = false;
            // 同一种连接方式，但事先定好的通道变了(Modbus 改了寄存器表)：也当成换了数据源
            QString layout;
            QStringList addresses;
            for (ConnectionPanel *panel : std::as_const(m_panels)) {
                if (panel->source() == source) {
                    layout = panel->channelLayout();
                    addresses = panel->channelAddresses();
                }
            }
            const bool layoutChanged = layout != m_lastLayout;
            m_lastLayout = layout;
            if (source != m_lastOpened || csvFile || qobject_cast<ReplaySource *>(source) || layoutChanged) {
                const QJsonArray functionDefinitions = m_functions->functions();
                if (csvFile) m_pendingCsvFunctions = functionDefinitions;
                m_store->reset();  // 换了一种数据源：上一种的通道名称和数据不能留着，免得看错
                m_functions->clear();  // 通道已经随 reset 没了，只清记录
                if (csvFile) {
                    // CSV 用文件自己的通道名：先把用户改的名字 / 单位收起来(连着打开两个 CSV 时只收第一次的)
                    if (!m_csvNamesSaved) {
                        m_savedAliases = m_store->aliases();
                        m_savedUnits = m_store->units();
                        m_csvNamesSaved = true;
                    }
                    m_store->setAliases({});
                    m_store->setUnits({});
                } else {
                    if (m_csvNamesSaved) {  // 从 CSV 换回设备：用户改的名字 / 单位放回来
                        m_store->setAliases(m_savedAliases);
                        m_store->setUnits(m_savedUnits);
                        m_csvNamesSaved = false;
                        // function 的位置是按 CSV 的通道算的：不带过来，排在设备通道后面
                        m_functions->setDefinitions(FunctionDefinition::withoutChannelSlots(functionDefinitions));
                    } else {
                        m_functions->setDefinitions(functionDefinitions);
                    }
                }
            }
            // 回放文件可能带着录制时的 function 定义(老录制是 virtualChannels)：用它替换当前定义并放回原位
            if (auto *replay = qobject_cast<ReplaySource *>(source)) {
                const QJsonObject metadata = replay->metadata();
                m_functions->setInputTimestamp(metadata.value(QStringLiteral("virtualTimeOrigin")).toDouble());
                // 更老的录制两项都没有：保留当前布局里的定义
                if (metadata.contains(QStringLiteral("functions")) || metadata.contains(QStringLiteral("virtualChannels")))
                    m_functions->setDefinitions(metadata.value(QStringLiteral("functions")).toArray(),
                                                metadata.value(QStringLiteral("virtualChannels")).toArray());
            }
            m_lastOpened = source;
            m_store->setAddresses(addresses);  // Modbus 的寄存器地址：侧边栏、参数表单独一列(别的连接方式是空的，那一列藏起来)
            m_decoder->reset();    // 上次连接留下的半截数据和锁定的通道数不能带过来
            if (!csvFile) applyCustomChannels();
            if (auto *replay = qobject_cast<ReplaySource *>(source)) {
                const auto metadata = replay->metadata();
                if (metadata.contains("frameIntervalUs")) m_workspace->timeWindow()->setFrameIntervalUs(metadata.value("frameIntervalUs").toDouble());
                QList<ChannelMeta> channels;
                for (const auto &value : metadata.value("channelMeta").toArray())
                    channels.append({value.toObject().value("name").toString(), value.toObject().value("unit").toString()});
                if (!channels.isEmpty()) m_store->applyMeta(channels);
            } // CSV 使用文件自己的通道名
            const auto *timedReplay = qobject_cast<ReplaySource *>(source);
            m_workspace->timeWindow()->setPlaybackScrollEnabled(timedReplay
                && timedReplay->hasPlaybackTiming() && !timedReplay->isSeeking());
            m_lastStats = m_decoder->stats();
            m_garbledSeconds = 0;
            m_garbledHinted = false;
            m_ruleEngine->reset();  // 重新连上：once 规则又可以触发一次，计数从头数
            m_unevaluableRules.clear();
            m_console->appendInfo(tr("已连接 %1").arg(source->description()));
            m_console->focusTerminal();  // 终端模式：连上就能直接打字
            updateConnectionState();
            // 连接后自动运行：只在真的连上下位机时(CSV 文件、录制回放发不出东西，不运行)
            const QString autoFlow = m_automation->onConnectFlow();
            if (!autoFlow.isEmpty() && !csvFile && !qobject_cast<ReplaySource *>(source)) {
                if (const Automation::Flow *flow = m_automation->findFlow(autoFlow)) {
                    m_console->appendAutomation(tr("连接后自动运行「%1」").arg(flow->name));
                    startFlow(autoFlow, m_automation->onConnectDelayMs());
                }
            }
        });
        connect(source, &DataSource::closed, this, [this, source] {
                for (ChannelSender *sender : m_channelSenders) sender->stop();
            if (qobject_cast<CsvSource *>(source)) {
                m_csvDataLoaded = false;
                m_functions->setInputTimestamp(-1.0);  // 不再按文件时间算：持续生成的 function 恢复自己出数
            }
            if (m_transfer)
                m_transfer->cancel();  // 设备断了，传不下去了
            if (m_runner->isRunning()) {  // 设备都断了，流程再等也等不到回复
                m_console->appendAutomation(tr("设备断开，停止流程"));
                m_runner->stop();
            }
            m_console->appendInfo(tr("已断开"));
            updateConnectionState();
        });
        connect(source, &DataSource::errorOccurred, this, [this](const QString &message) {
            statusBar()->showMessage(message, 5000);
            m_console->appendInfo(message);
        });
        connect(source, &DataSource::notice, m_console, &ConsolePanel::appendInfo);
        // Modbus 写的结果(MODBUS OK 40101 5 / MODBUS FAIL …)交给自动化：流程「等待」、规则都能等到，
        // 跟设备发来的一行文字一样用。命令行里已经有上面那条中文提示，这一行不再显示
        if (auto *modbus = qobject_cast<ModbusSource *>(source)) {
            connect(modbus, &ModbusSource::writeResult, m_runner, &Automation::FlowRunner::feedLine);
            connect(modbus, &ModbusSource::writeResult, m_ruleEngine, &Automation::RuleEngine::feedLine);
        }
        // 开始连接、连接失败、取消：按钮(连接 / 取消)、下拉框、状态栏跟着变
        connect(source, &DataSource::connectingChanged, this, &MainWindow::updateConnectionState);
        if (auto *csv = qobject_cast<CsvSource *>(source)) {
            connect(csv, &CsvSource::dataReady, this, [this](const CsvImport::Result &data) {
                m_store->applyMeta(data.channels);
                m_functions->setInputTimestamp(0.0);  // CSV 查看期间按文件时间算，不用墙上时间补帧
                // 不按设备那边保存的通道位置放：不然会按设备的通道数补出一排空的占位通道
                m_functions->setDefinitions(FunctionDefinition::withoutChannelSlots(m_pendingCsvFunctions));
                m_pendingCsvFunctions = {};
                for (auto *view : m_workspace->findChildren<WaveformView *>())
                    view->removeMissingChannels();
                processCsvFunctions(data, true);
                m_csvDataLoaded = true;
                m_workspace->timeWindow()->setPaused(false);
                m_workspace->timeWindow()->setFrameIntervalUs(data.intervalUs);
            });
        }
    }

    // 解码器 -> 数据中心 / 命令行
    connect(m_decoder, &StreamDecoder::framesDecoded, m_store, &ChannelStore::appendFrames);
    // 必须排在上面 appendFrames 后面：先把实际帧写进 ChannelStore，再覆盖 function 输出在当前帧的值
    connect(m_decoder, &StreamDecoder::framesDecoded, m_functions,
            &FunctionManager::processFrames);
    connect(m_decoder, &StreamDecoder::framesDecoded, this, [this] {
        if (const auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && !replay->isSeeking())
            m_workspace->timeWindow()->notePlaybackFrames(replay->timestampSeconds() * 1000.0, replay->playbackSpeed());
    });
    // 自动化的「通道数值」条件：一批帧(设备数据和 function 输出)都写好以后逐帧检查。
    // CSV 文件是查看用的，不拿它触发规则、推进流程
    connect(m_functions, &FunctionManager::framesReady, this, [this](qint64 firstFrame, int count) {
        if (qobject_cast<CsvSource *>(activeSource())) return;
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_ruleEngine->feedFrames(firstFrame, count);
        m_runner->feedFrames(firstFrame, count);
    });
    connect(m_decoder, &StreamDecoder::textDisplayed, m_console, &ConsolePanel::appendReceivedText);
    // 终端模式：解码器把波形帧以外的字节(带颜色、光标这些控制序列)原样交给终端屏幕去"画"。
    // 不能直接把收到的原始字节给终端：波形帧里碰巧有的控制字节会把屏幕搞乱(打的字都看不见了)
    connect(m_decoder, &StreamDecoder::terminalBytes, m_console, &ConsolePanel::feedTerminal);
    connect(m_console, &ConsolePanel::terminalModeChanged, m_decoder, &StreamDecoder::setTerminalPassthrough);
    m_decoder->setTerminalPassthrough(m_console->terminalMode());
    // 终端模式和终端大小告诉每个数据源(SSH 靠它向服务器要能清屏、有颜色的终端；其它数据源不管)
    auto tellSources = [this] {
        const TerminalScreen *screen = m_console->terminalScreen();
        for (ConnectionPanel *panel : std::as_const(m_panels))
            panel->source()->setTerminal(m_console->terminalMode(), screen->rows(), screen->cols());
    };
    connect(m_console, &ConsolePanel::terminalModeChanged, this, tellSources);
    // 连着 SSH 时切换终端模式：终端类型开 shell 时就定了(终端模式是 xterm-256color，普通命令行是 dumb)，
    // 不重新连接的话 clear、颜色、top、vi 都不对。弹窗问一下，点「重新连接」就断开、等断开完再连上
    connect(m_console, &ConsolePanel::terminalModeChanged, this, [this](bool on) {
        DataSource *source = activeSource();
        if (!source || !source->terminalFixedAtConnect())
            return;
        QMessageBox box(QMessageBox::Question, tr("终端模式"),
                        on ? tr("%1 的终端类型在连接时就定了，要重新连接，清屏、颜色、全屏程序(top、vi)才能用。\n"
                                "重新连接会结束现在的 shell。").arg(source->description())
                           : tr("要重新连接，%1 才会换回普通命令行的输出(不带颜色控制码)。\n"
                                "重新连接会结束现在的 shell。").arg(source->description()),
                        QMessageBox::NoButton, this);
        QPushButton *reconnect = box.addButton(tr("重新连接"), QMessageBox::AcceptRole);
        reconnect->setProperty("role", "primary");
        box.addButton(tr("以后再说"), QMessageBox::RejectRole);
        box.setDefaultButton(reconnect);
        box.exec();
        if (box.clickedButton() != reconnect) {
            m_console->appendInfo(tr("终端模式要重新连接才生效"));
            return;
        }
        // SingleShotConnection：只连一次，断开完成(closed)时调一次就自动断掉这条连接。
        // 断开在 SSH 线程里做，要等它真的断完再连，不能紧接着就连
        connect(source, &DataSource::closed, this, &MainWindow::toggleConnection, Qt::SingleShotConnection);
        source->close();
    });
    connect(m_console->terminalScreen(), &TerminalScreen::sizeChanged, this, tellSources);
    tellSources();
    // 命令行设置里改了「没换行的文字多久先显示」：解析器跟着改
    connect(m_console, &ConsolePanel::idleFlushMsChanged, m_decoder, &StreamDecoder::setIdleFlushMs);
    // 命令行看不见时记未读，显示在状态栏。工作台上有命令行控件正显示着(它所在的页面是当前页)，就算看见了，不记
    connect(m_decoder, &StreamDecoder::textReceived, this, [this](const QString &line) {
        if (m_workspace->isConsoleVisible())
            return;
        ++m_unread;
        showUnreadReply(m_unread, line);
    });
    // 换了页、展开了工作台，命令行看得见了：都算看过了
    auto markRead = [this] {
        if (m_unread > 0 && m_workspace->isConsoleVisible()) {
            m_unread = 0;
            showUnreadReply(0, QString());
        }
    };
    connect(m_workspace, &Workspace::pageChanged, this, markRead);
    connect(m_workspace, &Workspace::collapsedChanged, this, markRead);
    connect(m_decoder, &StreamDecoder::channelInfoReceived, this, [this](const QList<ChannelMeta> &channels) {
        m_store->applyMeta(channels);
        m_console->appendInfo(tr("设备更新了 %1 个通道的名称").arg(channels.size()));
        // 设备说了自己有几路：多出来、一直是空的通道(上次的设备路数多，恢复 function 位置时补出来的)去掉
        const int removed = m_store->trimEmptyActualChannels(int(channels.size()));
        if (removed > 0)
            m_console->appendInfo(tr("去掉了 %1 个没有数据的旧通道(设备现在只有 %2 路)").arg(removed).arg(channels.size()));
    });
    // 设备发了 "#DT 100us"：设到所有波形图共用的横轴上。设备重发同样的值不再提示
    connect(m_decoder, &StreamDecoder::frameIntervalReceived, this, [this](double microseconds) {
        TimeWindow *window = m_workspace->timeWindow();
        if (window->frameIntervalUs() == microseconds)
            return;
        window->setFrameIntervalUs(microseconds);
        m_console->appendInfo(microseconds > 0.0 ? tr("设备设了每帧间隔 Δt = %1，横轴按时间显示")
                                                       .arg(FrameTime::formatInterval(microseconds))
                                                 : tr("设备取消了每帧间隔，横轴按帧号显示"));
    });

    // 自动化：设备发来的每一行先给正在等回复的流程，再给规则。
    // 顺序有讲究：同一个槽按连接的先后调用。要是先给规则，规则刚启动的流程会把触发它的那一行
    // 当成自己在等的回复
    connect(m_decoder, &StreamDecoder::textReceived, this, [this](const QString &line) {
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_runner->feedLine(line);
    });
    connect(m_decoder, &StreamDecoder::dataLineReceived, this, [this](const QString &line) {
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_runner->feedLine(line);
    });  // "Version: 4.1" 这种也能等
    connect(m_decoder, &StreamDecoder::textReceived, this, [this](const QString &line) {
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_ruleEngine->feedLine(line);
    });
    connect(m_decoder, &StreamDecoder::dataLineReceived, this, [this](const QString &line) {
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_ruleEngine->feedLine(line);
    });
    connect(m_ruleEngine, &Automation::RuleEngine::triggered, this,
            [this](const QString &ruleId, const QString &flowId, const QString &line, const QString &value) {
                m_console->appendAutomation(tr("收到「%1」，规则触发").arg(line));
                int delayMs = 0;
                for (const Automation::Rule &rule : m_automation->rules()) {
                    if (rule.id == ruleId)
                        delayMs = rule.delayMs;
                }
                startFlow(flowId, delayMs, line, value);
            });
    connect(m_ruleEngine, &Automation::RuleEngine::suppressed, this, [this](const QString &ruleId, const QString &reason) {
        if (!m_suppressedRules.contains(ruleId)) {
            m_suppressedRules.insert(ruleId);
            m_console->appendAutomation(reason);
        }
    });
    // 规则取到的值比较不了(比如按数值比却不是数字)：多半是提取方式写错了，提示一次
    connect(m_ruleEngine, &Automation::RuleEngine::cannotEvaluate, this, [this](const QString &ruleId, const QString &reason) {
        if (!m_unevaluableRules.contains(ruleId)) {
            m_unevaluableRules.insert(ruleId);
            m_console->appendAutomation(reason);
        }
    });
    // 流程发命令：直接写给设备，不走下面手动发送那一套(那是给人点的)。日志里已经写了「发送：xxx」
    connect(m_runner, &Automation::FlowRunner::sendRequested, this, [this](const QByteArray &data, const QString &shown) {
        m_console->flushPending();  // 先把攒着的流程日志(包括「发送：xxx」)显示出来，再发，顺序跟实际一致
        if (DataSource *source = activeSource()) {
            source->write(data);
            m_console->appendSent(shown);  // 跟手动发送一样记一行 →，发往设备的东西都看得到
        }
    });
    connect(m_runner, &Automation::FlowRunner::logMessage, m_console, &ConsolePanel::appendAutomation);
    // 流程要放提示音：引擎只说放哪个、放多久，这里真正放；放不出来记进运行日志
    m_sound = new SoundPlayer(this);
    connect(m_runner, &Automation::FlowRunner::soundRequested, m_sound, &SoundPlayer::play);
    connect(m_sound, &SoundPlayer::problem, m_console, [this](const QString &text) {
        m_console->appendAutomation(text, QStringLiteral("warning"));  // 放不出声音：橙色提醒
    });
    connect(m_runner, &Automation::FlowRunner::stepChanged, this, [this](const QString &path) {
        m_flowPanel->setRunState(true, path, m_runner->currentFlowId());
    });
    connect(m_runner, &Automation::FlowRunner::transferRequested, this, &MainWindow::startFlowTransfer);
    connect(m_runner, &Automation::FlowRunner::runningChanged, this, [this](bool running) {
        if (!running && m_transfer && m_transferFromFlow)
            m_transfer->cancel();  // 流程停了(手动停止、断开)：它发起的传输也取消
        m_ruleEngine->setBusy(running);  // 有流程在跑，规则先不启动新的
        m_suppressedRules.clear();
        if (running)  // 刚开始时当前位置就是「流程名」，记下来结束时用
            m_runningFlowName = m_runner->currentPath().section(QStringLiteral(" › "), 0, 0);
        m_flowPanel->setRunState(running, m_runner->currentPath(), m_runner->currentFlowId());
    });
    connect(m_runner, &Automation::FlowRunner::finished, this,
            [this](Automation::FlowRunner::Result result, const QString &message) {
                const bool ok = result == Automation::FlowRunner::Result::Success;
                QString text = tr("「%1」%2").arg(m_runningFlowName, Automation::FlowRunner::resultText(result));
                if (!message.isEmpty() && !ok)
                    text += tr("：%1").arg(message);
                m_flowPanel->setLastResult(text, ok);
                statusBar()->showMessage(tr("流程%1").arg(text), 5000);
            });
    // 配置变了：规则、流程分开换。只是启用 / 停用一条规则时，正在跑的流程不受影响
    connect(m_automation, &Automation::AutomationStore::rulesChanged, this, [this] {
        m_ruleEngine->setRules(m_automation->runtimeRules());
        m_unevaluableRules.clear();  // 规则改过了，有问题的话再提示一次
    });
    connect(m_automation, &Automation::AutomationStore::flowsChanged, this, [this] {
        m_runner->setFlows(m_automation->runtimeFlows());
        m_runner->setVariables(m_automation->variables());  // set / saveAs 改的变量每次运行从这里取初值
        m_runner->setKeptVariables(m_automation->keptVariables());
    });
    // 保留的变量被流程改了：写回配置(重启、换方案都还在)，界面上那一格跟着变
    connect(m_runner, &Automation::FlowRunner::keptVariableChanged, m_automation,
            &Automation::AutomationStore::updateKeptValue);
    connect(m_automation, &Automation::AutomationStore::keptValueChanged, m_runner,
            &Automation::FlowRunner::setSharedValue);
    connect(m_automation, &Automation::AutomationStore::runtimeValuesChanged, this, [this] {
        m_ruleEngine->updateRules(m_automation->runtimeRules());
        if (m_runner->isRunning()) { m_runtimeFlowRefreshPending = true; return; }
        m_runner->setFlows(m_automation->runtimeFlows());
        m_runner->setVariables(m_automation->variables());
        m_runner->setKeptVariables(m_automation->keptVariables());
    });
    connect(m_runner, &Automation::FlowRunner::runningChanged, this, [this](bool running) {
        if (running || !m_runtimeFlowRefreshPending) return;
        m_runtimeFlowRefreshPending = false;
        m_runner->setFlows(m_automation->runtimeFlows());
        m_runner->setVariables(m_automation->variables());
        m_runner->setKeptVariables(m_automation->keptVariables());
    });
    // 流程的「提示」步骤：弹一个不挡住主窗口的提示框(不用 exec()，流程照常收数据)。
    // 要等用户的：按钮是「继续」「停止流程」，点了告诉执行引擎；流程先结束了(手动停止)就把框关掉
    connect(m_runner, &Automation::FlowRunner::notifyRequested, this, [this](const QString &message, bool wait) {
        auto *box = new QMessageBox(QMessageBox::Information, tr("流程提示"), message, QMessageBox::NoButton, this);
        box->setAttribute(Qt::WA_DeleteOnClose);  // 关掉就自动释放
        box->setWindowModality(Qt::NonModal);
        if (!wait) {
            box->addButton(tr("知道了"), QMessageBox::AcceptRole);
            box->show();
            return;
        }
        QPushButton *proceed = box->addButton(tr("继续"), QMessageBox::AcceptRole);
        proceed->setProperty("role", "primary");
        box->addButton(tr("停止流程"), QMessageBox::RejectRole);
        // buttonClicked：点了哪个按钮。点右上角关闭也算停止(不然流程会一直卡在这里)
        connect(box, &QMessageBox::buttonClicked, m_runner,
                [this, proceed](QAbstractButton *button) { m_runner->notifyAnswered(button == proceed); });
        connect(box, &QMessageBox::rejected, m_runner, [this] { m_runner->notifyAnswered(false); });
        connect(m_runner, &Automation::FlowRunner::runningChanged, box, [box](bool running) {
            if (!running)
                box->close();
        });
        box->show();
    });
    // 换了方案：在命令行记一笔，回头看日志知道当时用的是哪套流程
    connect(m_profiles, &Automation::ProfileStore::changed, this, [this] {
        const QString id = m_profiles->at(m_profiles->currentIndex()).id;
        if (!m_currentProfileId.isEmpty() && id != m_currentProfileId)
            m_console->appendAutomation(tr("切换到方案「%1」").arg(m_profiles->currentName()));
        m_currentProfileId = id;
    });
    // 手动点「运行」不延时。这里用 lambda：信号只带一个参数，startFlow 的第二个参数用默认值
    connect(m_flowPanel, &FlowPanel::runRequested, this, [this](const QString &flowId) { startFlow(flowId); });
    connect(m_flowPanel, &FlowPanel::stopRequested, m_runner, &Automation::FlowRunner::stop);

    // 文件：文件区的「发送」、命令行「文件」菜单里选的 -> 传输；菜单里的「添加文件…」 -> 切到文件标签添加
    connect(m_filePanel, &FilePanel::sendRequested, this, &MainWindow::sendFile);
    connect(m_console, &ConsolePanel::sendFileRequested, this, &MainWindow::sendFile);
    connect(m_console, &ConsolePanel::addFileRequested, this, [this] {
        m_sidebar->setCurrentTab(SideBar::FilesTab);
        m_filePanel->addFile();
    });

    // 点状态栏里的回复 -> 跳到有命令行控件的那一页(没有就在当前页放一个)
    connect(m_replyButton, &QToolButton::clicked, this, [this] {
        m_workspace->revealConsole();
        m_unread = 0;
        showUnreadReply(0, QString());
    });

    // 侧边栏宽度：拖分隔条时记下来；收起再展开时恢复
    connect(m_mainSplitter, &QSplitter::splitterMoved, this, [this] {
        if (!m_sidebar->isCollapsed() && !m_workspace->isCollapsed())
            m_sidebarWidth = m_mainSplitter->sizes().value(1);
    });
    // 两边可以同时收起(只剩两条窄边)，各自点 » / « 展开
    connect(m_sidebar, &SideBar::collapsedChanged, this, &MainWindow::applySidebarWidth);
    connect(m_workspace, &Workspace::collapsedChanged, this, &MainWindow::applySidebarWidth);

    // 命令行、指令列表、工作台里的按钮 -> 数据源
    connect(m_console, &ConsolePanel::sendRequested, this, &MainWindow::sendToDevice);
    connect(m_commandPanel, &CommandPanel::sendRequested, this, &MainWindow::sendManual);
    // 循环发送不走 sendManual：流程运行时每次都弹窗确认没法用。没连接就把循环全停掉
    connect(m_commandPanel, &CommandPanel::loopSendRequested, this, [this](const QByteArray &data, const QString &shown) {
        if (!activeSource()) {
            m_commandPanel->stopAllLoops();
            m_console->appendInfo(tr("未连接，循环发送已停止"));
            statusBar()->showMessage(tr("先连接设备再循环发送"), 3000);
            return;
        }
        sendBytes(data, shown);
    });
    // 命令行的「指令」菜单：跟在「指令」标签里点「发送」一样
    connect(m_console, &ConsolePanel::sendCommandRequested, m_commandPanel, &CommandPanel::send);
    // 终端里敲的键：已经是要发的原始字节(方向键是 ESC [ A 这种)，直接写给设备，不记「发送」日志
    connect(m_console, &ConsolePanel::terminalInput, this, [this](const QByteArray &bytes) {
        if (DataSource *source = activeSource())
            source->write(bytes);
    });
    connect(m_workspace, &Workspace::commandRequested, this, &MainWindow::sendToDevice);
    connect(m_workspace, &Workspace::flowRequested, this,
            [this](const QString &id) { startFlow(id); });
}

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
            m_decoder->setMode(StreamDecoder::Mode::Custom);
            applyCustomChannels();
            return;
        }
    }

    // 内置格式（或者选中的自定义协议已经不在了：退回自动识别）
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
// 设成「先提示」时弹窗确认；勾上"以后不再询问"就改成「直接发送」(在「自动化」标签里能改回来)
bool MainWindow::confirmManualSend(const QString &shown)
{
    if (!m_runner->isRunning() || m_automation->manualSend() == Automation::AutomationStore::ManualSend::Allow)
        return true;

    // 这里不用 QMessageBox::question() 那种一行的写法，因为要往对话框里加一个勾选框
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("流程正在运行"));
    box.setText(tr("流程「%1」正在运行，手动发送「%2」可能打乱它。\n还要发送吗？").arg(m_runningFlowName, shown));
    QPushButton *send = box.addButton(tr("发送"), QMessageBox::AcceptRole);
    box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(send);
    auto *dontAsk = new QCheckBox(tr("以后不再询问(在「自动化」标签里能改回来)"), &box);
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

    connect(m_console, &ConsolePanel::logLine, m_backgroundLog, &BackgroundLog::append);
    connect(AppLog::notifier(), &AppLog::Notifier::appended, m_backgroundLog,
            &BackgroundLog::appendRuntime, Qt::QueuedConnection);
    connect(AppLog::notifier(), &AppLog::Notifier::appended, this,
            [this](quint64, const QDateTime &, const QString &text) { maybeRecordEvent(text); }, Qt::QueuedConnection);
    for (const auto &entry : AppLog::recentEntries())
        m_backgroundLog->appendRuntime(entry.sequence, entry.time, entry.text);
    connect(m_backgroundLog, &BackgroundLog::changed, this, [this] {
        const auto settings = Theme::settings();
        if (settings.backgroundLog && !logsFocused()) {
            // 新记录会上移旧行，包含清空/过滤前的范围才能擦掉残影。
            update(m_backgroundLogDamage.united(m_backgroundLog->repaintRegion(
                rect(), settings.backgroundLogDetailed, settings.backgroundLogHacker)));
            m_backgroundLogDamage = m_backgroundLog->repaintRegion(
                rect(), settings.backgroundLogDetailed, settings.backgroundLogHacker);
        }
    });
    connect(m_backgroundLog, &BackgroundLog::animationChanged, this, [this] {
        const auto settings = Theme::settings();
        if (settings.backgroundLog && settings.backgroundLogHacker && !logsFocused()) {
            const auto damage = m_backgroundLog->repaintRegion(rect(), settings.backgroundLogDetailed, true, true);
            update(damage.united(m_backgroundLogAnimationDamage));
            m_backgroundLogAnimationDamage = damage;
        }
    });
    connect(m_console, &ConsolePanel::logCleared, m_backgroundLog, &BackgroundLog::clear);
    // 黑客风格的打字机、光标动画：只在开着背景日志、选了黑客风格时跑
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &MainWindow::syncBackgroundLog);
    syncBackgroundLog();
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

void MainWindow::startFlow(const QString &flowId, int delayMs, const QString &triggerLine, const QString &triggerValue)
{
    const Automation::Flow *flow = m_automation->findFlow(flowId);
    if (!flow)
        return;
    if (!activeSource()) {
        m_console->appendAutomation(tr("未连接，没有运行流程「%1」").arg(flow->name));
        statusBar()->showMessage(tr("先连接设备(或者连接方式选「测试数据」再连接)再运行流程"), 3000);
        return;
    }
    m_reportTrigger = triggerLine;  // 流程报告开头写上是哪一行触发的
    m_runner->start(flowId, delayMs, triggerLine, triggerValue);  // 已经有流程在跑就不启动(返回 false)
    m_reportTrigger.clear();
}

void MainWindow::sendFile(const QString &fileId)
{
    const int index = m_files->indexOf(fileId);
    if (index < 0)
        return;
    const FileEntry &file = m_files->at(index);
    const QString label = tr("%1 · %2").arg(file.name, file.options.describe());
    if (!confirmManualSend(label))  // 流程正在跑时，跟手动发命令一样先问一下
        return;

    QByteArray data;
    QString error;
    if (!file.read(&data, &error) || !startTransfer(data, file.fileName(), file.options, label, false, &error)) {
        m_console->appendInfo(tr("没有发送文件：%1").arg(error));
        statusBar()->showMessage(tr("没有发送文件：%1").arg(error), 5000);
    }
}

bool MainWindow::startTransfer(const QByteArray &data, const QString &fileName, const TransferOptions &options,
                               const QString &label, bool fromFlow, QString *error)
{
    DataSource *source = activeSource();
    if (!source) {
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
    TransferOptions transfer = entry.options;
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

void MainWindow::restoreState()
{
    QSettings settings;  // 存在系统的设置里，位置由组织名和程序名决定(见 main.cpp)
    restoreGeometry(settings.value("window/geometry").toByteArray());
    // 各连接方式的参数。老版本只存了串口的三项(serial/port、baud、options)，照样认
    QJsonObject panels = QJsonDocument::fromJson(settings.value("connection/panels").toByteArray()).object();
    if (!panels.contains("serial") && settings.contains("serial/baud")) {
        panels.insert("serial", QJsonObject{
            {"port", settings.value("serial/port").toString()},
            {"baud", settings.value("serial/baud").toString()},
            {"options", QJsonDocument::fromJson(settings.value("serial/options").toByteArray()).object()}});
    }
    loadPanelSettings(panels, settings.value("connection/kind").toString());
    // 新设置存字符串；老设置只有 decoder/mode 整数，按旧模式换算
    QString protocolKey = settings.value("decoder/protocol").toString();
    if (protocolKey.isEmpty())
        protocolKey = protocolKeyFromLegacyMode(settings.value("decoder/mode").toInt());
    const int protocol = m_protocolBox->findData(protocolKey);
    m_protocolBox->setCurrentIndex(protocol >= 0 ? protocol : 0);

    // 侧边栏：停在哪个标签、多宽、收没收起来
    m_sidebarWidth = qMax(320, settings.value("sidebar/width", m_sidebarWidth).toInt());
    // 标签的编号：命令行从侧边栏拿掉以前是 通道 0、命令行 1、指令 2、自动化 3、文件 4，现在少了命令行。
    // 老设置(没有 sidebar/tabs4)按旧编号换算，停在命令行的换成通道
    int tab = settings.value("sidebar/tab", SideBar::ChannelsTab).toInt();
    if (!settings.value("sidebar/tabs4").toBool())
        tab = tab <= 1 ? SideBar::ChannelsTab : tab - 1;
    m_sidebar->setCurrentTab(tab);
    m_sidebar->setCollapsed(settings.value("sidebar/collapsed", false).toBool());
    m_workspace->setCollapsed(settings.value("workspace/collapsed", false).toBool());
    // 窗口显示出来、分隔条有了真实宽度以后再设宽度。singleShot(0)：等手头的事做完、窗口显示后马上执行
    QTimer::singleShot(0, this, &MainWindow::applySidebarWidth);

    // 布局文件不存在或者读不出来，就用默认布局
    QString warning;
    const QJsonObject layout = SafeConfigFile::read(layoutFilePath(), &warning);
    if (!warning.isEmpty())
        m_console->appendInfo(warning);
    if (!layout.isEmpty()) {
        if (!settings.contains(QStringLiteral("channelSend/profiles")))
            loadChannelSendProfiles(layout.value("channelSendProfiles").toArray());
        m_workspace->restoreLayout(layout);
        m_commands->loadJson(layout.value("commands").toArray());  // 老文件没有这一项：没有指令
        m_console->loadSettings(layout.value("console").toObject());  // 老文件没有：用默认值
        // 方案(流程、规则、文件区)。流程要查指令，所以放在指令后面读。读不进来的原因写进命令行，那份配置原样留着
        const QStringList errors = m_profiles->restore(layout);
        for (const QString &error : errors)
            m_console->appendInfo(tr("流程配置读不进来：%1").arg(error));
    } else {
        m_workspace->resetToDefault();
    }
    m_currentProfileId = m_profiles->at(m_profiles->currentIndex()).id;
}

void MainWindow::saveState()
{
    QSettings settings;
    if (!m_presenting)  // 全屏显示页面时不记：下次打开不该是全屏的大小
        settings.setValue("window/geometry", saveGeometry());
    settings.setValue("connection/kind", currentPanel()->key());
    settings.setValue("connection/panels", QJsonDocument(panelSettings()).toJson(QJsonDocument::Compact));
    settings.setValue("decoder/protocol", m_protocolBox->currentData().toString());
    settings.setValue("sidebar/width", m_sidebarWidth);
    settings.setValue("sidebar/tab", m_sidebar->currentTab());
    settings.setValue("sidebar/tabs4", true);  // 新的编号(四个标签)
    settings.setValue("sidebar/collapsed", m_sidebar->isCollapsed());
    settings.setValue("workspace/collapsed", m_workspace->isCollapsed());

    QDir().mkpath(QFileInfo(layoutFilePath()).absolutePath());  // 第一次运行时目录还不存在
    QJsonObject layout = layoutForSaving();
    layout.insert("commands", m_commands->toJson());
    m_profiles->save(&layout);
    layout.insert("console", m_console->saveSettings());
    QString error;
    if (!SafeConfigFile::write(layoutFilePath(), layout, &error)) {
        m_console->appendInfo(error);
        QMessageBox::warning(this, tr("配置保存失败"), error);
    }
}
