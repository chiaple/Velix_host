// MainWindow 将 AI 工具接到现有界面和业务操作，保持 velixcore 无界面依赖
#include "ui/mainwindow.h"
#include "ui/connection/modbuspanel.h"
#include "ui/connection/serialpanel.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>
#include <QUuid>
#include <memory>

#include "data/userdirectory.h"
#ifdef __EMSCRIPTEN__
#include <QApplication>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QInputDialog>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <emscripten.h>
#include <emscripten/val.h>
#include "comm/remotevelixsource.h"
#include "comm/remoteaccess.h"
#include "ui/connection/remotevelixpanel.h"
#endif

#include "ai/agenttools.h"
#include "automation/automationstore.h"
#include "automation/flowrunner.h"
#include "automation/profilestore.h"
#include "comm/csvsource.h"
#include "comm/customprotocolstore.h"
#include "comm/modbussource.h"
#include "comm/datasource.h"
#include "comm/filetransfer.h"
#include "comm/recording.h"
#include "comm/recordingframes.h"
#include "comm/replaysource.h"
#include "comm/serverbridge.h"
#include "comm/streamdecoder.h"
#include "data/channelsender.h"
#include "data/channelstore.h"
#include "data/commandloop.h"
#include "data/commandstore.h"
#include "data/configbundle.h"
#include "data/csvexport.h"
#include "data/filestore.h"
#include "data/framelog.h"
#include "data/functionmanager.h"
#include "data/language.h"
#include "data/mdfexport.h"
#include "data/safeconfigfile.h"
#include "data/timewindow.h"
#include "ui/commandpanel.h"
#include "ui/connection/connectionpanel.h"
#include "ui/consolepanel.h"
#include "ui/filepanel.h"
#include "ui/helptext.h"
#include "ui/pluginmanager.h"
#include "ui/shortcuts.h"
#include "ui/sidebar.h"
#include "ui/smoothing.h"
#include "ui/theme.h"
#include "ui/workspace.h"

namespace {

void mergeJsonObject(QJsonObject &dst, const QJsonObject &patch)
{
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.value().isObject() && dst.value(it.key()).isObject()) {
            QJsonObject nested = dst.value(it.key()).toObject();
            mergeJsonObject(nested, it.value().toObject());
            dst.insert(it.key(), nested);
        } else {
            dst.insert(it.key(), it.value());
        }
    }
}

int resolveTileIndex(const QJsonObject &layout, int pageIdx, const QJsonValue &tileVal, QString *error)
{
    const QJsonArray pages = layout.value(QStringLiteral("pages")).toArray();
    if (pageIdx < 0 || pageIdx >= pages.size()) {
        if (error) *error = QObject::tr("工作台页面序号无效");
        return -1;
    }
    const QJsonArray tiles = pages.at(pageIdx).toObject().value(QStringLiteral("tiles")).toArray();
    if (tileVal.isDouble()) {
        const int idx = tileVal.toInt(-1);
        if (idx >= 0 && idx < tiles.size())
            return idx;
    }
    const QString s = tileVal.toString().trimmed();
    bool ok = false;
    const int idx = s.toInt(&ok);
    if (ok && idx >= 0 && idx < tiles.size())
        return idx;
    for (int i = 0; i < tiles.size(); ++i) {
        if (tiles.at(i).toObject().value(QStringLiteral("title")).toString().compare(s, Qt::CaseInsensitive) == 0)
            return i;
    }
    for (int i = 0; i < tiles.size(); ++i) {
        if (tiles.at(i).toObject().value(QStringLiteral("title")).toString().contains(s, Qt::CaseInsensitive))
            return i;
    }
    if (error) *error = QObject::tr("找不到工作台控件「%1」").arg(s);
    return -1;
}

QList<ConfigBundle::Part> parseConfigParts(const QJsonArray &arr)
{
    if (arr.isEmpty())
        return ConfigBundle::allParts();
    QList<ConfigBundle::Part> out;
    for (const QJsonValue &v : arr) {
        const QString k = v.toString().trimmed().toLower();
        for (ConfigBundle::Part p : ConfigBundle::allParts()) {
            if (ConfigBundle::key(p).compare(k, Qt::CaseInsensitive) == 0 && !out.contains(p))
                out.append(p);
        }
    }
    return out;
}

} // namespace

bool MainWindow::startRecordingTo(const QString &path, QString *error)
{
    if (m_recorder->isRecording()) {
        if (error) *error = tr("正在录制到 %1").arg(m_recorder->path());
        return false;
    }
    QString target = path.trimmed();
    if (target.isEmpty()) {
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
        target = QDir(UserDirectory::defaultExportsDir()).filePath(
            QCoreApplication::translate("MainWindow", "Velix 录制 %1.vxrec").arg(stamp));
    } else if (!target.endsWith(QLatin1String(".vxrec"), Qt::CaseInsensitive)) {
        target += QStringLiteral(".vxrec");
    }
    QDir().mkpath(QFileInfo(target).absolutePath());

    QJsonObject metadata;
    metadata.insert(QStringLiteral("virtualTimeOrigin"), m_functions->currentTime());
    metadata.insert(QStringLiteral("functions"), m_functions->functions());
    metadata.insert(QStringLiteral("frameIntervalUs"), m_workspace->timeWindow()->frameIntervalUs());
    QJsonArray channelMeta;
    for (int c = 0; c < m_store->actualChannelCount(); ++c) {
        const auto &channel = m_store->channel(m_store->actualChannelIndex(c));
        channelMeta.append(QJsonObject{{QStringLiteral("name"), channel.deviceName},
                                       {QStringLiteral("unit"), channel.deviceUnit}});
    }
    metadata.insert(QStringLiteral("channelMeta"), channelMeta);
    const QString key = m_protocolBox ? m_protocolBox->currentData().toString() : QString();
    QJsonObject custom;
    if (const CustomProtocolDefinition *definition = protocolDefinition(key))
        custom = definition->toJson();
    const QJsonObject protocol = RecordingFrames::protocolMetadata(key, custom);
    for (auto it = protocol.begin(); it != protocol.end(); ++it)
        metadata.insert(it.key(), it.value());

    if (!m_recorder->start(target, metadata, error))
        return false;

    m_lastRecordedEvent.clear();
    m_lastRecordedEventMs = -1000;
    m_console->appendInfo(tr("开始录制到 %1").arg(target));
    if (QSettings().value(QStringLiteral("data/recordCsv"), false).toBool()) {
        const QFileInfo info(target);
        const QString csvPath = info.dir().filePath(info.completeBaseName() + QStringLiteral(".csv"));
        QString csvError;
        if (m_csvStream.start(csvPath, *m_store, &csvError)) {
            if (!m_csvTimer) {
                m_csvTimer = new QTimer(this);
                connect(m_csvTimer, &QTimer::timeout, this, &MainWindow::flushCsvStream);
            }
            m_csvTimer->start(200);
            m_console->appendInfo(tr("同时把通道数据写进 %1").arg(csvPath));
        }
    }
    updateRecordButton();
    return true;
}

bool MainWindow::stopRecordingSession(QString *summary, QString *error)
{
    if (!m_recorder->isRecording()) {
        if (error) *error = tr("当前没有在录制");
        return false;
    }
    m_recorder->stop();
    const QString recSummary = tr("录制结束，存在 %1(%L2 字节)").arg(m_recorder->path()).arg(m_recorder->bytesRecorded());
    m_console->appendInfo(recSummary);
    if (m_csvStream.isActive()) {
        m_csvTimer->stop();
        waitForFunctions(tr("停止录制"));
        m_csvStream.stop(*m_store, m_workspace->timeWindow()->frameIntervalUs());
        m_console->appendInfo(tr("CSV 存在 %1(%L2 行)").arg(m_csvStream.path()).arg(m_csvStream.rowsWritten()));
    }
    updateRecordButton();
    if (summary) *summary = recSummary;
    return true;
}

bool MainWindow::addRecordingMarkerText(const QString &text, QString *error)
{
    if (!m_recorder->isRecording()) {
        if (error) *error = tr("请先开始录制");
        return false;
    }
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        if (error) *error = tr("标记内容不能为空");
        return false;
    }
    if (!m_recorder->addMarker(trimmed, QStringLiteral("manual"), error))
        return false;
    updateRecordButton();
    statusBar()->showMessage(tr("已标记：%1").arg(trimmed), 3000);
    return true;
}

bool MainWindow::exportCsvTo(const QString &path, const QList<int> &channels, qint64 firstFrame, qint64 lastFrame,
                             QString *summary, QString *error)
{
    if (m_store->bufferedFrames() == 0) {
        if (error) *error = tr("当前缓冲区没有可导出的数据");
        return false;
    }
    QString target = path.trimmed();
    if (target.isEmpty()) {
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
        target = QDir(UserDirectory::defaultExportsDir()).filePath(
            QCoreApplication::translate("MainWindow", "Velix 数据 %1.csv").arg(stamp));
    }
    const bool mdf = target.endsWith(QLatin1String(".mf4"), Qt::CaseInsensitive);
    if (!mdf && !target.endsWith(QLatin1String(".csv"), Qt::CaseInsensitive))
        target += QStringLiteral(".csv");
    QDir().mkpath(QFileInfo(target).absolutePath());

    QList<int> cols = channels;
    if (cols.isEmpty()) {
        for (int i = 0; i < m_store->count(); ++i)
            cols.append(i);
    }
    const CsvExport::Range allRange = CsvExport::bufferedRange(*m_store);
    const CsvExport::Range req{firstFrame >= 0 ? firstFrame : allRange.first,
                               lastFrame >= 0 ? lastFrame : allRange.last};
    waitForFunctions(tr("导出数据"));
    const CsvExport::Range range = CsvExport::clampToBuffer(*m_store, req);

    QSaveFile file(target);
    QString err;
    if (!file.open(QIODevice::WriteOnly)) {
        err = file.errorString();
    } else if (mdf) {
        const TimeWindow *window = m_workspace->timeWindow();
        auto timeFn = [window](qint64 frame) {
            return window->hasFrameInterval() ? window->timeOfFrame(double(frame)) : double(frame);
        };
        if (!MdfExport::write(*m_store, cols, range, &file, &err, timeFn) || !file.commit())
            err = err.isEmpty() ? file.errorString() : err;
    } else if (!CsvExport::write(*m_store, cols, range, &file, &err, m_workspace->timeWindow()->frameIntervalUs())
               || !file.commit()) {
        err = err.isEmpty() ? file.errorString() : err;
    }
    if (!err.isEmpty()) {
        if (error) *error = err;
        return false;
    }
    const QString msg = tr("已导出 %1 帧 × %2 个通道到 %3").arg(range.count()).arg(cols.size()).arg(target);
    m_console->appendInfo(msg);
    if (summary) *summary = msg;
    return true;
}

void MainWindow::sendFileNonInteractive(const QString &fileIdOrKey, const QString &protocol,
                                        std::function<void(const QString &)> done)
{
    QString error;
    int index = m_files->indexOf(fileIdOrKey);
    if (index < 0)
        index = m_files->find(fileIdOrKey, FileStore::Match::Any, &error);
    if (index < 0) {
        done(error.isEmpty() ? tr("找不到文件「%1」").arg(fileIdOrKey) : error);
        return;
    }
    const FileEntry file = m_files->at(index);
    TransferOptions options;
    const QJsonObject last = QJsonDocument::fromJson(
        QSettings().value(QStringLiteral("transfer/lastManual")).toByteArray()).object();
    if (!last.isEmpty())
        TransferOptions::fromJson(last, options, nullptr);
    else if (file.hasLegacyOptions)
        options = file.legacyOptions;
    if (!protocol.trimmed().isEmpty()) {
        TransferOptions::Protocol proto;
        if (!TransferOptions::protocolFromName(protocol.trimmed().toLower(), &proto)) {
            done(tr("未知传输协议：%1").arg(protocol));
            return;
        }
        options.protocol = proto;
    }
    const QString label = tr("%1 · %2").arg(file.name, options.describe());
    const bool needsDevice = options.protocol != TransferOptions::Protocol::Programmer;
    const QPointer<DataSource> source = activeSource();
    if ((needsDevice && !source) || m_transfer) {
        done(m_transfer ? tr("「%1」尚未传输完成").arg(m_transferLabel) : tr("未连接"));
        return;
    }

    // 下载期间断开再接上(即使仍是同一个 DataSource)，原来的发送请求也不能继续。
    const auto disconnected = std::make_shared<bool>(false);
    const auto watch = needsDevice ? connect(source, &DataSource::closed, this, [disconnected] { *disconnected = true; })
                                   : QMetaObject::Connection{};
    const auto send = [this, file, options, label, needsDevice, source, watch, disconnected, done](const QString &downloadError) {
        const auto connectionChanged = [&] { return needsDevice && (*disconnected || !source || activeSource() != source); };
        QString error = downloadError;
        if (error.isEmpty() && connectionChanged())
            error = tr("设备连接已变化，未发送文件");
        const int at = m_files->indexOf(file.id);
        if (error.isEmpty() && (at < 0 || m_files->at(at).remote != file.remote))
            error = tr("文件区中的文件已变化，未发送文件");
        if (error.isEmpty()) {
            const FileEntry ready = m_files->at(at);
            if (!confirmManualSend(label)) {
                error = tr("用户取消了文件发送");
            } else if (connectionChanged()) {
                error = tr("设备连接已变化，未发送文件");
            } else {
                QByteArray data;
                if (ready.read(&data, &error) && !startTransfer(data, ready.fileName(), options, label, false, &error)
                    && error.isEmpty())
                    error = tr("无法启动文件传输");
            }
        }
        disconnect(watch);
        done(error);
    };

    if (!file.remote.isEmpty() && !QFileInfo(file.path).isFile()) {
        m_filePanel->saveOnlineFile(file.id, send);
        return;
    }
    send(QString());
}

bool MainWindow::exportConfigTo(const QString &path, const QList<ConfigBundle::Part> &parts, QString *error)
{
    if (parts.isEmpty()) {
        if (error) *error = tr("配置文件中没有指定的部分");
        return false;
    }
    QString target = path.trimmed();
    if (target.isEmpty())
        target = QDir(UserDirectory::defaultExportsDir()).filePath(
            QCoreApplication::translate("MainWindow", "Velix 配置.velix"));
    else if (!target.endsWith(QLatin1String(".velix"), Qt::CaseInsensitive))
        target += QStringLiteral(".velix");
    QDir().mkpath(QFileInfo(target).absolutePath());

    const QJsonObject data = ConfigBundle::makeFile(collectConfig(parts));
    if (!SafeConfigFile::write(target, data, error, false))
        return false;
    m_console->appendInfo(tr("配置已导出到 %1").arg(target));
    return true;
}

bool MainWindow::importConfigNonInteractive(const QString &path, const QList<ConfigBundle::Part> &requested, QString *error)
{
    QFile file(path.trimmed());
    QJsonParseError parseError;
    const QJsonDocument doc = file.open(QIODevice::ReadOnly)
                                  ? QJsonDocument::fromJson(file.readAll(), &parseError)
                                  : QJsonDocument();
    QString err = file.isOpen() ? parseError.errorString() : file.errorString();
    file.close();
    const QJsonObject parts = doc.isObject() ? ConfigBundle::parts(doc.object(), &err) : QJsonObject();
    if (parts.isEmpty()) {
        if (error) *error = err.isEmpty() ? tr("无法读取配置文件") : err;
        return false;
    }
    QList<ConfigBundle::Part> toApply;
    for (ConfigBundle::Part p : requested) {
        if (parts.contains(ConfigBundle::key(p)))
            toApply.append(p);
    }
    if (toApply.isEmpty()) {
        if (error) *error = tr("配置文件中没有指定的部分");
        return false;
    }
    const QString backupPath = layoutFilePath() + QStringLiteral(".before-import.velix");
    QDir().mkpath(QFileInfo(backupPath).absolutePath());
    if (!SafeConfigFile::write(backupPath, ConfigBundle::makeFile(collectConfig(ConfigBundle::allParts())),
                               error, false))
        return false;
    applyConfig(ConfigBundle::withoutSecrets(parts), toApply);
    saveState();
    m_console->appendInfo(tr("已从 %1 导入配置").arg(path));
    return true;
}

Ai::ToolHost MainWindow::makeAgentHost()
{
    Ai::ToolHost host;
    host.automation = m_automation;
    host.profiles = m_profiles;
    host.commands = m_commands;
    host.commandLoop = m_commandPanel ? m_commandPanel->loop() : nullptr;
    host.files = m_files;
    host.channels = m_store;
    host.functions = m_functions;
    host.protocols = m_customProtocols;
    host.channelProfiles = m_workspace ? m_workspace->channelProfiles() : nullptr;
    host.timeWindow = m_workspace ? m_workspace->timeWindow() : nullptr;
    host.frameLog = m_frameLog;

    host.readChannels = [this]() {
        QList<QPair<QString, double>> list;
        if (!m_store)
            return list;
        list.reserve(m_store->count());
        for (int i = 0; i < m_store->count(); ++i) {
            const auto &ch = m_store->channel(i);
            list.append({ch.name, double(m_store->latestValue(i))});
        }
        return list;
    };

    host.readRecentTerminal = [this](int maxLines) {
        if (maxLines <= 0 || m_recentTerminalLines.isEmpty())
            return QStringList{};
        const int start = qMax(0, int(m_recentTerminalLines.size()) - maxLines);
        return m_recentTerminalLines.mid(start);
    };

    host.readAppState = [this]() {
        DataSource *active = activeSource();
        DataSource *connecting = active ? nullptr : connectingSource();
        QJsonArray connKinds;
        QJsonObject connPanels;
        for (ConnectionPanel *panel : std::as_const(m_panels)) {
            connKinds.append(QJsonObject{{QStringLiteral("kind"), panel->key()},
                                         {QStringLiteral("title"), panel->title()}});
            connPanels.insert(panel->key(), panel->saveSettings());
        }
        // 快照频率远高于串口热插拔频率，避免每帧枚举硬件。
        if (!m_portScan.isValid() || m_portScan.elapsed() >= 2000) {
            m_serialPorts = SerialPanel::availablePorts();
            m_portScan.start();
        }
        connPanels.insert("serverBridge", m_bridge ? m_bridge->config().toJson() : QJsonObject{});
        connPanels = ConfigBundle::withoutSecrets({{"connection", QJsonObject{{"panels", connPanels}}}})
                         .value("connection").toObject().value("panels").toObject();
        const auto bridgeSettings = connPanels.take("serverBridge").toObject();
        // WebSocket 的摘要、连接描述和状态栏也包含 URL，同样不能泄露口令和查询参数。
        const bool ws = currentPanel()->key() == "websocket";
        const auto brief = ws ? connPanels.value("websocket").toObject().value("url").toString()
                              : currentPanel()->brief();
        const auto *endpoint = active ? active : connecting;
        const auto description = !endpoint ? QString() : ws ? "WebSocket " + brief : endpoint->description();
        QJsonArray protos;
        if (m_protocolBox) {
            for (int i = 0; i < m_protocolBox->count(); ++i) {
                protos.append(QJsonObject{{QStringLiteral("key"), m_protocolBox->itemData(i).toString()},
                                          {QStringLiteral("label"), m_protocolBox->itemText(i)}});
            }
        }
        const QStringList tabIds = {QStringLiteral("channels"), QStringLiteral("commands"),
                                    QStringLiteral("automation"), QStringLiteral("files"), QStringLiteral("ai")};
        QJsonObject modbusStats;
        for (ConnectionPanel *panel : std::as_const(m_panels)) {
            if (auto *modbus = qobject_cast<ModbusPanel *>(panel)) {
                if (auto *ms = qobject_cast<ModbusSource *>(modbus->source())) {
                    const auto st = ms->statistics();
                    modbusStats = QJsonObject{
                        {QStringLiteral("tx"), qint64(st.tx)},
                        {QStringLiteral("rx"), qint64(st.rx)},
                        {QStringLiteral("broadcasts"), qint64(st.broadcasts)},
                        {QStringLiteral("exceptions"), qint64(st.exceptions)},
                        {QStringLiteral("timeouts"), qint64(st.timeouts)},
                        {QStringLiteral("txBytes"), qint64(st.txBytes)},
                        {QStringLiteral("rxBytes"), qint64(st.rxBytes)},
                        {QStringLiteral("successPercent"), st.successPercent()},
                        {QStringLiteral("averageResponseMs"), st.averageResponseMs()},
                        {QStringLiteral("maxResponseMs"), st.maxResponseMs},
                    };
                }
                break;
            }
        }
        QJsonObject state{
            {QStringLiteral("connection"), QJsonObject{
                {QStringLiteral("status"), active ? QStringLiteral("connected")
                                                  : (connecting ? QStringLiteral("connecting") : QStringLiteral("disconnected"))},
                {QStringLiteral("currentKind"), currentPanel() ? currentPanel()->key() : QString()},
                {QStringLiteral("description"), description},
                {"session", QString::number(m_deviceSession)},
                {"serialPorts", m_serialPorts},
                {"brief", brief},
                {QStringLiteral("availableKinds"), connKinds},
                {QStringLiteral("panelSettings"), connPanels},
            }},
            {QStringLiteral("protocol"), QJsonObject{
                {QStringLiteral("current"), m_protocolBox ? m_protocolBox->currentData().toString() : QString()},
                {QStringLiteral("available"), protos},
            }},
            {QStringLiteral("recording"), QJsonObject{
                {QStringLiteral("active"), m_recorder ? m_recorder->isRecording() : false},
                {QStringLiteral("path"), m_recorder ? m_recorder->path() : QString()},
                {QStringLiteral("elapsedMs"), m_recorder ? m_recorder->elapsedMs() : 0},
                {QStringLiteral("bytes"), m_recorder ? m_recorder->bytesRecorded() : 0},
            }},
            {QStringLiteral("transfer"), QJsonObject{
                {QStringLiteral("active"), m_transfer != nullptr},
                {QStringLiteral("label"), m_transferLabel},
            }},
            {QStringLiteral("flowRunner"), QJsonObject{
                {QStringLiteral("running"), m_runner ? m_runner->isRunning() : false},
                {QStringLiteral("flowId"), m_runner ? m_runner->currentFlowId() : QString()},
                {QStringLiteral("path"), m_runner ? m_runner->currentPath() : QString()},
                {QStringLiteral("monitor"), m_runner ? m_runner->monitorText() : QString()},
            }},
            {QStringLiteral("sidebar"), QJsonObject{
                {QStringLiteral("collapsed"), m_sidebar ? m_sidebar->isCollapsed() : false},
                {QStringLiteral("tabIndex"), m_sidebar ? m_sidebar->currentTab() : 0},
                {QStringLiteral("tab"), m_sidebar ? tabIds.value(m_sidebar->currentTab()) : QString()},
            }},
            {QStringLiteral("workspace"), QJsonObject{
                {QStringLiteral("collapsed"), m_workspace ? m_workspace->isCollapsed() : false},
                {QStringLiteral("presenting"), m_workspace ? m_workspace->isPresenting() : false},
                {QStringLiteral("layoutLocked"), m_workspace ? m_workspace->isLayoutLocked() : false},
                {QStringLiteral("currentPage"), m_workspace ? m_workspace->currentPageIndex() : 0},
                {QStringLiteral("pageCount"), m_workspace ? m_workspace->pageCount() : 0},
            }},
            {QStringLiteral("terminal"), QJsonObject{
                {QStringLiteral("terminalMode"), m_console ? m_console->terminalMode() : false},
                {QStringLiteral("hexMode"), m_console ? m_console->hexMode() : false},
                {QStringLiteral("quietMs"), m_console ? m_console->quietMs() : 0},
                {QStringLiteral("idleFlushMs"), m_console ? m_console->idleFlushMs() : 0},
            }},

            {"deviceStatsText", m_statsLabel->text()},
            {QStringLiteral("modbusStatistics"), modbusStats},
            {QStringLiteral("theme"), Theme::settings().toJson()},
            {QStringLiteral("bufferCapacity"), m_store ? qint64(m_store->capacity()) : 0},
            {QStringLiteral("helpTextShown"), HelpText::shown()},
            {QStringLiteral("serverBridge"), bridgeSettings},
        };
        if (!ws) state.insert("deviceStateText", m_stateLabel->text());
        return state;
    };

    host.readWorkspaceLayout = [this]() {
        return m_workspace ? m_workspace->inspectLayout() : QJsonObject{};
    };

    host.readConfigBundle = [this]() {
        const QList<ConfigBundle::Part> parts = {
            ConfigBundle::Part::Appearance,
            ConfigBundle::Part::Workspace,
            ConfigBundle::Part::PageTemplates,
            ConfigBundle::Part::Channels,
            ConfigBundle::Part::Functions,
            ConfigBundle::Part::Commands,
            ConfigBundle::Part::Flows,
            ConfigBundle::Part::Console,
        };
        return ConfigBundle::makeFile(ConfigBundle::withoutSecrets(collectConfig(parts)));
    };

    host.sendToDevice = [this](const Command &cmd, QString *error) {
        if (!activeSource()) {
            if (error) *error = tr("未连接设备，无法发送指令");
            return false;
        }
        const bool isHex = cmd.format == Command::Format::Hex;
        bool ok = false;
        const QByteArray bytes = cmd.payload(&ok);
        if (!ok || bytes.isEmpty()) {
            if (error) *error = isHex ? tr("十六进制格式无效") : tr("指令内容为空");
            return false;
        }
        QByteArray body = bytes;
        while (!isHex && (body.endsWith('\n') || body.endsWith('\r')))
            body.chop(1);
        const QString shown = isHex ? QString::fromLatin1(bytes.toHex(' ').toUpper()) : Command::escapeForDisplay(body);
        if (!confirmManualSend(shown)) {
            if (error) *error = tr("流程正在运行，用户取消了发送");
            return false;
        }
        if (!sendBytes(bytes, shown)) {
            if (error) *error = tr("指令发送失败");
            return false;
        }
        return true;
    };

    host.isFlowRunning = [this] { return m_runner && m_runner->isRunning(); };

    host.startFlow = [this](const QString &flowId, QString *error) {
        return startFlow(flowId, 0, QString(), QString(), 0, false, error);
    };

    host.startFlowFromStep = [this](const QString &flowId, int fromStep, QString *error) {
        return startFlow(flowId, 0, QString(), QString(), fromStep, false, error);
    };

    host.stopFlow = [this] {
        if (m_runner && m_runner->isRunning())
            m_runner->stop();
    };

    host.controlConnection = [this](const QString &action, const QString &kind, const QJsonObject &settings,
                                    const QString &protocol, QString *error) -> bool {
        auto applyProtocolKey = [&](const QString &key) -> bool {
            if (!m_protocolBox || key.isEmpty())
                return true;
            int idx = m_protocolBox->findData(key);
            if (idx < 0) {
                for (int i = 0; i < m_protocolBox->count(); ++i) {
                    if (m_protocolBox->itemData(i).toString().compare(key, Qt::CaseInsensitive) == 0
                        || m_protocolBox->itemText(i).compare(key, Qt::CaseInsensitive) == 0) {
                        idx = i;
                        break;
                    }
                }
            }
            if (idx < 0) {
                if (error) *error = tr("找不到协议「%1」").arg(key);
                return false;
            }
            m_protocolBox->setCurrentIndex(idx);
            return true;
        };

        auto findPanelIndex = [&](const QString &k) -> int {
            if (!m_connectionBox)
                return -1;
            const int idx = m_connectionBox->findData(k);
            if (idx >= 0)
                return idx;
            for (int i = 0; i < m_panels.size(); ++i) {
                if (m_panels.at(i)->key().compare(k, Qt::CaseInsensitive) == 0
                    || m_panels.at(i)->title().compare(k, Qt::CaseInsensitive) == 0)
                    return i;
            }
            return -1;
        };

        if (action == QLatin1String("disconnect")) {
            if (DataSource *s = activeSource())
                s->close();
            else if (DataSource *c = connectingSource()) {
                c->close();
                updateConnectionState();
            }
            return true;
        }
        if (action == QLatin1String("set_protocol"))
            return applyProtocolKey(protocol);
        if (action == QLatin1String("reset_modbus_stats")) {
            for (ConnectionPanel *panel : std::as_const(m_panels)) {
                if (auto *modbus = qobject_cast<ModbusPanel *>(panel)) {
                    if (auto *ms = qobject_cast<ModbusSource *>(modbus->source())) {
                        ms->resetStatistics();
                        return true;
                    }
                }
            }
            if (error) *error = tr("Modbus 数据源不可用");
            return false;
        }

        // 单独保存测点不能切换服务端当前连接方式。
        if (action == "configure" && kind == "modbus" && protocol.isEmpty()
            && settings.size() == 1 && settings.contains("points")) {
            const auto array = settings.value("points").toArray();
            if (activeSource() || connectingSource() || array.isEmpty() || array.size() > Modbus::kMaxPoints) {
                if (error) *error = tr("请断开设备并检查 Modbus 测点数量");
                return false;
            }
            const auto points = Modbus::pointsFromJson(array);
            for (int i = 0; i < points.size(); ++i) {
                const auto &point = points.at(i);
                if (!array.at(i).isObject() || point.address + point.registers() > 65536
                    || array.at(i).toObject().value("address").toInt(-1) != point.address) {
                    if (error) *error = tr("Modbus 测点地址无效");
                    return false;
                }
            }
            for (auto *panel : std::as_const(m_panels)) {
                if (auto *modbus = qobject_cast<ModbusPanel *>(panel)) {
                    modbus->setPoints(points);
                    return true;
                }
            }
            if (error) *error = tr("Modbus 数据源不可用");
            return false;
        }
        if (action == QLatin1String("configure") || action == QLatin1String("connect")) {
            if (!kind.isEmpty()) {
                const int idx = findPanelIndex(kind);
                if (idx < 0) {
                    if (error) *error = tr("未知连接方式「%1」").arg(kind);
                    return false;
                }
                if ((activeSource() || connectingSource()) && idx != m_connectionBox->currentIndex()) {
                    if (action == QLatin1String("connect")) {
                        if (DataSource *s = activeSource()) s->close();
                        if (DataSource *c = connectingSource()) c->close();
                        updateConnectionState();
                    } else {
                        if (error) *error = tr("已连接设备，无法切换连接方式");
                        return false;
                    }
                }
                if (idx != m_connectionBox->currentIndex()) {
                    if (activeSource() || connectingSource()) {
                        if (error) *error = tr("原连接正在关闭，请断开后重新连接");
                        return false;
                    }
                    m_connectionBox->setCurrentIndex(idx);
                }
            }
            ConnectionPanel *panel = currentPanel();
            if (panel && !settings.isEmpty()) {
                QJsonObject merged = panel->saveSettings();
                if (settings.contains("host") && settings.value("host") != merged.value("host"))
                    merged.remove("password");
                mergeJsonObject(merged, settings);
                if (auto *modbus = qobject_cast<ModbusPanel *>(panel); modbus && settings.contains("addressBase")) {
                    const int base = settings.value("addressBase").toInt(-1);
                    if (base != 0 && base != 1) {
                        if (error) *error = tr("寻址方式必须为 0（零基）或 1（一基）");
                        return false;
                    }
                    if (base != modbus->addressBase() && (activeSource() || connectingSource())) {
                        if (error) *error = tr("请先断开连接再切换寻址方式");
                        return false;
                    }
                    modbus->setAddressBase(base); // 和手动切换一样，先换算当前预设指令
                }
                panel->loadSettings(merged);
                updateConnectionChip();
            }
            if (!protocol.isEmpty() && !applyProtocolKey(protocol))
                return false;
            if (action == QLatin1String("connect")) {
                if (activeSource() || connectingSource())
                    return true;
                if (panel && panel->key() == QLatin1String("simulated")
                    && m_protocolBox && protocolDefinition(m_protocolBox->currentData().toString())) {
                    const int autoIdx = m_protocolBox->findData(QStringLiteral("auto"));
                    if (autoIdx >= 0)
                        m_protocolBox->setCurrentIndex(autoIdx);
                }
                if (!panel || !panel->open(error))
                    return false;
                updateConnectionState();
            }
            return true;
        }
        if (error) *error = tr("未知连接操作：%1").arg(action);
        return false;
    };

    host.controlWorkspace = [this](const QString &action, const QJsonObject &args,
                                   QJsonObject *result, QString *error) -> bool {
        if (!m_workspace) {
            if (error) *error = tr("工作台不可用");
            return false;
        }
        const int rawPage = args.contains(QStringLiteral("page")) ? args.value(QStringLiteral("page")).toInt(-1) : -1;
        const int page = (rawPage < 0) ? m_workspace->currentPageIndex() : rawPage;

        if (action == "page.preview_drag")
            return m_workspace->syncRemotePages({{"preview", args.value("preview")}, {"page", args.value("page")}}, error);
        if (action == "page.sync_pages")
            return m_workspace->syncRemotePages({{"layout", args.value("layout")}, {"base", args.value("base")}}, error);
        if (action == "page.select_group")
            return m_workspace->selectWorkspaceGroup(args.value("remote").toBool());
        if (action == QLatin1String("page.add")) {
            if (m_workspace->isLayoutLocked()) {
                if (error) *error = tr("工作台布局已锁定");
                return false;
            }
            m_workspace->addPage(args.value(QStringLiteral("name")).toString());
        } else if (action == QLatin1String("page.add_template")) {
            if (!m_workspace->addPageFromTemplateName(args.value(QStringLiteral("name")).toString(), error))
                return false;
        } else if (action == QLatin1String("page.save_template")) {
            if (!m_workspace->savePageAsTemplate(rawPage, args.value(QStringLiteral("name")).toString(),
                                                 args.value(QStringLiteral("description")).toString(), error))
                return false;
        } else if (action == QLatin1String("page.remove_template")) {
            if (!m_workspace->removeCustomTemplate(args.value(QStringLiteral("name")).toString(), error))
                return false;
        } else if (action == QLatin1String("page.switch")) {
            if (!m_workspace->switchToPage(page)) {
                if (error) *error = tr("页面序号无效");
                return false;
            }
        } else if (action == QLatin1String("page.rename")) {
            if (!m_workspace->renamePageTo(page, args.value(QStringLiteral("name")).toString(), error))
                return false;
        } else if (action == QLatin1String("page.close")) {
            if (!m_workspace->closePageAt(page, error))
                return false;
        } else if (action == QLatin1String("page.set_screen")) {
            if (!m_workspace->setPageScreen(page, args.value(QStringLiteral("screen")).toBool(true), error))
                return false;
        } else if (action == QLatin1String("page.set_locked")) {
            m_workspace->setLayoutLocked(args.value(QStringLiteral("locked")).toBool(false));
        } else if (action == QLatin1String("page.reset_default")) {
            m_workspace->resetToDefault();
        } else if (action == QLatin1String("page.undo")) {
            if (!m_workspace->undoLayout()) {
                if (error) *error = tr("没有可撤销的工作台操作");
                return false;
            }
        } else if (action == QLatin1String("page.redo")) {
            if (!m_workspace->redoLayout()) {
                if (error) *error = tr("没有可重做的工作台操作");
                return false;
            }
        } else if (action == QLatin1String("tile.add")) {
            QRect cells;
            if (args.contains(QStringLiteral("x")) || args.contains(QStringLiteral("y"))
                || args.contains(QStringLiteral("w")) || args.contains(QStringLiteral("h"))) {
                cells = QRect(args.value(QStringLiteral("x")).toInt(0),
                              args.value(QStringLiteral("y")).toInt(0),
                              args.value(QStringLiteral("w")).toInt(0),
                              args.value(QStringLiteral("h")).toInt(0));
            }
            if (!m_workspace->addTileOnPage(page, args.value(QStringLiteral("type")).toString(),
                                            args.value(QStringLiteral("title")).toString(), cells,
                                            args.value(QStringLiteral("settings")).toObject(), error))
                return false;
        } else if (action == QLatin1String("tile.move")) {
            const QJsonObject layout = m_workspace->inspectLayout();
            const int tileIdx = resolveTileIndex(layout, page, args.value(QStringLiteral("tile")), error);
            if (tileIdx < 0)
                return false;
            const QJsonObject cur = layout.value(QStringLiteral("pages")).toArray()
                                        .at(page).toObject().value(QStringLiteral("tiles")).toArray()
                                        .at(tileIdx).toObject();
            const QRect cells(args.contains(QStringLiteral("x")) ? args.value(QStringLiteral("x")).toInt() : cur.value(QStringLiteral("x")).toInt(),
                              args.contains(QStringLiteral("y")) ? args.value(QStringLiteral("y")).toInt() : cur.value(QStringLiteral("y")).toInt(),
                              args.contains(QStringLiteral("w")) ? args.value(QStringLiteral("w")).toInt() : cur.value(QStringLiteral("w")).toInt(),
                              args.contains(QStringLiteral("h")) ? args.value(QStringLiteral("h")).toInt() : cur.value(QStringLiteral("h")).toInt());
            if (!m_workspace->moveTileAt(page, tileIdx, cells, error))
                return false;
        } else if (action == QLatin1String("tile.update")) {
            const QJsonObject layout = m_workspace->inspectLayout();
            const int tileIdx = resolveTileIndex(layout, page, args.value(QStringLiteral("tile")), error);
            if (tileIdx < 0)
                return false;
            if (!m_workspace->updateTileAt(page, tileIdx, args.value(QStringLiteral("title")).toString(),
                                           args.value(QStringLiteral("settings")).toObject(),
                                           args.value(QStringLiteral("merge")).toBool(true), error))
                return false;
        } else if (action == "tile.sync_value") {
            // 发送仍由滑条原有的松手/拖动策略处理。此处只更新桌面显示。
            if (!args.value("value").isDouble() || !m_workspace->syncSliderAt(page, args.value("tile").toInt(-1),
                    args.value("type").toString(), args.value("value").toDouble())) {
                if (error) *error = tr("桌面控件正在编辑或已变化，请重试");
                return false;
            }
            return true;
        } else if (action == QLatin1String("tile.operate")) {
            const QJsonObject layout = m_workspace->inspectLayout();
            const int tileIdx = resolveTileIndex(layout, page, args.value(QStringLiteral("tile")), error);
            if (tileIdx < 0)
                return false;
            if (!activeSource()) {
                if (error) *error = tr("未连接设备，无法发送指令");
                return false;
            }
            if (!m_workspace->operateTileAt(page, tileIdx, args.value(QStringLiteral("value")), error))
                return false;
        } else if (action == QLatin1String("tile.remove")) {
            const QJsonObject layout = m_workspace->inspectLayout();
            const int tileIdx = resolveTileIndex(layout, page, args.value(QStringLiteral("tile")), error);
            if (tileIdx < 0)
                return false;
            if (!m_workspace->removeTileAt(page, tileIdx, error))
                return false;
        } else if (action == QLatin1String("tile.arrange")) {
            const QJsonArray arr = args.value(QStringLiteral("placements")).toArray();
            if (!arr.isEmpty()) {
                const QJsonObject layout = m_workspace->inspectLayout();
                const QJsonArray curTiles = layout.value(QStringLiteral("pages")).toArray()
                                                .at(page).toObject().value(QStringLiteral("tiles")).toArray();
                QList<QPair<int, QRect>> plan;
                for (const QJsonValue &v : arr) {
                    const QJsonObject item = v.toObject();
                    const int idx = resolveTileIndex(layout, page, item.value(QStringLiteral("tile")), error);
                    if (idx < 0)
                        return false;
                    const QJsonObject cur = curTiles.at(idx).toObject();
                    const QRect rect(item.contains(QStringLiteral("x")) ? item.value(QStringLiteral("x")).toInt() : cur.value(QStringLiteral("x")).toInt(),
                                     item.contains(QStringLiteral("y")) ? item.value(QStringLiteral("y")).toInt() : cur.value(QStringLiteral("y")).toInt(),
                                     item.contains(QStringLiteral("w")) ? item.value(QStringLiteral("w")).toInt() : cur.value(QStringLiteral("w")).toInt(),
                                     item.contains(QStringLiteral("h")) ? item.value(QStringLiteral("h")).toInt() : cur.value(QStringLiteral("h")).toInt());
                    plan.append({idx, rect});
                }
                if (!m_workspace->arrangePageTiles(page, plan, error))
                    return false;
            } else {
                const QString preset = args.value(QStringLiteral("preset")).toString(QStringLiteral("grid"));
                if (!m_workspace->arrangePagePreset(page, preset, error))
                    return false;
            }
        } else {
            if (error) *error = tr("未知工作台操作：%1").arg(action);
            return false;
        }

        if (result)
            *result = m_workspace->inspectLayout();
        return true;
    };

    host.refreshProtocols = [this] { refreshProtocolBox(); };

    host.listChannelSendProfiles = [this] { return m_channelSendProfiles; };

    host.manageChannelSend = [this](const QString &action, const QJsonObject &args, QString *error) -> bool {
        const QString profileId = args.value(QStringLiteral("profile_id")).toString(QStringLiteral("default")).trimmed();
        const QString id = profileId.isEmpty() ? QStringLiteral("default") : profileId;
        ChannelSender *sender = channelSenderFor(id);

        if (action == QLatin1String("upsert_profile")) {
            QString createdId = id;
            if (!sender) {
                sender = new ChannelSender(m_store, this);
                sender->setCommandStore(m_commands);
                if (id == QLatin1String("default"))
                    createdId = QUuid::createUuid().toString(QUuid::WithoutBraces);
                m_channelSenders.insert(createdId, sender);
                wireChannelSender(sender);
            }
            ChannelSender::Config cfg = sender->config();
            if (args.contains(QStringLiteral("channel"))) cfg.channelName = args.value(QStringLiteral("channel")).toString();
            if (args.contains(QStringLiteral("format"))) cfg.format = args.value(QStringLiteral("format")).toString();
            if (args.contains(QStringLiteral("interval_ms"))) cfg.intervalMs = qMax(10, args.value(QStringLiteral("interval_ms")).toInt(20));
            if (args.contains(QStringLiteral("command_id"))) cfg.commandId = args.value(QStringLiteral("command_id")).toString();
            if (args.contains(QStringLiteral("mode"))) {
                cfg.mode = args.value(QStringLiteral("mode")).toString().trimmed().toLower() == QLatin1String("follow_data")
                               ? ChannelSender::Config::Mode::FollowData
                               : ChannelSender::Config::Mode::Interval;
            }
            sender->stop();
            sender->setConfig(cfg);
            const QString displayName = args.value(QStringLiteral("name")).toString(cfg.channelName);
            if (createdId != QLatin1String("default"))
                sender->setEchoLabel(displayName);

            bool updated = false;
            for (int i = 0; i < m_channelSendProfiles.size(); ++i) {
                QJsonObject item = m_channelSendProfiles.at(i).toObject();
                if (item.value(QStringLiteral("id")).toString() == createdId) {
                    item.insert(QStringLiteral("name"), displayName);
                    item.insert(QStringLiteral("channel"), cfg.channelName);
                    item.insert(QStringLiteral("format"), cfg.format);
                    item.insert(QStringLiteral("intervalMs"), cfg.intervalMs);
                    item.insert(QStringLiteral("commandId"), cfg.commandId);
                    item.insert(QStringLiteral("mode"), cfg.mode == ChannelSender::Config::Mode::FollowData ? QStringLiteral("follow") : QStringLiteral("interval"));
                    m_channelSendProfiles.replace(i, item);
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                m_channelSendProfiles.append(QJsonObject{
                    {QStringLiteral("id"), createdId},
                    {QStringLiteral("name"), displayName},
                    {QStringLiteral("channel"), cfg.channelName},
                    {QStringLiteral("format"), cfg.format},
                    {QStringLiteral("intervalMs"), cfg.intervalMs},
                    {QStringLiteral("commandId"), cfg.commandId},
                    {QStringLiteral("mode"), cfg.mode == ChannelSender::Config::Mode::FollowData ? QStringLiteral("follow") : QStringLiteral("interval")},
                });
            }
            saveChannelSendProfiles();
            if (createdId == QLatin1String("default")) {
                QSettings settings;
                settings.setValue(QStringLiteral("channelSend/name"), cfg.channelName);
                settings.setValue(QStringLiteral("channelSend/intervalMs"), cfg.intervalMs);
                settings.setValue(QStringLiteral("channelSend/format"), cfg.format);
                settings.setValue(QStringLiteral("channelSend/commandId"), cfg.commandId);
                settings.setValue(QStringLiteral("channelSend/mode"),
                                  cfg.mode == ChannelSender::Config::Mode::FollowData ? QStringLiteral("follow") : QStringLiteral("interval"));
            }
            return true;
        }
        if (!sender) {
            if (error) *error = tr("找不到通道发送配置「%1」").arg(id);
            return false;
        }
        if (action == QLatin1String("remove_profile")) {
            if (id == QLatin1String("default")) {
                if (error) *error = tr("默认发送配置不能删除");
                return false;
            }
            sender->stop();
            sender->removeEchoChannel();
            m_flowSenders.remove(sender);
            sender->deleteLater();
            m_channelSenders.remove(id);
            for (int i = m_channelSendProfiles.size() - 1; i >= 0; --i) {
                if (m_channelSendProfiles.at(i).toObject().value(QStringLiteral("id")).toString() == id)
                    m_channelSendProfiles.removeAt(i);
            }
            saveChannelSendProfiles();
            return true;
        }
        auto physicalSource = [this]() -> DataSource * {
            DataSource *s = activeSource();
            return qobject_cast<CsvSource *>(s) || qobject_cast<ReplaySource *>(s) ? nullptr : s;
        };
        if (action == QLatin1String("stop")) {
            sender->stop();
            m_flowSenders.remove(sender);
            return true;
        }
        if (action == QLatin1String("start")) {
            if (!confirmManualSend(tr("启动通道发送"))) {
                if (error) *error = tr("流程正在运行，用户取消了操作");
                return false;
            }
            if (!sender->start(physicalSource(), error))
                return false;
            m_flowSenders.remove(sender);
            return true;
        }
        if (action == QLatin1String("once")) {
            if (!confirmManualSend(tr("发送一次通道值"))) {
                if (error) *error = tr("流程正在运行，用户取消了操作");
                return false;
            }
            return sender->sendOnce(physicalSource(), error);
        }
        if (error) *error = tr("未知通道发送操作：%1").arg(action);
        return false;
    };

    host.setFrameCapture = [this](bool enable) {
        if (!m_frameLog || enable == m_agentFrameCapture)
            return true;
        m_agentFrameCapture = enable;
        if (enable)
            m_frameLog->acquire();
        else
            m_frameLog->release();
        return true;
    };

    host.startFileAction = [this](const QString &action, const QJsonObject &args, Ai::ToolDone done) {
        if (action == "show_send_dialog") {
            const QString id = args.value("id").toString();
            if (m_files->indexOf(id) < 0) {
                done({false, tr("桌面文件已变化，请刷新后重试")});
                return true;
            }
            QTimer::singleShot(0, this, [this, id] { sendFile(id); });
            done({true, tr("请在桌面端确认文件和传输参数")});
            return true;
        }
        if (action == QLatin1String("send_file")) {
            sendFileNonInteractive(args.value(QStringLiteral("id")).toString(), args.value(QStringLiteral("protocol")).toString(),
                                   [this, done](const QString &error) {
                done({error.isEmpty(), error.isEmpty() ? tr("已启动文件传输，请查看传输进度") : error});
            });
            return true;
        }
        if (action == QLatin1String("refresh_folder")) {
            m_filePanel->refreshRemoteFolder(args.value(QStringLiteral("folder")).toString(), true,
                                             [this, done](const QString &error) {
                done({error.isEmpty(), error.isEmpty() ? tr("已刷新在线文件夹列表") : error});
            });
            return true;
        }
        if (action == QLatin1String("save_to_local")) {
            const QString key = args.value(QStringLiteral("id")).toString();
            QString error;
            const int index = m_files->find(key, FileStore::Match::Any, &error);
            if (index < 0) {
                done({false, error});
            } else {
                const FileEntry entry = m_files->at(index);
                if (entry.remote.isEmpty())
                    done({false, tr("此文件不属于在线位置")});
                else if (QFileInfo(entry.path).isFile())
                    done({true, tr("已有本机副本：%1").arg(entry.path)});
                else
                    m_filePanel->saveOnlineFile(entry.id, [this, done](const QString &error) {
                        done({error.isEmpty(), error.isEmpty() ? tr("在线文件已保存到本机") : error});
                    });
            }
            return true;
        }
        return false;
    };

    host.controlTransferAndRecording = [this](const QString &action, const QJsonObject &args,
                                              QJsonObject *result, QString *error) -> bool {
        if (action == QLatin1String("checksum_folder")) {
            if (!args.value(QStringLiteral("folder")).isString()) {
                if (error) *error = tr("请指定要校验的文件夹");
                return false;
            }
            const QString folder = args.value(QStringLiteral("folder")).toString();
            if (!folder.isEmpty() && !m_files->folders().contains(folder)) {
                if (error) *error = tr("文件区中没有文件夹「%1」").arg(folder);
                return false;
            }
            m_filePanel->checksumFolder(folder);
            if (result) result->insert(QStringLiteral("message"), tr("已请求批量校验，请在校验计算器中查看进度和结果"));
            return true;
        }
        if (action == QLatin1String("cancel_transfer")) {
            if (!m_transfer) {
                if (error) *error = tr("当前没有正在进行的文件传输");
                return false;
            }
            m_transfer->cancel();
            return true;
        }
        if (action == QLatin1String("start_recording"))
            return startRecordingTo(args.value(QStringLiteral("path")).toString(), error);
        if (action == QLatin1String("stop_recording")) {
            QString msg;
            if (!stopRecordingSession(&msg, error))
                return false;
            if (result) result->insert(QStringLiteral("message"), msg);
            return true;
        }
        if (action == QLatin1String("add_marker"))
            return addRecordingMarkerText(args.value(QStringLiteral("text")).toString(), error);
        if (action == QLatin1String("export_csv") || action == QLatin1String("export_mdf")) {
            QList<int> cols;
            for (const QJsonValue &v : args.value(QStringLiteral("channels")).toArray()) {
                if (v.isDouble()) {
                    const int idx = v.toInt(-1);
                    if (idx >= 0 && idx < m_store->count())
                        cols.append(idx);
                } else {
                    const int idx = m_store->findChannel(v.toString());
                    if (idx >= 0)
                        cols.append(idx);
                }
            }
            const qint64 f0 = args.contains(QStringLiteral("first_frame")) ? args.value(QStringLiteral("first_frame")).toInteger(-1) : -1;
            const qint64 f1 = args.contains(QStringLiteral("last_frame")) ? args.value(QStringLiteral("last_frame")).toInteger(-1) : -1;
            QString msg;
            QString path = args.value(QStringLiteral("path")).toString().trimmed();
            if (action == QLatin1String("export_mdf")) {
                if (path.isEmpty())
                    path = QDir::home().filePath(tr("Velix 数据 %1.mf4").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));
                else if (!path.endsWith(QLatin1String(".mf4"), Qt::CaseInsensitive))
                    path += QStringLiteral(".mf4");
            }
            if (!exportCsvTo(path, cols, f0, f1, &msg, error))
                return false;
            if (result) result->insert(QStringLiteral("message"), msg);
            return true;
        }
        if (action == QLatin1String("clear_terminal")) {
            if (m_console)
                m_console->clearLog();
            m_recentTerminalLines.clear();
            return true;
        }
        if (action == QLatin1String("set_terminal_options")) {
            if (!m_console) {
                if (error) *error = tr("终端不可用");
                return false;
            }
            if (args.contains(QStringLiteral("hex_display")))
                m_console->setHexMode(args.value(QStringLiteral("hex_display")).toBool());
            if (args.contains(QStringLiteral("terminal_mode")))
                m_console->setTerminalMode(args.value(QStringLiteral("terminal_mode")).toBool());
            else if (args.contains(QStringLiteral("raw_key_mode")))
                m_console->setTerminalMode(args.value(QStringLiteral("raw_key_mode")).toBool());
            if (args.contains(QStringLiteral("quiet_ms")))
                m_console->setQuietMs(args.value(QStringLiteral("quiet_ms")).toInt());
            if (args.contains(QStringLiteral("idle_flush_ms")))
                m_console->setIdleFlushMs(args.value(QStringLiteral("idle_flush_ms")).toInt());
            return true;
        }
        if (error) *error = tr("未知操作：%1").arg(action);
        return false;
    };

    host.controlUiAndSettings = [this](const QString &action, const QJsonObject &args,
                                       QJsonObject *result, QString *error) -> bool {
        if (action == QLatin1String("set_theme")) {
            QJsonObject json = Theme::settings().toJson();
            if (args.contains(QStringLiteral("mode")))
                json.insert(QStringLiteral("mode"), args.value(QStringLiteral("mode")).toString());
            const QJsonObject patch = args.value(QStringLiteral("settings")).toObject();
            if (!patch.isEmpty())
                mergeJsonObject(json, patch);

            const QJsonObject bgPatch = patch.value(QStringLiteral("background")).toObject();
            const QString topBgImg = args.value(QStringLiteral("background_image")).toString().trimmed();
            if (!topBgImg.isEmpty()) {
                QJsonObject bg = json.value(QStringLiteral("background")).toObject();
                bg.insert(QStringLiteral("image"), topBgImg);
                json.insert(QStringLiteral("background"), bg);
            }

            QJsonObject bg = json.value(QStringLiteral("background")).toObject();
            const QString imgPath = bg.value(QStringLiteral("image")).toString().trimmed();
            const bool requestedImg = !topBgImg.isEmpty() || bgPatch.contains(QStringLiteral("image"));
            if (requestedImg && !imgPath.isEmpty()) {
                if (!QFileInfo::exists(imgPath)) {
                    if (error) *error = tr("找不到背景图片文件：%1").arg(imgPath);
                    return false;
                }
                const QString imported = Theme::importBackgroundImage(imgPath);
                if (!imported.isEmpty())
                    bg.insert(QStringLiteral("image"), imported);
                if (!bgPatch.contains(QStringLiteral("ambient")))
                    bg.insert(QStringLiteral("ambient"), false);
                json.insert(QStringLiteral("background"), bg);
            }

            const Theme::Settings next = Theme::Settings::fromJson(json);
            Theme::setSettings(next, true);
            if (result) {
                *result = QJsonObject{
                    {QStringLiteral("applied"), true},
                    {QStringLiteral("mode"), json.value(QStringLiteral("mode")).toString()},
                    {QStringLiteral("backgroundImage"), next.backgroundImage},
                    {QStringLiteral("ambient"), next.ambientBackground},
                };
            }
            return true;
        }
        if (action == QLatin1String("switch_sidebar_tab")) {
            if (!m_sidebar) {
                if (error) *error = tr("侧边栏不可用");
                return false;
            }
            const QString tab = args.value(QStringLiteral("tab")).toString().trimmed().toLower();
            int idx = -1;
            bool ok = false;
            const int parsed = tab.toInt(&ok);
            if (ok) idx = parsed;
            else if (tab == QLatin1String("channels")) idx = SideBar::ChannelsTab;
            else if (tab == QLatin1String("commands")) idx = SideBar::CommandsTab;
            else if (tab == QLatin1String("automation") || tab == QLatin1String("flows")) idx = SideBar::FlowsTab;
            else if (tab == QLatin1String("files")) idx = SideBar::FilesTab;
            else if (tab == QLatin1String("ai")) idx = SideBar::AiTab;
            if (idx < 0 || idx > SideBar::AiTab) {
                if (error) *error = tr("未知侧边栏标签页：%1").arg(tab);
                return false;
            }
            m_sidebar->setCollapsed(false);
            m_sidebar->setCurrentTab(idx);
            return true;
        }
        if (action == QLatin1String("set_sidebar_collapsed")) {
            if (!m_sidebar)
                return false;
            m_sidebar->setCollapsed(args.value(QStringLiteral("enabled")).toBool(true));
            return true;
        }
        if (action == QLatin1String("set_workspace_collapsed")) {
            if (!m_workspace)
                return false;
            m_workspace->setCollapsed(args.value(QStringLiteral("enabled")).toBool(true));
            return true;
        }
        if (action == QLatin1String("set_presenting")) {
            setPresenting(args.value(QStringLiteral("enabled")).toBool(true));
            return true;
        }
        if (action == QLatin1String("reveal_console")) {
            if (m_workspace)
                m_workspace->revealConsole();
            return true;
        }
        if (action == QLatin1String("set_buffer_frames")) {
            m_store->setCapacity(args.value(QStringLiteral("frames")).toInteger(ChannelStore::kDefaultCapacity));
            QSettings().setValue(QStringLiteral("data/bufferFrames"), qlonglong(m_store->capacity()));
            return true;
        }
        if (action == QLatin1String("set_smoothing")) {
            if (args.contains(QStringLiteral("timeline")))
                Smoothing::setTimeline(args.value(QStringLiteral("timeline")).toBool());
            if (args.contains(QStringLiteral("axis")))
                Smoothing::setAxis(args.value(QStringLiteral("axis")).toBool());
            if (args.contains(QStringLiteral("max_fps")))
                Smoothing::setWaveformMaxFps(args.value(QStringLiteral("max_fps")).toInt());
            return true;
        }
        if (action == QLatin1String("set_help_text")) {
            HelpText::setShown(args.value(QStringLiteral("enabled")).toBool(true));
            return true;
        }
        if (action == QLatin1String("set_server_bridge")) {
            if (!m_bridge)
                return false;
            QJsonObject merged = m_bridge->config().toJson();
            mergeJsonObject(merged, args.value(QStringLiteral("settings")).toObject());
            const ServerBridge::Config cfg = ServerBridge::Config::fromJson(merged);
            cfg.save();
            m_bridge->setConfig(cfg);
            return true;
        }
        if (action == QLatin1String("export_config")) {
            return exportConfigTo(args.value(QStringLiteral("path")).toString(),
                                  parseConfigParts(args.value(QStringLiteral("parts")).toArray()), error);
        }
        if (action == QLatin1String("import_config")) {
            const auto requested = args.value(QStringLiteral("parts")).toArray();
            auto parts = parseConfigParts(requested);
            if (requested.isEmpty())
                parts.removeAll(ConfigBundle::Part::FileArea);
            return importConfigNonInteractive(args.value(QStringLiteral("path")).toString(), parts, error);
        }
        if (action == QLatin1String("check_updates")) {
            checkForUpdates(false);
            if (result) result->insert(QStringLiteral("message"), tr("已发起检查更新"));
            return true;
        }
        if (action == QLatin1String("list_plugins")) {
            QJsonObject out{
                {QStringLiteral("developerMode"), PluginManager::developerMode()},
                {QStringLiteral("disabled"), QJsonArray::fromStringList(PluginManager::disabledPlugins())},
            };
            if (m_plugins) {
                out.insert(QStringLiteral("loaded"), QJsonArray::fromStringList(m_plugins->loaded()));
                out.insert(QStringLiteral("errors"), QJsonArray::fromStringList(m_plugins->errors()));
                out.insert(QStringLiteral("skipped"), QJsonArray::fromStringList(m_plugins->skipped()));
            }
            if (result) *result = out;
            return true;
        }
        if (action == QLatin1String("set_plugin_disabled")) {
            const QString path = args.value(QStringLiteral("path")).toString().trimmed();
            if (path.isEmpty()) {
                if (error) *error = tr("请提供插件路径");
                return false;
            }
            const bool disable = args.value(QStringLiteral("enabled")).toBool(true);
            QStringList disabled = PluginManager::disabledPlugins();
            if (disable && !disabled.contains(path))
                disabled.append(path);
            else if (!disable)
                disabled.removeAll(path);
            PluginManager::setDisabledPlugins(disabled);
            if (result) {
                *result = QJsonObject{
                    {QStringLiteral("disabled"), QJsonArray::fromStringList(disabled)},
                    {QStringLiteral("message"), tr("插件状态已保存，重启软件后生效")},
                };
            }
            return true;
        }
        if (action == QLatin1String("list_shortcuts")) {
            const QHash<QString, QKeySequence> current = Shortcuts::load();
            QJsonArray list;
            for (const Shortcuts::Action &act : Shortcuts::actions()) {
                list.append(QJsonObject{
                    {QStringLiteral("id"), act.id},
                    {QStringLiteral("title"), act.title},
                    {QStringLiteral("key"), current.value(act.id).toString()},
                    {QStringLiteral("defaultKey"), act.defaultKey.toString()},
                });
            }
            if (result) *result = QJsonObject{{QStringLiteral("shortcuts"), list}};
            return true;
        }
        if (action == QLatin1String("set_shortcut")) {
            const QString id = args.value(QStringLiteral("id")).toString().trimmed();
            bool validId = false;
            for (const Shortcuts::Action &act : Shortcuts::actions()) {
                if (act.id == id) { validId = true; break; }
            }
            if (!validId) {
                if (error) *error = tr("未知快捷键 ID：%1").arg(id);
                return false;
            }
            QHash<QString, QKeySequence> current = Shortcuts::load();
            const QString keyText = args.value(QStringLiteral("key")).toString().trimmed();
            current.insert(id, keyText.isEmpty() ? QKeySequence() : QKeySequence(keyText));
            Shortcuts::save(current);
            if (result) *result = QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("key"), current.value(id).toString()}};
            return true;
        }
        if (action == QLatin1String("reset_shortcuts")) {
            QHash<QString, QKeySequence> defaults;
            for (const Shortcuts::Action &act : Shortcuts::actions())
                defaults.insert(act.id, act.defaultKey);
            Shortcuts::save(defaults);
            if (result) *result = QJsonObject{{QStringLiteral("reset"), true}};
            return true;
        }
        if (action == QLatin1String("list_languages")) {
            QJsonArray langs;
            for (const Language::Entry &entry : Language::available()) {
                langs.append(QJsonObject{
                    {QStringLiteral("code"), entry.code},
                    {QStringLiteral("name"), entry.name},
                });
            }
            if (result) {
                *result = QJsonObject{
                    {QStringLiteral("current"), Language::current()},
                    {QStringLiteral("available"), langs},
                };
            }
            return true;
        }
        if (action == QLatin1String("set_language")) {
            const QString code = args.value(QStringLiteral("code")).toString().trimmed();
            bool found = false;
            for (const Language::Entry &entry : Language::available()) {
                if (entry.code == code) { found = true; break; }
            }
            if (!found) {
                if (error) *error = tr("未知语言代码：%1").arg(code);
                return false;
            }
            Language::setCurrent(code);
            if (result) {
                *result = QJsonObject{
                    {QStringLiteral("current"), code},
                    {QStringLiteral("message"), tr("界面语言已保存，重启软件后生效")},
                };
            }
            return true;
        }
        if (error) *error = tr("未知界面或设置操作：%1").arg(action);
        return false;
    };

    return host;
}

#ifdef __EMSCRIPTEN__
namespace {

QString wasmWindowOrigin()
{
    const auto win = emscripten::val::global("window");
    if (win.isUndefined() || win.isNull())
        return {};
    const auto loc = win["location"];
    if (loc.isUndefined() || loc.isNull())
        return {};
    const auto origin = loc["origin"];
    return origin.isString() ? QString::fromStdString(origin.as<std::string>()) : QString();
}

QString wasmReadStoredToken()
{
    const auto storage = emscripten::val::global("window")["localStorage"];
    if (storage.isUndefined() || storage.isNull())
        return {};
    const auto v = storage.call<emscripten::val>("getItem", std::string("velix_direct_token_v1"));
    return v.isString() ? QString::fromStdString(v.as<std::string>()) : QString();
}

void wasmWriteStoredToken(const QString &token)
{
    const auto storage = emscripten::val::global("window")["localStorage"];
    if (storage.isUndefined() || storage.isNull())
        return;
    storage.call<void>("setItem", std::string("velix_direct_token_v1"), token.toStdString());
}

QHash<QPair<int, int>, QRect> extractTileRects(const QJsonObject &layout)
{
    QHash<QPair<int, int>, QRect> out;
    const QJsonArray pages = layout.value(QStringLiteral("pages")).toArray();
    for (int p = 0; p < pages.size(); ++p) {
        const QJsonArray tiles = pages.at(p).toObject().value(QStringLiteral("tiles")).toArray();
        for (int t = 0; t < tiles.size(); ++t) {
            const QJsonObject o = tiles.at(t).toObject();
            out.insert({p, t}, QRect(o.value(QStringLiteral("x")).toInt(),
                                     o.value(QStringLiteral("y")).toInt(),
                                     o.value(QStringLiteral("w")).toInt(),
                                     o.value(QStringLiteral("h")).toInt()));
        }
    }
    return out;
}

} // namespace

void MainWindow::initWasmRemoteMode()
{
    const QString origin = wasmWindowOrigin().trimmed();
    if (!origin.startsWith(QLatin1String("http://")) && !origin.startsWith(QLatin1String("https://")))
        return;

    struct WasmSyncState
    {
        QNetworkAccessManager *nam = nullptr;
        QString origin;
        QString token;
        QString cjkFamily;


        bool applyingFont = false;
        QHash<QPair<int, int>, QRect> lastRects;
        QSet<QPair<int, int>> moving;
        QHash<QPair<int, int>, QJsonObject> editedSliders;
        QSet<QPair<int, int>> sendingSliders;
        bool lockPending = false;
        bool lastLocked = false;
        bool initialLayout = true;
    };

    auto state = std::make_shared<WasmSyncState>();
    state->nam = new QNetworkAccessManager(this);
    state->origin = origin;
    auto win = emscripten::val::global("window");
    const auto path = QString::fromStdString(win["location"]["pathname"].as<std::string>());
    const bool relay = path.startsWith("/d/");
    if (relay) {
        QUrl link(origin);
        link.setPath(path);
        state->origin = link.toString();
        state->token = QString::fromStdString(win["__velixRelayKey"].as<std::string>());
        win.set("__velixRelayKey", std::string());
    } else {
        const auto entered = win["__velixDirectKey"];
        state->token = entered.isString() ? RemoteAccess::directToken(QString::fromStdString(entered.as<std::string>()))
                                          : wasmReadStoredToken();
        win.set("__velixDirectKey", std::string());
    }

    auto applyWasmCjkFont = [this, state](bool repolish) {
        if (state->cjkFamily.isEmpty() || state->applyingFont)
            return;
        state->applyingFont = true;
        const QString &fam = state->cjkFamily;

        QFont appFont = QApplication::font();
        appFont.setFamilies({fam});
        QApplication::setFont(appFont);

        QStringList targets = QFontDatabase::families();
        for (auto sys : {QFontDatabase::GeneralFont, QFontDatabase::FixedFont,
                         QFontDatabase::TitleFont, QFontDatabase::SmallestReadableFont}) {
            const QString sf = QFontDatabase::systemFont(sys).family();
            if (!sf.isEmpty() && !targets.contains(sf))
                targets.append(sf);
        }
        const QStringList extra = {
            QStringLiteral("DejaVu Sans"), QStringLiteral("DejaVu Sans Mono"),
            QStringLiteral("Bitstream Vera Sans"), QStringLiteral("Bitstream Vera Sans Mono"),
            QStringLiteral("JetBrains Mono"), QStringLiteral("SF Mono"),
            QStringLiteral("Menlo"), QStringLiteral("Cascadia Mono"),
            QStringLiteral("Consolas"), QStringLiteral("Courier New"),
            QStringLiteral("Courier"), QStringLiteral("monospace"),
            QStringLiteral("sans-serif"), QStringLiteral("serif"),
        };
        for (const QString &name : extra) {
            if (!targets.contains(name))
                targets.append(name);
        }
        for (const QString &name : targets) {
            if (name == fam)
                continue;
            QFont::removeSubstitutions(name);
            QFont::insertSubstitutions(name, {name, fam});
        }

        // 已经显式 setFont(FixedFont) 的控件（状态栏、时间轴、终端等）必须补上 CJK 回退族
        for (QWidget *w : QApplication::allWidgets()) {
            if (!w || !w->testAttribute(Qt::WA_SetFont))
                continue;
            QFont wf = w->font();
            QStringList fams = wf.families();
            if (fams.isEmpty() && !wf.family().isEmpty())
                fams.append(wf.family());
            if (!fams.contains(fam)) {
                fams.append(fam);
                wf.setFamilies(fams);
                w->setFont(wf);
            }
        }
        if (repolish)
            Theme::repolishTree(this);
        update();
        state->applyingFont = false;
    };

    // 外观同步 / 主题切换 / 字体库变动后重新补齐 CJK 字体回退，防止样式表刷新冲掉中文字体
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [applyWasmCjkFont]() {
        applyWasmCjkFont(false);
    });
    connect(qGuiApp, &QGuiApplication::fontDatabaseChanged, this, [applyWasmCjkFont]() {
        applyWasmCjkFont(false);
    });

    auto installFontBytes = [state, applyWasmCjkFont](const QByteArray &bytes, const char *source) -> bool {
        if (bytes.isEmpty())
            return false;
        const int fontId = QFontDatabase::addApplicationFontFromData(bytes);
        if (fontId < 0) {
            qWarning().noquote() << QStringLiteral("[Velix WASM] 字体注册失败 (%1, %2 bytes)")
                                        .arg(QLatin1String(source))
                                        .arg(bytes.size());
            return false;
        }
        const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
        if (families.isEmpty())
            return false;
        state->cjkFamily = families.first();
        qInfo().noquote() << QStringLiteral("[Velix WASM] 已加载中文字体: %1 (%2, %3 bytes)")
                                 .arg(state->cjkFamily, QLatin1String(source))
                                 .arg(bytes.size());
        applyWasmCjkFont(true);
        return true;
    };

    // 优先直接读取外层 HTML 已预下载到内存的字体字节（零额外请求、避开 Chrome 缓存/XHR 差异），
    // 若未就绪再通过 QNetworkAccessManager 异步拉取 /api/font
    bool fontInstalled = false;
    const int preloadedLen = EM_ASM_INT({
        return (typeof window !== 'undefined' && window.__velixFontBytes instanceof Uint8Array)
                   ? window.__velixFontBytes.byteLength : 0;
    });
    if (preloadedLen > 0) {
        QByteArray bytes(preloadedLen, Qt::Uninitialized);
        EM_ASM({
            HEAPU8.set(window.__velixFontBytes, $0);
            window.__velixFontBytes = null;
        }, bytes.data());
        fontInstalled = installFontBytes(bytes, "preloaded");
    }
    if (!fontInstalled) {
        QUrl fontUrl(state->origin);
        fontUrl.setPath(QStringLiteral("/api/font"));
        QNetworkRequest fontReq(fontUrl);
        fontReq.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        QNetworkReply *fontReply = state->nam->get(fontReq);
        connect(fontReply, &QNetworkReply::finished, this, [fontReply, installFontBytes]() {
            const int status = fontReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray bytes = fontReply->readAll();
            fontReply->deleteLater();
            if (status != 200 || bytes.isEmpty()) {
                qWarning().noquote() << QStringLiteral("[Velix WASM] 拉取 /api/font 失败: HTTP %1, %2 bytes")
                                            .arg(status)
                                            .arg(bytes.size());
                return;
            }
            installFontBytes(bytes, "xhr");
        });
    }

    auto applyBundle = [this, applyWasmCjkFont](const QJsonObject &bundle) {
        QString err;
        const QJsonObject parts = ConfigBundle::parts(bundle, &err);
        if (!parts.isEmpty()) {
            const QList<ConfigBundle::Part> toApply = {
                ConfigBundle::Part::Appearance,
                ConfigBundle::Part::Workspace,
                ConfigBundle::Part::PageTemplates,
                ConfigBundle::Part::Channels,
                // 桌面快照已含计算通道，浏览器不再重复执行计算。
                ConfigBundle::Part::Commands,
                ConfigBundle::Part::Flows,
                ConfigBundle::Part::Console,
            };
            QList<ConfigBundle::Part> present;
            for (auto p : toApply) {
                if (parts.contains(ConfigBundle::key(p)))
                    present.append(p);
            }
            if (!present.isEmpty()) {
                applyConfig(ConfigBundle::withoutSecrets(parts), present);
                applyWasmCjkFont(false);
            }
        }
    };
    auto startRemoteSession = [this, state, relay, applyBundle]() {
        RemoteVelixPanel *remotePanel = nullptr;

        for (int i = 0; i < m_panels.size(); ++i) {
            if (auto *p = qobject_cast<RemoteVelixPanel *>(m_panels.at(i))) {
                remotePanel = p;

                break;
            }
        }
        if (!remotePanel)
            return;

        if (relay) {
            connect(remotePanel->remoteSource(), &RemoteVelixSource::remoteConfigReceived, this,
                    [this, state, applyBundle](const QJsonObject &bundle) {
                applyBundle(bundle);
                if (m_workspace) state->lastRects = extractTileRects(m_workspace->inspectLayout());
            }, Qt::SingleShotConnection);
            connect(remotePanel->remoteSource(), &DataSource::errorOccurred, this,
                    [remotePanel](const QString &message) {
                if (remotePanel->remoteSource()->online()) return;
                const QByteArray utf8 = message.toUtf8();
                EM_ASM({
                    sessionStorage.setItem("velix_relay_error", UTF8ToString($0));
                    window.location.reload();
                }, utf8.constData());
            });
        }
        setupWebControls(remotePanel->remoteSource());
        remotePanel->setEndpoint(state->origin, state->token, 80);
        updateConnectionChip();

        QString err;
        if (remotePanel->open(&err)) {
            updateConnectionState();
            m_console->appendInfo(tr("网页完整版已自动连接到桌面 Velix：%1").arg(state->origin));
        } else if (!err.isEmpty()) {
            m_console->appendInfo(tr("网页版自动连接桌面 Velix 失败：%1").arg(err));
        }

        if (m_workspace)
            state->lastRects = extractTileRects(m_workspace->inspectLayout());

        // 只收集用户输入，同一个控件每轮至多提交最后一次变化。
        connect(m_workspace, &Workspace::sliderEdited, this, [this, state](int page, int tile, const QString &type, double value) {
            if (m_web->writable())
                state->editedSliders.insert({page, tile}, {{"action", "sync_value"}, {"type", type},
                                                         {"page", page}, {"tile", tile}, {"value", value}});
        });

        // 1. 桌面 -> 网页：收到快照后同步桌面端拖拽/缩放变化和布局锁定状态
        connect(remotePanel->remoteSource(), &RemoteVelixSource::snapshotReceived, this, [this, state](const QJsonObject &snap) {
            receiveWebState(snap);
            const auto remoteWs = snap.value("workspace").toObject();
            if (!m_workspace || remoteWs.isEmpty()) return;
            const auto pages = remoteWs.value("pages").toArray();
            for (int p = 0; p < pages.size(); ++p) {
                const auto tiles = pages.at(p).toObject().value("tiles").toArray();
                for (int t = 0; t < tiles.size(); ++t) {
                    const auto item = tiles.at(t).toObject();
                    const auto type = item.value("type").toString();
                    if (type != "slider" && type != "knob") continue;
                    const auto key = qMakePair(p, t);
                    if (state->sendingSliders.contains(key)) continue;
                    const auto patch = state->editedSliders.take(key);
                    if (m_web->writable() && patch.value("type").toString() == type) {
                        state->sendingSliders.insert(key);
                        webTool("manage_workspace_tile", patch, [state, key] { state->sendingSliders.remove(key); });
                    } else {
                        const auto value = item.value("settings").toObject().value("value");
                        if (value.isDouble()) m_workspace->syncSliderAt(p, t, type, value.toDouble());
                    }
                }
            }
            if (QApplication::mouseButtons() != Qt::NoButton) return;
            const bool locked = remoteWs.value("layoutLocked").toBool() || !m_web->writable();
            if (state->lockPending) return;
            const bool localLock = m_workspace->isLayoutLocked();
            if (!state->initialLayout && m_web->writable() && localLock != state->lastLocked && locked != localLock) {
                state->lockPending = true;
                state->lastLocked = localLock;
                webTool("manage_workspace_page", {{"action", "set_locked"}, {"locked", localLock}},
                        [state] { state->lockPending = false; });
                return;
            }
            state->lastLocked = locked;
            state->initialLayout = false;
            if (localLock != locked) m_workspace->setLayoutLocked(locked);

            // 松手后的第一张快照可能仍是旧位置。先提交本地差异，等待应答期间只保护正在移动的控件。
            const auto remote = extractTileRects(remoteWs);
            const auto local = extractTileRects(m_workspace->inspectLayout());
            if (remote.size() != local.size() || state->lastRects.size() != local.size()) {
                state->lastRects = local;
                return;
            }
            for (auto it = local.cbegin(); it != local.cend(); ++it) {
                const auto key = it.key();
                const QRect rect = it.value();
                if (state->moving.contains(key) || !remote.contains(key))
                    continue;
                if (!locked && state->lastRects.value(key) != rect) {
                    state->moving.insert(key);
                    webTool("manage_workspace_tile", {{"action", "move"}, {"page", key.first}, {"tile", key.second},
                            {"x", rect.x()}, {"y", rect.y()}, {"w", rect.width()}, {"h", rect.height()}},
                            [state, key] { state->moving.remove(key); });
                    state->lastRects.insert(key, rect);
                } else if (remote.value(key) != rect) {
                    state->lastRects.insert(key, m_workspace->syncTilePosition(key.first, key.second, remote.value(key)));
                }
            }
        });
    };

    if (relay) {
        startRemoteSession();
        return;
    }
    auto fetchConfigAndStart = [this, state, startRemoteSession, applyBundle]() {
        QUrl url(state->origin);
        url.setPath(QStringLiteral("/api/config-bundle"));
        QNetworkRequest req(url);
        if (!state->token.isEmpty())
            req.setRawHeader("Authorization", "Bearer " + state->token.toUtf8());
        QNetworkReply *reply = state->nam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, state, startRemoteSession, applyBundle]() {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();
            reply->deleteLater();
            if (status == 401) {
                // 回到同一个双输入框，避免错误的密钥进入缓存。
                EM_ASM({
                    localStorage.removeItem("velix_direct_token_v1");
                    sessionStorage.setItem("velix_direct_auth_error", "1");
                    window.location.reload();
                });
                return;
            }
            if (status == 200) {
                wasmWriteStoredToken(state->token);
                const QJsonDocument doc = QJsonDocument::fromJson(body);
                if (doc.isObject()) applyBundle(doc.object());
            }
            startRemoteSession();
        });
    };

    // 先检查当前来源是否为 Velix 远程服务
    QUrl healthUrl(state->origin);
    healthUrl.setPath(QStringLiteral("/health"));
    QNetworkReply *healthReply = state->nam->get(QNetworkRequest(healthUrl));
    connect(healthReply, &QNetworkReply::finished, this, [healthReply, state, fetchConfigAndStart]() {
        const int status = healthReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = healthReply->readAll();
        healthReply->deleteLater();
        if (status != 200)
            return;
        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        if (obj.value(QStringLiteral("app")).toString() != QLatin1String("Velix"))
            return;

        fetchConfigAndStart();
    });
}
#endif
