// 主窗口的连接：当前连接方式、连接 / 断开、连接状态和收发统计、数据解析协议的切换
#include "ui/mainwindow.h"
#include "comm/remotevelixsource.h"

#include <QComboBox>
#ifdef __EMSCRIPTEN__
#include <QTimer>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QListWidget>
#include <QVBoxLayout>
#include "ui/filepanel.h"
#include "data/timewindow.h"
#include <QScopedValueRollback>
#include "ui/connection/serialpanel.h"
#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "ui/flowpanel.h"
#endif
#include <QLabel>
#include <QMessageBox>
#include <QStatusBar>
#include <QToolButton>

#include "comm/customprotocolstore.h"
#include "comm/datasource.h"
#include "comm/modbussource.h"
#include "comm/pluginprotocol.h"
#include "data/channelstore.h"
#include "data/pluginregistry.h"
#include "ui/commandpanel.h"
#include "ui/connection/connectionpanel.h"
#include "ui/connectionpopover.h"
#include "ui/consolepanel.h"
#include "ui/customprotocoldialog.h"
#include "ui/glowfader.h"
#include "ui/theme.h"
#include "ui/workspace.h"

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

void MainWindow::applyLiveReconnect()
{
#ifdef __EMSCRIPTEN__
    if (m_web) return;
#endif
    DataSource *source = activeSource();
    if (!source || connectingSource())
        return;
    source->close();
    toggleConnection();
    updateConnectionChip();
}

void MainWindow::toggleConnection()
{
#ifdef __EMSCRIPTEN__
    if (m_web) { submitWebConnection(true); return; }
#endif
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
            m_console->appendInfo(tr("测试数据固定以 JustFloat / 文字格式发送，协议已切换回自动识别"));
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
#ifdef __EMSCRIPTEN__
    if (m_web) { refreshWebControls(); return; }
#endif
    const ConnectionPanel *panel = currentPanel();
    const QString brief = panel->brief();
    m_connectionChip->setFullText(brief.isEmpty() ? panel->title() : tr("%1 · %2").arg(panel->title(), brief));
    // 卡片里的按钮：没连是蓝色「连接」，正在连「取消」，连上了是红框「断开」(红色只给危险操作)
    const bool hasActive = activeSource() != nullptr;
    const char *state = hasActive ? "connected" : connectingSource() ? "connecting" : "idle";
    m_popoverConnect->setText(hasActive ? tr("断开") : connectingSource() ? tr("取消连接") : tr("连接"));
    m_popoverConnect->setProperty("state", QString::fromLatin1(state));
    Theme::repolish(m_popoverConnect);
}

void MainWindow::updateConnectionState()
{
#ifdef __EMSCRIPTEN__
    if (m_web) { refreshWebControls(); return; }
#endif
    const DataSource *source = activeSource();
    const DataSource *pending = source ? nullptr : connectingSource();
    const bool open = source != nullptr;

    // VELIX 就是连接按钮：颜色表示状态(没连白、正在连橙、连上绿)，点一下连接 / 取消 / 断开
    m_connectionBox->setEnabled(!pending);
    updateConnectionChip();
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        const bool isRemote = panel->key() == QLatin1String("remoteVelix");
        panel->setConnected(isRemote ? (panel->source()->isOpen() || panel->source()->isConnecting())
                                     : panel->source()->isConnecting());
    }

    m_stateLabel->setToolTip({});
    if (pending) {
        m_stateLabel->setText(tr("● 正在连接 %1…").arg(pending->description()));
        m_brand->setToolTip(tr("正在连接 %1… 单击取消").arg(pending->description()));
    } else if (!source) {
        m_commandPanel->stopAllLoops();  // 断开了：循环发送停掉，重新连上不会自己接着发
        m_stateLabel->setText(tr("● 未连接"));
        m_brand->setToolTip(tr("点击连接设备"));
    }

    updateConnectionIndicators();

    if (const auto *modbus = modbusForStats()) {
        showModbusStats(modbus);
    } else {
        m_statsLabel->clear();
        m_statsLabel->setToolTip({});
    }

    if (m_workspace) {
        const QString desc = source ? source->description()
                                    : (pending ? pending->description() : QString());
        m_workspace->setConnectionState(open, pending != nullptr, desc);
    }
}

// 「协议」下拉框：内置三项 + 用户保存的自定义协议。
// 重建时保留当前选择；如果选中的自定义协议被删了，退回自动识别
void MainWindow::refreshProtocolBox()
{
#ifdef __EMSCRIPTEN__
    if (m_web) return;
#endif
    if (!m_protocolBox || !m_customProtocols)
        return;

    const QString current = m_protocolBox->currentData().toString();
    {
        const QSignalBlocker blocker(m_protocolBox);  // 重建时别触发 currentIndexChanged
        m_protocolBox->clear();
        m_protocolBox->addItem(tr("自动识别"), QStringLiteral("auto"));
        m_protocolBox->addItem(tr("仅 JustFloat"), QStringLiteral("justfloat"));
        m_protocolBox->addItem(tr("仅文字 / FireWater"), QStringLiteral("text"));
        for (const CustomProtocolDefinition &definition : m_customProtocols->definitions()) {
            // JavaScript 写的旧协议已停用(不解析数据)，名字后面注明
            const QString title = definition.format == CustomFormat::Script ? tr("%1（已停用）").arg(definition.name)
                                                                            : definition.name;
            m_protocolBox->addItem(title, QStringLiteral("custom:") + definition.name);
        }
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
#ifdef __EMSCRIPTEN__
    if (m_web) return;
#endif
    if (!m_protocolBox || !m_decoder)
        return;

    const QString key = m_protocolBox->currentData().toString();
    if (const CustomProtocolDefinition *definition = protocolDefinition(key)) {
        m_decoder->setCustomParser(definition->makeParser());
        m_decoder->setDescriptorSyntax(definition->descriptors);
        m_decoder->setMode(StreamDecoder::Mode::Custom);
        applyCustomChannels();
        return;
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
#ifdef __EMSCRIPTEN__
    if (m_web) return;
#endif
    if (!m_protocolBox || !m_customProtocols || !m_store)
        return;
    const QString key = m_protocolBox->currentData().toString();
    if (key.startsWith(QLatin1String("plugin:"))) {
        if (const VelixProtocolPlugin *plugin = PluginRegistry::protocol(key.mid(7)))
            m_store->applyMeta(PluginProtocolParser(plugin).channels());
        return;
    }
    if (const CustomProtocolDefinition *definition = protocolDefinition(key))
        m_store->applyMeta(definition->channels());
}

const CustomProtocolDefinition *MainWindow::protocolDefinition(const QString &key) const
{
    if (!m_customProtocols)
        return nullptr;
    if (key.startsWith(QLatin1String("custom:")))
        return m_customProtocols->find(key.mid(int(QLatin1String("custom:").size())));
    return nullptr;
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

// 设备应答变化只更新指示灯和状态栏，不触发连接重置、停止发送或工作台重载。
void MainWindow::updateConnectionIndicators()
{
    const auto *source = activeSource();
    const auto *modbus = qobject_cast<const ModbusSource *>(source);
    const bool waiting = modbus && modbus->deviceState() == ModbusSource::DeviceState::Waiting;
    const bool offline = modbus && modbus->deviceState() == ModbusSource::DeviceState::Unresponsive;
    const bool problem = modbus && !waiting && !offline
                         && (modbus->failedPoints() > 0 || !modbus->commandError().isEmpty());
    const bool ready = source && !waiting && !offline && !problem;
    if (source) {
        updateReceiveStatus();
        m_brand->setToolTip(tr("已连接 %1，单击断开").arg(source->description()));
    }
    // 顶部连接按钮只反映传输连接，轮询异常只在底栏提示。
    bool connecting = !source && connectingSource();
#ifdef __EMSCRIPTEN__
    if (m_web) connecting = m_web->online() && m_webConnection.value("status") == "connecting";
#endif
    if (m_brand->property("connected").isValid() && m_brand->property("connected").toBool() == bool(source)
        && m_brand->property("connecting").toBool() == connecting
        && m_stateLabel->property("unresponsive").toBool() == offline
        && m_stateLabel->property("problem").toBool() == problem && m_stateLabel->property("waiting").toBool() == waiting)
        return;
    m_stateLabel->setProperty("problem", problem);
    m_brand->setProperty("connected", bool(source));
    m_brand->setProperty("connecting", connecting);
    m_stateLabel->setProperty("connected", ready);
    m_stateLabel->setProperty("waiting", waiting);
    m_stateLabel->setProperty("unresponsive", offline);
    statusBar()->setProperty("connected", ready);
    Theme::repolish(m_brand);
    Theme::repolishTree(statusBar());
    updateBrandGlow();
}

// VELIX 光晕跟随连接和设备状态，悬停时提示可执行的操作。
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

ModbusSource *MainWindow::modbusForStats() const
{
    if (auto *source = activeSource())
        return qobject_cast<ModbusSource *>(source);
    // 断开或重连失败时仍可查看上次统计，切换到别的连接方式后隐藏。
    return currentPanel()->source() == m_lastOpened ? qobject_cast<ModbusSource *>(m_lastOpened) : nullptr;
}

void MainWindow::showModbusStats(const ModbusSource *source)
{
    const auto &s = source->statistics();
    const QString rate = s.completed() ? QString::number(s.successPercent(), 'f', 2) + '%' : QStringLiteral("—");
    const double speed = source->isOpen() ? m_modbusRate.kbPerSecond : 0.0;
    const QString text = tr("%L1 通道 · %L2 帧/s · TX %L3 · RX %L4 · 超时 %L5 · 异常 %L6 · %7 · %8 KB/s")
        .arg(source->pointCount()).arg(source->isOpen() ? m_modbusRate.framesPerSecond : 0)
        .arg(s.tx).arg(s.rx).arg(s.timeouts).arg(s.exceptions).arg(rate)
        .arg(speed, 0, 'f', speed > 0 && speed < 0.1 ? 2 : 1);
    m_statsLabel->setText(text);
    const auto duration = [](double ms) { return QString::number(ms, 'f', 2) + QStringLiteral(" ms"); };
    const QString dash = QStringLiteral("—");
    m_statsLabel->setToolTip((source->isOpen() ? tr("Modbus 收发统计") : tr("Modbus 上次连接统计"))
        + tr("\n成功率 %1 · 帧率按采集帧计算，KB/s 为发送和接收的总速率。").arg(rate)
        + tr("\n发送 %L1 B · 接收 %L2 B · 广播 %L3 次").arg(s.txBytes).arg(s.rxBytes).arg(s.broadcasts)
        + tr("\n平均响应 %1 · 最大响应 %2").arg(s.rx ? duration(s.averageResponseMs()) : dash,
                                                s.rx ? duration(s.maxResponseMs) : dash)
        + tr("\nTX 包含广播，RX 包含异常应答。成功率 = 正常应答 ÷（全部应答 + 超时）。"
             "\n右键清零统计，重新连接成功后自动清零。"));
}

// 状态栏右侧：这一秒收到多少帧、多少行文字、多少认不出的字节、多少数据量
void MainWindow::updateLinkStats()
{
#ifdef __EMSCRIPTEN__
    if (m_web) return;  // 网页轮询的速率和现场采集速率不同
#endif
    updateReceiveStatus();
    auto now = m_decoder->stats();
    // Continuous remote batches bypass StreamDecoder. Count the delivered samples,
    // not the number of HTTP responses or the absolute remote frame number.
    const bool continuous = qobject_cast<RemoteVelixSource *>(activeSource())
        && m_framesSinceOpen > 0 && !m_decoder->lockedChannels();
    if (continuous)
        now.frames = m_framesSinceOpen;
    const StreamDecoder::Stats &last = m_lastStats;

    if (const auto *modbus = modbusForStats()) {
        if (modbus->isOpen() && m_modbusRate.clock.isValid()) {
            const qint64 ms = m_modbusRate.clock.restart();
            const auto &stats = modbus->statistics();
            const quint64 bytes = stats.txBytes + stats.rxBytes;
            if (ms > 0 && bytes >= m_modbusRate.bytes && now.frames >= last.frames) {
                m_modbusRate.framesPerSecond = qRound((now.frames - last.frames) * 1000.0 / ms);
                m_modbusRate.kbPerSecond = (bytes - m_modbusRate.bytes) * 1000.0 / (1024.0 * ms);
            }
            m_modbusRate.bytes = bytes;
        }
        showModbusStats(modbus);
    } else if (activeSource()) {
        QString text = tr("%L1 帧/s · 文字 %L2 行/s · 未识别 %L3 B/s · %4 KB/s")
                           .arg(now.frames - last.frames)
                           .arg(now.lines - last.lines)
                           .arg(now.unknownBytes - last.unknownBytes)
                           .arg((now.bytes - last.bytes) / 1024.0, 0, 'f', 1);
        if (continuous)
            text = tr("远端 %1 通道 · %L2 帧/s · 文字 %L3 行/s")
                .arg(m_store->count()).arg(qMax<qint64>(0, now.frames - last.frames)).arg(now.lines - last.lines);
        else if (m_decoder->lockedChannels() > 0)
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
                ? tr("收到的数据大部分无法识别(每秒约 %L1 字节)：请检查波特率和串口参数；"
                     "若设备使用自定义格式，请在「设置」→「协议」中配置自定义协议").arg(unknown)
                : tr("收到的数据大部分无法识别(每秒约 %L1 字节)：当前协议为「%2」，可能选择有误，请尝试「自动识别」")
                      .arg(unknown).arg(m_protocolBox->currentText());
            text += tr(" · ⚠ 大部分无法识别");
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
#ifdef __EMSCRIPTEN__
    if (m_web) return;
#endif
    const DataSource *source = activeSource();
    if (!source)
        return; // 未连接/正在连接由 updateConnectionState 处理
    if (const auto *modbus = qobject_cast<const ModbusSource *>(source)) {
        QString state;
        switch (modbus->deviceState()) {
        case ModbusSource::DeviceState::Waiting:
            state = tr("已连接，等待应答");
            break;
        case ModbusSource::DeviceState::Online:
            if (modbus->failedPoints() > 0) {
                const int ok = modbus->checkedPoints() - modbus->failedPoints();
                state = ok > 0 ? tr("部分异常 · %1/%2 个测点正常").arg(ok).arg(modbus->pointCount())
                               : tr("设备异常");
            } else {
                state = modbus->commandError().isEmpty() ? tr("通信正常") : tr("指令异常");
            }
            break;
        case ModbusSource::DeviceState::Unresponsive:
            state = tr("设备无响应");
            break;
        case ModbusSource::DeviceState::Disconnected:
            return;
        }
        m_stateLabel->setText(tr("● %1 · 站 %2 · %3").arg(state).arg(modbus->station()).arg(source->description()));
        const auto online = modbus->deviceState() == ModbusSource::DeviceState::Online ? tr("在线") : state;
        m_stateLabel->setToolTip(tr("%1 · 站 %2 · %3").arg(source->description()).arg(modbus->station()).arg(online)
                                 + QLatin1Char('\n') + modbus->diagnosticDetails()
                                 + QLatin1Char('\n') + tr("连续三次超时后仍会轮询，收到应答后自动恢复。"));
        return;
    }
    const QString state = !m_lastReceive.isValid() ? tr("等待数据")
        : m_lastReceive.elapsed() >= 2000 ? tr("暂无新数据") : tr("正在接收");
    m_stateLabel->setText(tr("● 已连接 %1 · %2").arg(source->description(), state));
    m_stateLabel->setToolTip(tr("连接状态与图表暂停互不影响；暂无新数据不代表连接已断开"));
}

#ifdef __EMSCRIPTEN__
void MainWindow::webTool(const QString &name, const QJsonObject &args, std::function<void()> done)
{
    m_web->callTool(name, args, [this, done = std::move(done)](bool ok, const QString &message) {
        if (!ok) {
            statusBar()->showMessage(message, 6000);
            m_console->appendInfo(message);
        }
        if (done) done();
    });
}

// 快速拖动滑条时，同一变量只保留最后一个待提交值，避免请求乱序覆盖。
void MainWindow::submitWebVariable(const QString &name, const QString &value)
{
    if (m_webApplying || !m_web->writable() || m_webProfilePending) return;
    const bool pending = m_webVariablesPending.contains(name);
    m_webVariablesPending.insert(name, value);
    if (pending) return;
    const auto profile = m_webProfile;
    webTool("set_global_variable", {{"name", name}, {"value", value}}, [this, name, value, profile] {
        const auto latest = m_webVariablesPending.take(name);
        if (profile == m_webProfile && value != latest) submitWebVariable(name, latest);
    });
}

void MainWindow::setupWebControls(RemoteVelixSource *source)
{
    // 浏览器收到的是已经解码的快照，协议选择只作用于现场设备。
    m_protocolBox->setCurrentIndex(m_protocolBox->findData("auto"));
    m_web = source;
    m_web->setMirrorMode(true);
    m_workspace->timeWindow()->setExternalFrameClock(true);
    connect(source, &RemoteVelixSource::mirrorSamples, this,
            [this](qint64 first, const QJsonArray &channels, const QList<float> &samples, double intervalUs) {
        auto *window = m_workspace->timeWindow();
        window->setFrameIntervalUs(intervalUs);
        m_store->appendMirrorBatch(first, channels, samples);
        if (!samples.isEmpty()) {
            m_lastReceive.start();
            m_workspace->channelProfiles()->noteFrameWidth(m_store->actualChannelCount());
            window->noteLiveFrames();
        }
    });
    connect(source, &RemoteVelixSource::mirrorTerminal, this, [this](const QByteArray &text) {
        m_console->appendReceivedBytes(text);
        if (m_console->terminalMode()) m_console->feedTerminal(text);
        else m_console->appendReceivedText(QString::fromUtf8(text).trimmed(), true);
    });
    m_webStatus = new QLabel(this);
    m_recordButton->setContextMenuPolicy(Qt::NoContextMenu);
    m_flowPanel->setDesktopFileChecks();
    // 不把桌面文件路径装进浏览器的本地文件系统。只取目录索引，发送沿用现场确认窗口。
    if (auto *tabs = qobject_cast<QStackedWidget *>(m_filePanel->parentWidget())) {
        const int index = tabs->indexOf(m_filePanel);
        const bool current = tabs->currentWidget() == m_filePanel;
        auto *files = new QWidget(tabs);
        auto *layout = new QVBoxLayout(files);
        auto *note = new QLabel(tr("文件由桌面端管理。发送时请在桌面端确认文件和传输方式。"), files);
        note->setWordWrap(true);
        layout->addWidget(note);
        m_webFiles = new QListWidget(files);
        layout->addWidget(m_webFiles);
        auto *send = new QPushButton(tr("在桌面端打开发送窗口…"), files);
        layout->addWidget(send);
        connect(send, &QPushButton::clicked, this, [this] {
            if (auto *item = m_webFiles->currentItem())
                webTool("manage_files_and_recording", {{"action", "show_send_dialog"},
                                                        {"id", item->data(Qt::UserRole).toString()}});
        });
        send->setEnabled(false);
        connect(m_webFiles, &QListWidget::currentRowChanged, send, [this, send](int row) {
            send->setEnabled(row >= 0 && m_web->writable());
        });
        tabs->insertWidget(index, files);
        tabs->removeWidget(m_filePanel);
        if (current) tabs->setCurrentWidget(files);
    }
    statusBar()->insertPermanentWidget(0, m_webStatus);
    connect(source, &RemoteVelixSource::sessionClosed, this, &MainWindow::refreshWebControls);
    connect(m_connectionPopover, &ConnectionPopover::hidden, this, [this] {
        if (!m_webApplying && !m_webPending) submitWebConnection(false);
    });
    connect(m_protocolBox, &QComboBox::activated, this, [this] {
        if (m_webPending || !m_web->writable()) return;
        m_webPending = true;
        refreshWebControls();
        webTool("control_connection", {{"action", "set_protocol"}, {"protocol", m_protocolBox->currentData().toString()}},
                [this] { m_webPending = false; m_webProtocol = {}; refreshWebControls(); });
    });
    connect(m_automation, &Automation::AutomationStore::keptValueChanged, this, &MainWindow::submitWebVariable);
    connect(m_profiles, &Automation::ProfileStore::changed, this, [this] {
        if (m_webApplying || m_webProfilePending || !m_web->writable() || m_profiles->currentName() == m_webProfile)
            return;
        m_webProfilePending = true;
        webTool("control_automation", {{"action", "switch_profile"}, {"name", m_profiles->currentName()}},
                [this] { m_webProfilePending = false; });
    });
    m_flowPanel->setMonitorSource([this] { return m_webRunner.value("monitor").toString(); });
    m_workspace->setFlowMonitorSource([this] { return m_webRunner.value("monitor").toString(); });
    refreshWebControls();
}

void MainWindow::submitWebConnection(bool toggle)
{
    if (!m_web->writable() || m_webPending || m_webConnection.isEmpty()) return;
    const bool idle = m_webConnection.value("status") == "disconnected";
    QJsonObject args;
    if (!idle) {
        if (!toggle) return;
        args.insert("action", "disconnect");
    } else {
        const auto kind = m_connectionBox->currentData().toString();
        const auto before = m_webBaseline.value(kind).toObject();
        QJsonObject patch;
        if (auto *panel = m_panels.value(m_connectionBox->currentIndex()); panel && panel->source() != m_web) {
            const auto now = panel->saveSettings();
            for (auto it = now.begin(); it != now.end(); ++it)
                if (it.value() != before.value(it.key())) patch.insert(it.key(), it.value());
        }
        if (!toggle && kind == m_webKind && patch.isEmpty()) return;
        args = {{"action", toggle ? "connect" : "configure"}, {"kind", kind}, {"settings", patch}};
    }
    QJsonObject expected;
    for (const auto key : {"session", "currentKind", "status"})
        expected.insert(key, m_webConnection.value(key));
    args.insert("expected", expected);
    m_webPending = true;
    refreshWebControls();
    webTool("control_connection", args, [this] {
        m_webPending = false;
        m_webBaseline = {};
        refreshWebControls();
    });
}

void MainWindow::refreshWebControls()
{
    const bool online = m_web->online();
    const bool ready = online && !m_webConnection.isEmpty();
    const bool editable = ready && m_web->writable() && !m_webPending;
    const bool connected = ready && m_web->isOpen();
    const bool pending = ready && m_webConnection.value("status") == "connecting";
    const bool idle = !connected && !pending;
    m_webStatus->setText(!online ? (m_web->isConnecting() ? tr("远程连接中") : tr("远程离线"))
                                 : m_web->writable() ? tr("远程在线") : tr("远程在线 · 只读"));
    m_brand->setEnabled(editable);
    m_recordButton->setEnabled(editable && !m_webRecordingPending);
    if (m_webFiles) m_webFiles->parentWidget()->setEnabled(online);
    m_connectionChip->setEnabled(ready && !m_webPending);
    m_connectionBox->setEnabled(editable && idle);
    m_connectionStack->setEnabled(editable && idle && m_connectionBox->currentData().toString() != "remoteVelix");
    m_protocolBox->setEnabled(editable);
    m_popoverConnect->setEnabled(editable);
    m_popoverConnect->setText(connected ? tr("断开") : pending ? tr("取消连接") : tr("连接"));
    m_popoverConnect->setProperty("state", connected ? "connected" : pending ? "connecting" : "idle");
    Theme::repolish(m_popoverConnect);
    const auto kind = m_connectionBox->currentData().toString();
    auto *panel = m_panels.value(m_connectionBox->currentIndex());
    const QString brief = kind == m_webKind ? m_webConnection.value("brief").toString()
                                            : panel ? panel->brief() : QString();
    const QString title = m_connectionBox->currentText();
    m_connectionChip->setFullText(!ready ? tr("等待桌面连接") : brief.isEmpty() ? title : title + " · " + brief);
    updateConnectionIndicators();
    const auto desc = m_webConnection.value("description").toString();
    m_brand->setToolTip(connected ? tr("断开现场设备") : pending ? tr("取消连接") : tr("连接现场设备"));
    m_stateLabel->setText(!online ? tr("● 远程服务未连接") : connected ? tr("● 已连接 %1").arg(desc)
                          : pending ? tr("● 正在连接 %1").arg(desc) : tr("● 设备未连接"));
    m_workspace->setConnectionState(connected, pending, idle ? QString() : desc);
    if (idle) m_commandPanel->stopAllLoops();
}

void MainWindow::receiveWebState(const QJsonObject &snapshot)
{
    const QScopedValueRollback<bool> guard(m_webApplying, true);
    const auto state = snapshot.value("state").toObject();
    if (m_webFiles && m_webFiles->isVisible() && (!m_webFileScan.isValid() || m_webFileScan.elapsed() > 1500)) {
        m_web->requestFileList();
        m_webFileScan.start();
    }
    if (m_webFiles && state.contains("files") && state.value("files").toArray() != m_webFileIndex) {
        m_webFiles->clear();
        m_webFileIndex = state.value("files").toArray();
        for (const auto &v : m_webFileIndex) {
            const auto f = v.toObject();
            const QString folder = f.value("folder").toString();
            const QString tags = f.value("tags").toVariant().toStringList().join(", ");
            auto *item = new QListWidgetItem((folder.isEmpty() ? QString() : folder + "/") + f.value("name").toString()
                                             + (tags.isEmpty() ? QString() : "  ·  " + tags), m_webFiles);
            item->setData(Qt::UserRole, f.value("id").toString());
        }
    }
    const auto recording = state.value("recording").toObject();
    const bool recordingChanged = recording.value("active") != m_webRecording.value("active");
    m_webRecording = recording;
    if (recordingChanged) updateRecordButton();
    const auto connection = state.value("connection").toObject();
    const auto protocol = state.value("protocol").toObject();
    const auto remoteKind = connection.value("currentKind").toString();
    const bool permissionChanged = m_webWritable != m_web->writable();
    m_webWritable = m_web->writable();
    const bool editing = m_connectionPopover->isVisible() && connection.value("status") == "disconnected"
                         && !permissionChanged && m_webConnection.value("status") == "disconnected";
    // 热插拔时即使卡片开着也更新端口列表，保留正在编辑的路径和查询选项。
    const auto ports = connection.value("serialPorts").toArray();
    if (ports != m_serialPorts || m_webConnection.isEmpty()) {
        m_serialPorts = ports;
        for (auto *box : m_connectionStack->findChildren<QComboBox *>()) {
            if (!box->property("serialPortSelector").toBool() || box->property("desktopPorts").toJsonArray() == ports)
                continue;
            const QSignalBlocker blocker(box);
            box->setProperty("desktopPorts", ports);
            SerialPanel::fillPorts(box, SerialPanel::portOf(box));
        }
    }
    if (!m_webPending && !editing && !remoteKind.isEmpty()
        && (connection != m_webConnection || m_webBaseline.isEmpty() || permissionChanged)) {
        const auto kinds = connection.value("availableKinds").toArray();
        if (kinds != m_webConnection.value("availableKinds").toArray()) {
            QSet<QString> supported;
            for (const auto &v : kinds) {
                const auto item = v.toObject();
                const auto key = item.value("kind").toString();
                supported.insert(key);
                if (m_connectionBox->findData(key) < 0) {
                    // 桌面专用驱动仍可使用现场已保存的参数连接。
                    m_connectionStack->addWidget(new QLabel(tr("使用桌面端已保存的参数")));
                    m_connectionBox->addItem(item.value("title").toString(), key);
                }
            }
            if (auto *model = qobject_cast<QStandardItemModel *>(m_connectionBox->model())) {
                for (int i = 0; i < m_connectionBox->count(); ++i) {
                    const auto key = m_connectionBox->itemData(i).toString();
                    model->item(i)->setEnabled(supported.contains(key) && key != "remoteVelix");
                }
            }
        }
        const auto settings = connection.value("panelSettings").toObject();
        for (auto *panel : m_panels) {
            if (panel->source() == m_web || !settings.contains(panel->key())) continue;
            panel->loadSettings(settings.value(panel->key()).toObject());
        }
        m_webConnection = connection;
        m_webKind = remoteKind;
        m_webBaseline = panelSettings();
        const int index = m_connectionBox->findData(remoteKind);
        if (index >= 0) m_connectionBox->setCurrentIndex(index);
        refreshWebControls();
    }
    if (state.contains("deviceStateText")) m_stateLabel->setText(state.value("deviceStateText").toString());
    if (state.contains("deviceStatsText")) m_statsLabel->setText(state.value("deviceStatsText").toString());
    if (!m_webPending && protocol != m_webProtocol) {
        const QSignalBlocker blocker(m_protocolBox);
        m_protocolBox->clear();
        for (const auto &v : protocol.value("available").toArray()) {
            auto item = v.toObject();
            m_protocolBox->addItem(item.value("label").toString(), item.value("key").toString());
        }
        m_protocolBox->setCurrentIndex(m_protocolBox->findData(protocol.value("current").toString()));
        m_webProtocol = protocol;
    }
    if (m_webProfilePending) return;
    if (snapshot.contains(QStringLiteral("commands"))) {
        const auto commands = snapshot.value(QStringLiteral("commands")).toArray();
        if (commands != m_webCommands) {
            m_webCommands = commands;
            m_commands->loadJson(commands);
        }
    }
    const auto profile = snapshot.value("currentProfile").toString();
    if (!profile.isEmpty() && profile != m_profiles->currentName()) {
        for (int i = 0; i < m_profiles->count(); ++i)
            if (m_profiles->at(i).name == profile) { m_profiles->switchTo(i); break; }
    }
    m_webProfile = profile;
    for (const auto &v : snapshot.value("variables").toArray()) {
        const auto var = v.toObject();
        const auto name = var.value("name").toString();
        if (!m_webVariablesPending.contains(name))
            m_automation->setSharedValue(name, var.value("value").toString());
    }
    const auto runner = state.value("flowRunner").toObject();
    if (runner != m_webRunner) {
        m_webRunner = runner;
        const bool running = runner.value("running").toBool();
        const QString id = running ? runner.value("flowId").toString() : QString();
        const QString path = running ? runner.value("path").toString() : QString();
        m_flowPanel->setRunState(running, path, id);
        m_workspace->setRunningFlowId(id);
        m_workspace->setRunningFlow(path.section(QStringLiteral(" › "), 0, 0));
        m_workspace->setFlowPath(path);
    }
}
#endif
