// MainWindow 的连线：各部分之间只用信号与槽连接，都在这里接(见 CLAUDE.md「代码结构规则」)。
// 从 mainwindow.cpp 分出来，免得一个文件几千行
#include "ui/mainwindow.h"
#include "ui/controlfeedback.h"
#include "ui/ambientrenderer.h"
#include "ui/checksumwindow.h"
#include "ui/connectionpopover.h"
#include "ui/glowfader.h"
#include "ui/connection/modbuspanel.h"
#include "ui/connection/remotevelixpanel.h"
#include <QSettings>
#include <chrono>
#include "ui/stepdialog.h"
#include "comm/replaysource.h"
#include "comm/remotevelixsource.h"
#include "comm/serverbridge.h"
#include <QComboBox>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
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
#include "ui/macwindow.h"
#include "ui/winwindow.h"
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/connection/modbuspanel.h"
#include "ui/connection/rttpanel.h"
#include "ui/connection/mqttpanel.h"
#include "ui/connection/networkpanels.h"
#include "ui/connection/replaypanel.h"
#include "ui/connection/csvpanel.h"
#include "ui/matcheditor.h"
#include "ui/shortcuts.h"
#include "ui/waveformview.h"
#include "ui/connection/serialpanel.h"
#include "ui/connection/simulatedpanel.h"
#include "ui/connection/websocketpanel.h"
#include "ui/connection/sshpanel.h"
#include "ui/consoletile.h"
#include "ui/filepanel.h"
#include "ui/videotile.h"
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

// 按顺序接：同一个信号的几个槽按连接的先后调用，有几处顺序有讲究(比如解码器先写进数据中心、
// 再让 function 覆盖当前帧；设备的每一行先给正在等回复的流程、再给规则)，别打乱
void MainWindow::connectDataFlow()
{
    connectChannels();
    connectSources();
    connectDecoder();
    connectAutomation();
    connectSending();
}

// 网页同步了桌面的流程配置。连接远程工作台时，自动化仍由桌面端执行一次。
static bool isWebMirror(const DataSource *source)
{
#ifdef __EMSCRIPTEN__
    return qobject_cast<const RemoteVelixSource *>(source) != nullptr;
#else
    Q_UNUSED(source)
    return false;
#endif
}

// 日志、图像、通道列表(添加到波形、配置通道发送)、通道发送、function
void MainWindow::connectChannels()
{
    wireLogs();
    connect(m_workspace->timeWindow(), &TimeWindow::singleTriggerCaptured, this, [this](qint64 first, qint64 last) {
        if (m_workspace->timeWindow()->trigger().autoExport)
            exportTriggerCapture(first, last);
    });
    connect(m_decoder, &StreamDecoder::imageReceived, m_workspace, [this](const ImageFrame &frame) {
        const QImage image = frame.toImage();
        if (!image.isNull()) emit m_workspace->imageReceived(frame.id, image);
    });
    // 直接连接：右键菜单弹出前工作台就要把目标波形填进子菜单
    connect(findChild<ChannelPanel *>(), &ChannelPanel::waveformMenuRequested,
            m_workspace, &Workspace::fillWaveformMenu, Qt::DirectConnection);
    connect(findChild<ChannelPanel *>(), &ChannelPanel::channelSendRequested,
            this, &MainWindow::configureChannelSend);
    findChild<ChannelPanel *>()->setCanWriteValue([this](int channel) { return canWriteModbusChannel(channel); });
    connect(findChild<ChannelPanel *>(), &ChannelPanel::writeValueRequested, this, &MainWindow::writeModbusChannel);
    for (ChannelSender *sender : m_channelSenders) wireChannelSender(sender);
    // 流程往在线文件夹上传了文件：文件区重新读那个文件夹(#13)
    connect(m_runner, &Automation::FlowRunner::onlineFolderChanged, m_filePanel, &FilePanel::rereadAfterChange);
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
            if (!*ok && error->isEmpty()) *error = tr("通道尚无有效值");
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
}

// 工具栏，以及每种连接方式的数据源：连上、断开、收到数据、出错
// 未收到 #ID 时按连接端点区分。忽略波特率、刷新周期等设置，布局只保存摘要。
static QString staticEndpoint(const ConnectionPanel &panel)
{
    const auto settings = panel.saveSettings();
    QJsonObject endpoint{{"source", panel.key()}};
    for (const auto *key : {"port", "host", "tcpPort", "slave", "localPort", "remoteHost", "remotePort",
                            "subscribe", "plugin", "interface", "serialNumber", "device", "url", "path", "mode"}) {
        if (settings.contains(key))
            endpoint.insert(key, settings.value(key));
    }
    const auto bytes = QJsonDocument(endpoint).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

void MainWindow::connectSources()
{
    // 工具栏
    connect(m_brand, &QToolButton::clicked, this, &MainWindow::toggleConnection);
    connect(m_protocolBox, &QComboBox::currentIndexChanged, this, &MainWindow::applyProtocol);

    // 每种连接方式的数据源接法完全一样：用基类指针 DataSource* 统一处理，这就是多态的用处
    for (ConnectionPanel *panel : std::as_const(m_panels)) {
        DataSource *source = panel->source();
#ifndef __EMSCRIPTEN__
        if (auto *remote = qobject_cast<RemoteVelixSource *>(source)) {
            m_workspace->attachRemoteWorkspace(remote);
            connect(remote, &RemoteVelixSource::mirrorSamples, this,
                    [this, remote](qint64 first, const QJsonArray &channels, const QList<float> &samples, double us) {
                if (activeSource() != remote) return;
                auto *clock = m_workspace->timeWindow();
                clock->setExternalFrameClock(true);
                clock->setFrameIntervalUs(us);
                m_store->appendMirrorBatch(first, channels, samples);
                if (!samples.isEmpty()) {
                    m_lastReceive.start();
                    m_framesSinceOpen += samples.size() / channels.size();
                    m_workspace->channelProfiles()->noteFrameWidth(m_store->actualChannelCount());
                    clock->noteLiveFrames();
                }
            });
            connect(remote, &RemoteVelixSource::sessionClosed, this, [this] {
                m_workspace->timeWindow()->setExternalFrameClock(false);
            });
        }
#endif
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
            const auto received = std::chrono::steady_clock::now();
            if (!data.isEmpty())
                m_lastReceive.start();
            const auto *replay = qobject_cast<ReplaySource *>(source);
            m_functions->setInputTimestamp(replay ? replay->timestampSeconds() : -1.0);
            if (!replay || !replay->isSeeking()) m_recorder->record(data);  // 在录制的话原样存一份(没在录什么都不做)
            if (!replay)
                m_bridge->deviceBytesReceived(data);  // 开了服务器转发的话原样传上去(没开什么都不做)
            m_console->appendReceivedBytes(data);  // 命令行开着 HEX 时按十六进制显示(没开什么都不做)
            if (!replay || !replay->isSeeking())
                emit m_workspace->deviceBytesReceived(data);  // 插件控件收原始字节
            qsizetype used = 0;
            if (m_transfer)
                used = m_transfer->feed(data);  // 传输可能在这一批中间结束，m_transfer 会被清空
            if (used < data.size()) {
                // 流程的等待步骤按字节等(设备回二进制应答)时拿原始字节匹配；先给它，再解码成行和帧
                if (!replay || !replay->isSeeking()) {
                    const QByteArray rest = used > 0 ? data.mid(used) : data;
                    m_runner->feedBytes(rest);
                    m_ruleEngine->feedBytes(rest);  // 按字节触发的规则
                }
                const auto before = m_store->totalFrames();
                m_decoder->feed(QByteArrayView(data).sliced(used));  // 剩下的(比如设备打印的结果)照常显示
                if (!replay && m_store->totalFrames() > before)
                    m_workspace->timeWindow()->noteReceivedBatch(std::chrono::duration<double>(received.time_since_epoch()).count());
            }
        });

        // 连接状态
        connect(source, &DataSource::opened, this, [this, source, panel] {
            m_terminalLine.clear();
            ++m_deviceSession;
            m_emptyChannelsChecked = false;  // 新连接：重新数设备发几路
            m_hasPendingChannelInfo = false;  // 上次连接没核对完的 #CH 不要了
            m_framesSinceOpen = 0;
            m_widestFrame = 0;
            m_lastReceive.invalidate();
            const bool csvFile = qobject_cast<CsvSource *>(source);
            m_csvDataLoaded = false;
            // 实时设备共用时间轴，CSV 和录制回放有各自的时间原点。
            const auto endpoint = staticEndpoint(*panel);
            const auto layout = panel->channelLayout();
            const auto addresses = panel->channelAddresses();
            m_lastLayout = layout;
            const bool live = !csvFile && !qobject_cast<ReplaySource *>(source);
            if (!live || m_csvNamesSaved || qobject_cast<ReplaySource *>(m_lastOpened)) {
                const QJsonArray functionDefinitions = m_functions->functions();
                if (csvFile) m_pendingCsvFunctions = functionDefinitions;
                // 静态通道：重连后放回原位，值标成「上次的」，等设备发新的(CSV 文件不带)
                // (正在看 CSV 时不记：那时没有静态通道，留着打开 CSV 之前的)
                if (!m_csvNamesSaved)
                    m_staticChannelsBeforeCsv = m_store->staticChannelsJson();
                if (csvFile && !m_csvNamesSaved)
                    m_workspace->channelProfiles()->capture(*m_store);
                m_store->reset();  // 换了一种数据源：上一种的通道名称和数据不能留着，免得看错
                m_functions->clear();  // 通道已经随 reset 没了，只清记录
                if (csvFile) {
                    // CSV 用文件自己的通道名：先把用户改的名字 / 单位收起来(连着打开两个 CSV 时只收第一次的)
                    if (!m_csvNamesSaved) {
                        m_workspace->channelProfiles()->setCsvPreview(true);
                        m_savedAliases = m_store->aliases();
                        m_savedUnits = m_store->units();
                        m_csvNamesSaved = true;
                    }
                    m_store->setAliases({});
                    m_store->setUnits({});
                } else {
                    if (m_csvNamesSaved) {  // 从 CSV 换回设备：用户改的名字 / 单位放回来
                        m_workspace->channelProfiles()->setCsvPreview(false);
                        m_store->setAliases(m_savedAliases);
                        m_store->setUnits(m_savedUnits);
                        m_csvNamesSaved = false;
                        m_store->restoreStaticChannels(m_staticChannelsBeforeCsv);
                        // function 的位置是按 CSV 的通道算的：不带过来，排在设备通道后面
                        m_functions->setDefinitions(FunctionDefinition::withoutChannelSlots(functionDefinitions));
                        m_workspace->channelProfiles()->restoreCurrent(m_store);
                    } else {
                        m_store->restoreStaticChannels(m_staticChannelsBeforeCsv);  // 先于 function：通道编号才对得上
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
            m_functions->setIdleGenerationEnabled(!live);  // 实时连接等首批数据到达后再允许空闲补帧
            if (!csvFile)
                m_store->beginStaticSession(endpoint);
            if (live)
                m_store->beginLiveSession(addresses);
            else
                m_store->setAddresses(addresses);
            if (auto *modbus = qobject_cast<ModbusPanel *>(panel))
                m_store->setAddressLabels(modbus->addressLabels(), modbus->generatedNames());
            m_workspace->channelProfiles()->beginConnection(m_store);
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
            m_modbusRate = {};
            if (qobject_cast<ModbusSource *>(source))
                m_modbusRate.clock.start();
            m_garbledSeconds = 0;
            m_garbledHinted = false;
            m_ruleEngine->reset();  // 重新连上：once 规则又可以触发一次，计数从头数
            m_unevaluableRules.clear();
            m_console->appendInfo(tr("已连接 %1").arg(source->description()));
            m_console->focusTerminal();  // 终端模式：连上就能直接打字
            updateConnectionState();
            // 解码器已就绪，先查询一次，再启动连接流程。终端发送记录和字节统计走同一路径。
            const auto query = panel->startupQuery();
            if (!query.isEmpty() && source == activeSource())
                sendBytes(query, QString::fromUtf8(query.trimmed()));
            const bool runAutomation = live && !isWebMirror(source);
            m_ruleEngine->setTimersActive(runAutomation);
            const QString autoFlow = m_automation->onConnectFlow();
            if (runAutomation && !autoFlow.isEmpty()) {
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
            m_terminalLine.clear();
            // 保留断开前的显示。下次打开时 beginStaticSession 会标记上次的静态值。
            if (!qobject_cast<CsvSource *>(source) && !qobject_cast<ReplaySource *>(source))
                m_functions->setIdleGenerationEnabled(false);
            m_workspace->timeWindow()->stopLiveSession();
            m_workspace->channelProfiles()->endConnection();
            m_console->appendInfo(tr("已断开"));
            updateConnectionState();
            m_ruleEngine->setTimersActive(false);
            // 「设备断开」触发的规则(CSV 文件、录制回放放完不算断开)
            if (!qobject_cast<CsvSource *>(source) && !qobject_cast<ReplaySource *>(source) && !isWebMirror(source))
                m_ruleEngine->feedDisconnect();
        });
        connect(source, &DataSource::errorOccurred, this, [this](const QString &message) {
            statusBar()->showMessage(message, 5000);
            m_console->appendInfo(message);
        });
        connect(source, &DataSource::notice, m_console, &ConsolePanel::appendInfo);
        // Modbus 写的结果(MODBUS OK 40101 5 / MODBUS FAIL …)交给自动化：流程「等待」、规则都能等到，
        // 跟设备发来的一行文字一样用。命令行里已经有上面那条中文提示，这一行不再显示
        if (auto *modbus = qobject_cast<ModbusSource *>(source)) {
            connect(modbus, &ModbusSource::diagnosticsChanged, this, [this, modbus] {
                if (modbus != activeSource())
                    return;
                m_store->setReadErrors(modbus->pointErrors());
                updateConnectionIndicators();
            });
            connect(modbus, &ModbusSource::deviceStateChanged, this, [this, modbus] {
                // 打开和关闭由 opened / closed 统一刷新。
                if (modbus == activeSource() && modbus->deviceState() != ModbusSource::DeviceState::Waiting)
                    updateConnectionIndicators();
            });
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
}

// 解码器 -> 数据中心 / function / 命令行 / 终端；#DT、未读
void MainWindow::connectDecoder()
{
    // 插件控件收设备发来的文字行(数据行也算)
    connect(m_decoder, &StreamDecoder::textReceived, m_workspace, &Workspace::deviceTextReceived);
    connect(m_decoder, &StreamDecoder::dataLineReceived, m_workspace, &Workspace::deviceTextReceived);
    // 解码器 -> 数据中心 / 命令行
    m_decoder->setPreferFlatFrames(true);
    auto checkEmptyChannels = [this](int frameCount, int lastWidth) {
        // 侧栏跟随最新一帧的路数，保留旧采样不影响这里的计数。
        m_workspace->channelProfiles()->noteFrameWidth(lastWidth);
        if (m_emptyChannelsChecked || qobject_cast<CsvSource *>(activeSource()))
            return;
        if (lastWidth > 0)
            m_widestFrame = lastWidth;
        m_framesSinceOpen += frameCount;
        constexpr qint64 kStartupFrames = 50;
        constexpr qint64 kCheckFrames = 200;
        if (m_framesSinceOpen < kStartupFrames + kCheckFrames)
            return;
        m_emptyChannelsChecked = true;
        const int removed = m_store->trimEmptyActualChannels(m_widestFrame, m_store->sessionStart() ? 0 : m_framesSinceOpen - kStartupFrames);
        if (removed > 0)
            m_console->appendInfo(tr("去掉了 %1 个没有数据的旧通道(设备现在发 %2 路)").arg(removed).arg(m_widestFrame));
    };
    connect(m_decoder, &StreamDecoder::framesDecoded, m_store, &ChannelStore::appendFrames);
    // 必须排在上面 appendFrames 后面：先把实际帧写进 ChannelStore，再覆盖 function 输出在当前帧的值
    connect(m_decoder, &StreamDecoder::framesDecoded, m_functions,
            &FunctionManager::processFrames);
    // 设备不发 #CH 时也去掉空的旧通道：收到一批数据(200 帧)以后，按设备现在发几路，
    // 把后面一直没有数据的占位通道去掉(上次的设备路数多、恢复 function 位置时补出来的)。每次连接只做一次
    connect(m_decoder, &StreamDecoder::framesDecoded, this, [checkEmptyChannels](const QList<QList<float>> &frames) {
        // 按设备现在发的路数(最后一帧)，不按见过最宽的：刚连上时帧没对齐，可能错拆出一两帧很宽的乱帧。
        // 最近有数据的通道不会被去掉，设备切模式发的路数变了也不会误删
        checkEmptyChannels(int(frames.size()), frames.isEmpty() ? 0 : int(frames.last().size()));
    });
    const auto noteFrames = [this] {
        auto *source = activeSource();
        auto *window = m_workspace->timeWindow();
        if (const auto *replay = qobject_cast<ReplaySource *>(source)) {
            if (!replay->isSeeking())
                window->notePlaybackFrames(replay->timestampSeconds() * 1000.0, replay->playbackSpeed());
        } else if (source && !qobject_cast<CsvSource *>(source)) {
            window->noteLiveFrames();
            m_functions->setIdleGenerationEnabled(true);
        }
    };
    connect(m_decoder, &StreamDecoder::framesDecoded, this, noteFrames);
    connect(m_decoder, &StreamDecoder::flatFramesDecoded, m_store, &ChannelStore::appendFlatFrames);
    connect(m_decoder, &StreamDecoder::flatFramesDecoded, m_functions, &FunctionManager::processFlatFrames);
    connect(m_decoder, &StreamDecoder::flatFramesDecoded, this, [checkEmptyChannels](const float *, int frameCount, int channels) {
        checkEmptyChannels(frameCount, channels);
    });
    connect(m_decoder, &StreamDecoder::flatFramesDecoded, this, noteFrames);
    // 自动化的「通道数值」条件：一批帧(设备数据和 function 输出)都写好以后逐帧检查。
    // CSV 文件是查看用的，不拿它触发规则、推进流程
    connect(m_functions, &FunctionManager::framesReady, this, [this](qint64 firstFrame, int count) {
        if (qobject_cast<CsvSource *>(activeSource())) return;
        if (auto *replay = qobject_cast<ReplaySource *>(activeSource()); replay && replay->isSeeking()) return;
        m_runner->feedFrames(firstFrame, count);
        m_ruleEngine->feedFrames(firstFrame, count);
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
    // 设备发了 #CH：先不套，等后面的波形帧来了核对路数。
    // 串口丢了字节时 #CH 可能少了几个名字，直接套上会把名字安错位置
    connect(m_decoder, &StreamDecoder::channelInfoReceived, this, [this](const QList<ChannelMeta> &channels) {
        m_pendingChannelInfo = channels;
        m_pendingChannelFrames = 0;
        m_hasPendingChannelInfo = true;
    });
    // 刚切模式时可能还夹着旧帧。普通帧和已锁定路数的 JustFloat 批次共用 20 帧核对窗口。
    auto checkChannelInfo = [this](int width, int count) {
        if (!m_hasPendingChannelInfo || count <= 0)
            return;
        const auto names = m_pendingChannelInfo.size();
        if (width == names) {
            m_hasPendingChannelInfo = false;
            applyChannelInfo(m_pendingChannelInfo);
        } else if ((m_pendingChannelFrames += count) >= 20) {
            m_hasPendingChannelInfo = false;
            m_console->appendInfo(tr("设备发的通道名有 %1 个，跟波形的 %2 路对不上，没有用(可能收坏了，设备再发一次就好)")
                                      .arg(names).arg(width));
        }
    };
    connect(m_decoder, &StreamDecoder::framesDecoded, this, [this, checkChannelInfo](const QList<QList<float>> &frames) {
        for (const auto &frame : frames) {
            if (!m_hasPendingChannelInfo)
                break;
            checkChannelInfo(int(frame.size()), 1);
        }
    });
    connect(m_decoder, &StreamDecoder::flatFramesDecoded, this, [checkChannelInfo](const float *, int count, int width) {
        checkChannelInfo(width, count);
    });
    // 静态通道：设备发了 "#VAL 模式=2"(或者自定义协议的脚本返回了 static)。第一次出现的在命令行说一声
    connect(m_decoder, &StreamDecoder::staticValuesReceived, this,
            [this](const QList<ChannelMeta> &names, const QList<float> &values) {
                const QStringList created = m_store->setStaticValues(names, values);
                // 即使设备重复回报相同的值，也可能需要纠正刚手动发送的设定值。
                for (qsizetype i = 0; i < qMin(names.size(), values.size()); ++i) {
                    if (std::isfinite(values.at(i)) && !names.at(i).name.trimmed().isEmpty())
                        emit m_workspace->staticValueReceived(names.at(i).name.trimmed(), values.at(i));
                }
                if (!created.isEmpty())
                    m_console->appendInfo(tr("新的静态通道：%1(变了才发，值一直保持)").arg(created.join(QStringLiteral("、"))));
            });
    connect(m_decoder, &StreamDecoder::deviceIdReceived, this, [this](const QString &id) {
        auto *profiles = m_workspace->channelProfiles();
        const auto previous = profiles->current();
        m_store->identifyStaticDevice(id);
        profiles->receiveDeviceId(id, m_store);
        if (previous != profiles->current()) {
            m_console->appendInfo(profiles->current().isEmpty()
                ? tr("设备代号「%1」未匹配模板，使用设备名称").arg(id)
                : tr("设备代号「%1」已匹配模板「%2」").arg(id, profiles->current()));
        }
    });
    // 设备发了 "#DT 100us"：设到所有波形图共用的横轴上。设备重发同样的值不再提示
    connect(m_decoder, &StreamDecoder::frameIntervalReceived, this, [this](double microseconds) {
        TimeWindow *window = m_workspace->timeWindow();
        if (window->timestampFallback() || window->timing() != TimeWindow::Timing::Manual
            || window->frameIntervalUs() == microseconds)
            return;
        window->setFrameIntervalUs(microseconds);
        m_console->appendInfo(microseconds > 0.0 ? tr("设备设了每帧间隔 Δt = %1，横轴按时间显示")
                                                       .arg(FrameTime::formatInterval(microseconds))
                                                 : tr("设备取消了每帧间隔，横轴按帧号显示"));
    });
}

// 设备发的 #CH 跟后面的波形帧路数对上了：套上通道名(见 connectDecoder)
void MainWindow::applyChannelInfo(const QList<ChannelMeta> &channels)
{
    // 设备可能隔一会儿就重发一次 #CH(怕上位机后连上错过)：跟现在的一样就不提示，免得刷屏
    bool same = channels.size() <= m_store->actualChannelCount();
    for (int i = 0; same && i < channels.size(); ++i) {
        const ChannelStore::Channel &channel = m_store->channel(m_store->actualChannelIndex(i));
        same = (channels.at(i).name.isEmpty() || channels.at(i).name == channel.deviceName)
               && channels.at(i).unit == channel.deviceUnit;
    }
    m_store->applyMeta(channels);
    if (!same)
        m_console->appendInfo(tr("设备更新了 %1 个通道的名称").arg(channels.size()));
    // 设备说了自己有几路：多出来、一直是空的通道(上次的设备路数多，恢复 function 位置时补出来的)去掉
    const int removed = m_store->trimEmptyActualChannels(int(channels.size()));
    if (removed > 0)
        m_console->appendInfo(tr("去掉了 %1 个没有数据的旧通道(设备现在只有 %2 路)").arg(removed).arg(channels.size()));
}

// 自动化：规则、流程、提示音、变量、方案
void MainWindow::connectAutomation()
{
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
#ifdef __EMSCRIPTEN__
                if (m_web) return;
#endif
                int delayMs = 0;
                bool offline = false;
                QString name = ruleId;
                for (const Automation::Rule &rule : m_automation->rules()) {
                    if (rule.id != ruleId)
                        continue;
                    delayMs = rule.delayMs;
                    name = rule.name;
                    offline = rule.source == Automation::Rule::Source::Disconnect;  // 断开了也要跑
                }
                m_console->appendAutomation(tr("规则「%1」触发：%2").arg(name, line));
                startFlow(flowId, delayMs, line, value, 0, offline);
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
        } else {
            m_console->appendAutomation(tr("未连接设备，已跳过发送：%1").arg(shown), QStringLiteral("warning"));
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
        m_workspace->setFlowPath(path);
    });
    connect(m_runner, &Automation::FlowRunner::transferRequested, this, &MainWindow::startFlowTransfer);
    connect(m_runner, &Automation::FlowRunner::runningChanged, this, [this](bool running) {
        if (!running && m_transfer && m_transferFromFlow)
            m_transfer->cancel();  // 流程停了(手动停止、断开)：它发起的传输也取消
        m_ruleEngine->setBusy(running);  // 有流程在跑，规则先不启动新的
        m_suppressedRules.clear();
        if (running) {  // 刚开始时当前位置就是「流程名」，记下来结束时用
            m_runningFlowName = m_runner->currentPath().section(QStringLiteral(" › "), 0, 0);
            m_lastStartedFlowId = m_runner->currentFlowId();
        }
        m_workspace->setRunningFlow(running ? m_runningFlowName : QString());  // 插件控件收
        m_workspace->setRunningFlowId(running ? m_runner->currentFlowId() : QString());  // 按钮、开关控件收
        m_flowPanel->setRunState(running, m_runner->currentPath(), m_runner->currentFlowId());
    });
    connect(m_runner, &Automation::FlowRunner::finished, this,
            [this](Automation::FlowRunner::Result result, const QString &message) {
                const bool ok = result == Automation::FlowRunner::Result::Success;
                QString text = tr("「%1」%2").arg(m_runningFlowName, Automation::FlowRunner::resultText(result));
                if (!message.isEmpty() && !ok)
                    text += tr("：%1").arg(message);
                m_flowPanel->setLastResult(text, ok);
                m_workspace->setFlowResult(m_lastStartedFlowId, text, ok);
                m_flowPanel->setFailedStep(m_runner->lastFailedFlow(), m_runner->lastFailedStep());
                statusBar()->showMessage(tr("流程%1").arg(text), 5000);
            });
    // 配置变了：规则、流程分开换。只是启用 / 停用一条规则时，保留其它规则的 once / 计数状态，正在跑的流程也不受影响
    connect(m_automation, &Automation::AutomationStore::rulesChanged, this, [this] {
        m_ruleEngine->updateRules(m_automation->runtimeRules());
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
    // 换了方案：重置规则状态，并在命令行记一笔，回头看日志知道当时用的是哪套流程
    connect(m_profiles, &Automation::ProfileStore::changed, this, [this] {
        const QString id = m_profiles->at(m_profiles->currentIndex()).id;
        if (!m_currentProfileId.isEmpty() && id != m_currentProfileId) {
            m_ruleEngine->reset();
            m_console->appendAutomation(tr("切换到方案「%1」").arg(m_profiles->currentName()));
        }
        m_currentProfileId = id;
        m_workspace->setProfileName(m_profiles->currentName());
    });
    m_workspace->setProfileName(m_profiles->currentName());
    // 手动点「运行」不延时。这里用 lambda：信号只带一个参数，startFlow 的第二个参数用默认值
    connect(m_flowPanel, &FlowPanel::runRequested, this, [this](const QString &flowId) { startFlow(flowId); });
    connect(m_flowPanel, &FlowPanel::resumeRequested, this, [this](const QString &flowId, int step) {
        startFlow(flowId, 0, QString(), QString(), step);
    });
    m_flowPanel->setMonitorSource([this] { return m_runner->monitorText(); });
    m_workspace->setFlowMonitorSource([this] { return m_runner->monitorText(); });
    connect(m_flowPanel, &FlowPanel::stopRequested, this, [this] { stopActiveFlow(); });
}

// 文件传输、状态栏的回复、侧边栏宽度，命令行 / 指令 / 工作台控件 -> 设备
void MainWindow::connectSending()
{
    // 文件：文件区的「发送」、命令行「文件」菜单里选的 -> 传输；菜单里的「添加文件…」 -> 切到文件标签添加
    connect(m_filePanel, &FilePanel::sendRequested, this, &MainWindow::sendFile);
    connect(m_workspace, &Workspace::remoteFolderOpened, m_filePanel,
            [this](const QString &folder) { m_filePanel->refreshRemoteFolder(folder); });
    connect(m_workspace, &Workspace::fileSaveRequested, m_filePanel, &FilePanel::saveToLocal);
    connect(m_workspace, &Workspace::fileReleaseRequested, m_filePanel, &FilePanel::releaseLocal);
    connect(m_workspace, &Workspace::fileUploadBackRequested, m_filePanel, &FilePanel::uploadToCloud);
    // 文件管理器控件顶上的按钮：添加文件 / 文件夹、关联本机文件夹、在线位置，都交给文件区去做
    connect(m_workspace, &Workspace::fileAddRequested, m_filePanel, &FilePanel::addFile);
    connect(m_workspace, &Workspace::fileAddFolderRequested, m_filePanel, &FilePanel::addLocalFolder);
    connect(m_workspace, &Workspace::fileLinkFolderRequested, m_filePanel, &FilePanel::linkLocalFolder);
    connect(m_workspace, &Workspace::remoteLocationsRequested, m_filePanel, &FilePanel::openRemote);
    // 校验计算器(#12)：文件区、文件管理器右键过来的文件 / 文件夹
    const auto checksumFiles = [this](const QStringList &ids) {
        checksumWindow()->addFileEntries(ids);
        checksumWindow()->showWindow();
    };
    const auto checksumFolder = [this](const QString &folder) {
        checksumWindow()->addFolderEntries(folder);
        checksumWindow()->showWindow();
    };
    connect(m_filePanel, &FilePanel::checksumFilesRequested, this, checksumFiles);
    connect(m_filePanel, &FilePanel::checksumFolderRequested, this, checksumFolder);
    // 工作台文件管理器选中的文件也交给文件区：在线文件先下载再校验
    connect(m_workspace, &Workspace::checksumFilesRequested, m_filePanel, &FilePanel::checksumFiles);
    // 工作台文件管理器的文件夹也交给文件区：在线文件夹先递归读完再校验
    connect(m_workspace, &Workspace::checksumFolderRequested, m_filePanel, &FilePanel::checksumFolder);
    connect(m_workspace, &Workspace::checksumDataRequested, this, [this](const QString &text) {
        checksumWindow()->setData(text);
        checksumWindow()->showWindow();
    });
    // 侧边栏文件区双击视频：放到工作台的视频播放器里(跟文件管理器控件双击一样)
    connect(m_filePanel, &FilePanel::fileActivated, this, [this](const QString &id) {
        const int index = m_files->indexOf(id);
        if (index < 0)
            return;
        const FileEntry &entry = m_files->at(index);
        const QString remoteName = entry.remote.section(QLatin1Char('/'), -1);
        if (!VideoTile::isVideoFileName(entry.fileName()) && !VideoTile::isVideoFileName(entry.name)
            && !VideoTile::isVideoFileName(remoteName))
            return;
        if (!m_workspace->playVideoFile(id))
            statusBar()->showMessage(tr("工作台上没有视频播放器控件，请先添加一个"), 4000);
    });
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
    // 串口助手：普通发送跟手动发送一样；定时发送跟循环发送一样不弹确认，没连接就让它停下
    connect(m_console, &ConsolePanel::manualSendRequested, this, &MainWindow::sendManual);
    connect(m_console, &ConsolePanel::timedSendRequested, this, [this](const QByteArray &data, const QString &shown, bool *ok) {
        *ok = activeSource() != nullptr;
        if (*ok)
            sendBytes(data, shown);
    });
    connect(m_commandPanel, &CommandPanel::sendRequested, this, &MainWindow::sendManual);
    // Modbus 指令、流程「Modbus 读写」步骤的表单列 Modbus 连接「寄存器…」里的点
    QPointer<ModbusPanel> modbusPanel;
    for (auto *panel : std::as_const(m_panels)) {
        if ((modbusPanel = qobject_cast<ModbusPanel *>(panel)))
            break;
    }
    QPointer<RemoteVelixPanel> remotePanel;
    for (auto *panel : std::as_const(m_panels))
        if ((remotePanel = qobject_cast<RemoteVelixPanel *>(panel))) break;
    m_workspace->activeModbusConfig = [this, remotePanel] {
        auto *source = activeSource();
        if (auto *modbus = qobject_cast<ModbusSource *>(source))
            return ModbusConfig(modbus->config());
        if (remotePanel && source == remotePanel->source() && remotePanel->remoteModbusActive())
            return ModbusConfig::fromJson(remotePanel->remoteModbusSettings());
        return ModbusConfig{};
    };
    QPointer<Workspace> workspace = m_workspace;
    const auto useRemote = [workspace, remotePanel] {
        return workspace && workspace->remoteGroupSelected() && remotePanel;
    };
    const auto modbusPoints = [modbusPanel, remotePanel, useRemote] {
        if (useRemote()) return Modbus::pointsFromJson(remotePanel->remoteModbusSettings().value("points").toArray());
        return modbusPanel ? modbusPanel->points() : QList<Modbus::Point>();
    };
    const auto base = [modbusPanel, remotePanel, useRemote] {
        if (useRemote()) return remotePanel->remoteModbusSettings().value("addressBase").toInt();
        return modbusPanel ? modbusPanel->addressBase() : 0;
    };
    if (remotePanel && modbusPanel) {
        connect(m_workspace, &Workspace::workspaceGroupChanged, remotePanel, &RemoteVelixPanel::setRemoteGroup);
        auto syncLocalPresets = [remotePanel, modbusPanel] {
            remotePanel->setLocalModbusPresets(modbusPanel->presetNames(), modbusPanel->activePresetIndex());
        };
        syncLocalPresets();
        connect(modbusPanel, &ModbusPanel::presetsChanged, remotePanel, syncLocalPresets);
        connect(remotePanel, &RemoteVelixPanel::localPresetSelected, modbusPanel, &ModbusPanel::selectPreset);
        connect(remotePanel, &RemoteVelixPanel::localPresetActionRequested, modbusPanel, &ModbusPanel::runPresetAction);
        connect(remotePanel, &RemoteVelixPanel::editRegistersRequested, this,
                [this, remotePanel, modbusPanel, useRemote, modbusPoints, base](bool remote) {
            if (remote != useRemote()) return;
            const int generation = remotePanel->registerGeneration();
            const auto original = remote ? remotePanel->remoteModbusSettings() : modbusPanel->saveSettings();
            auto draft = modbusPoints();
            if (!ModbusPanel::editPointTable(this, draft, base(),
                    remote ? tr("远端 Modbus 点表") : tr("本地 Modbus 点表"))) return;
            if (remote) {
                remotePanel->saveRemotePoints(Modbus::pointsToJson(draft), original, generation);
            } else if (generation == remotePanel->registerGeneration() && !useRemote()
                       && original == modbusPanel->saveSettings()) {
                modbusPanel->setPoints(draft);
            } else {
                statusBar()->showMessage(tr("连接或工作台已变化，本地点表未保存"), 4000);
            }
        });
    }
    m_commandPanel->setModbusPoints(modbusPoints, base);
    StepDialog::setModbusPoints(modbusPoints, base);
    if (modbusPanel) {
        connect(modbusPanel, &ModbusPanel::pointsEdited, this, [this] {
            QSettings().setValue("connection/panels", QJsonDocument(panelSettings()).toJson(QJsonDocument::Compact));
        });
        connect(modbusPanel, &ModbusPanel::addressBaseChanged, m_commandPanel, &CommandPanel::rebaseModbusCommands);
        connect(modbusPanel, &ModbusPanel::addressBaseChanged, this, [this, modbusPanel] {
            if (modbusPanel && m_lastOpened == modbusPanel->source() && m_lastLayout == modbusPanel->channelLayout())
                m_store->setAddressLabels(modbusPanel->addressLabels(), modbusPanel->generatedNames());
        });
    }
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
        if (DataSource *source = activeSource()) {
            const auto written = source->write(bytes);
            if (written > 0)
                m_console->countSent(written);
            if (written == bytes.size()) {
                const auto lines = ControlFeedback::terminalLines(m_terminalLine, bytes);
                const auto *modbus = qobject_cast<ModbusSource *>(source);
                for (const auto &line : lines)
                    emit m_workspace->manualCommandSent(line, modbus ? &modbus->config() : nullptr);
            } else {
                m_terminalLine.clear();
            }
        } else {
            m_console->showTerminalNotice(tr("未连接设备"));
        }
    });
    connect(m_workspace, &Workspace::commandRequested, this, &MainWindow::sendToDevice);
    connect(m_workspace, &Workspace::flowRequested, this,
            [this](const QString &id) { startFlow(id); });
    connect(m_workspace, &Workspace::flowStopByIdRequested, this, &MainWindow::stopActiveFlow);
    connect(m_workspace, &Workspace::flowStopRequested, this, [this] { stopActiveFlow(); });
    connect(m_workspace, &Workspace::pluginMessage, this, [this](const QString &text, bool error) {
        statusBar()->showMessage(text, error ? 8000 : 4000);
        if (error)
            m_console->appendAutomation(text, QStringLiteral("error"));
    });
    connect(m_workspace, &Workspace::pluginLog, this, [this](const QString &tile, const QString &text) {
        qInfo().noquote() << tr("插件控件「%1」：%2").arg(tile, text);
        m_console->appendInfo(tr("「%1」%2").arg(tile, text));
    });
}

bool MainWindow::flowRunning() const
{
#ifdef __EMSCRIPTEN__
    if (m_web) return m_webRunner.value("running").toBool();
#endif
    return m_runner->isRunning();
}

void MainWindow::stopActiveFlow(const QString &id)
{
#ifdef __EMSCRIPTEN__
    if (m_web) {
        if (id.isEmpty() || m_webRunner.value("flowId").toString() == id)
            webTool("control_automation", {{"action", "stop_flow"}});
        return;
    }
#endif
    if (m_runner->isRunning() && (id.isEmpty() || m_runner->currentFlowId() == id))
        m_runner->stop();
}
