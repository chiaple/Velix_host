// MainWindow 的配置部分：导出 / 导入 .velix、检查更新、退出时保存和启动时恢复状态、导出 CSV。
// 从 mainwindow.cpp 分出来，免得一个文件几千行
#include "ui/mainwindow.h"
#include "data/tileextension.h"
#include "ui/ambientrenderer.h"
#include "ui/connectionpopover.h"
#include "ui/glowfader.h"
#include "comm/replaysource.h"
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
#include "data/mdfexport.h"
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

// 工作台布局文件：macOS 上在 ~/Library/Application Support/Velix/VelixHost/workspace.json
QString MainWindow::layoutFilePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/workspace.json");
}

// 老版本的设置 / .velix 里，协议存的是一个整数(StreamDecoder::Mode)。读旧文件时换成新的字符串键
QString MainWindow::protocolKeyFromLegacyMode(int mode)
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

// 按勾选的部分收集配置，每部分一个 JSON(格式见 ConfigBundle)
QJsonObject MainWindow::collectConfig(const QList<ConfigBundle::Part> &parts) const
{
    using ConfigBundle::Part;
    QJsonObject profiles;
    {
        QJsonObject layout;
        m_profiles->save(&layout);  // 所有方案的流程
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
        case Part::Workspace: {
            QJsonObject ws = layoutForSaving();
            if (m_customTiles) {
                const QStringList ids = TileExtensionStore::referencedCustomTileIds(ws);
                if (!ids.isEmpty()) {
                    QJsonArray bundled;
                    for (const QString &id : ids) {
                        const QJsonObject pkg = m_customTiles->exportPackageToJson(id);
                        if (!pkg.isEmpty())
                            bundled.append(pkg);
                    }
                    if (!bundled.isEmpty())
                        ws.insert(QStringLiteral("customTiles"), bundled);
                }
            }
            value = ws;
            break;
        }
        case Part::Commands:
            value = m_commands->toJson();
            break;
        case Part::Flows:
            value = ConfigBundle::flowsPart(profiles);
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
                                                QDir::homePath() + QCoreApplication::translate("MainWindow", "/Velix 配置.velix"),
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

void MainWindow::exportTriggerCapture(qint64 firstFrame, qint64 lastFrame)
{
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/captures");
    QDir().mkpath(folder);
    const QString path = folder + QStringLiteral("/trigger-%1.csv")
                                      .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    QList<int> channels;
    for (int i = 0; i < m_store->count(); ++i)
        channels.append(i);
    const CsvExport::Range range = CsvExport::clampToBuffer(*m_store, {firstFrame, lastFrame});
    QSaveFile file(path);
    QString error;
    if (!file.open(QIODevice::WriteOnly))
        error = file.errorString();
    else if (!CsvExport::write(*m_store, channels, range, &file, &error, m_workspace->timeWindow()->frameIntervalUs())
             || !file.commit())
        error = error.isEmpty() ? file.errorString() : error;
    if (!error.isEmpty())
        m_console->appendInfo(tr("触发画面没能存成 CSV(%1)：%2").arg(path, error));
    else
        m_console->appendInfo(tr("触发画面已存成 CSV(%1 帧)：%2").arg(range.count()).arg(path));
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
                                                QDir::homePath() + QCoreApplication::translate("MainWindow", "/Velix 数据 %1.csv").arg(stamp),
                                                tr("CSV 表格 (*.csv);;MDF 4 测量数据 (*.mf4)"));
    if (path.isEmpty())
        return;
    // 选了 .mf4 就存成 MDF 4(CANape、INCA、asammdf 能打开)，别的都当 CSV
    const bool mdf = path.endsWith(QLatin1String(".mf4"), Qt::CaseInsensitive);
    if (!mdf && !path.endsWith(QLatin1String(".csv"), Qt::CaseInsensitive))
        path += QStringLiteral(".csv");

    // function 在后台算的：等它把交过去的都算完、写回来，最近那一点的输出才不是空的(久了有进度框)
    waitForFunctions(tr("导出数据"));
    // 对话框打开期间数据还在进来，最老的帧可能被挤出缓冲区：再截一次，保证每一行都有数据
    const CsvExport::Range range = CsvExport::clampToBuffer(*m_store, dialog.range());
    const QList<int> channels = dialog.channels();
    QSaveFile file(path);
    QString error;
    if (!file.open(QIODevice::WriteOnly))
        error = file.errorString();
    else if (mdf) {
        const TimeWindow *window = m_workspace->timeWindow();
        // 有 Δt / 时间戳通道按时间，没有就按帧号
        auto time = [window](qint64 frame) { return window->hasFrameInterval() ? window->timeOfFrame(double(frame)) : double(frame); };
        if (!MdfExport::write(*m_store, channels, range, &file, &error, time) || !file.commit())
            error = error.isEmpty() ? file.errorString() : error;
    } else if (!CsvExport::write(*m_store, channels, range, &file, &error, m_workspace->timeWindow()->frameIntervalUs())
               || !file.commit())
        error = error.isEmpty() ? file.errorString() : error;
    if (!error.isEmpty()) {
        QMessageBox::warning(this, tr("导出数据"), tr("没能写入 %1：%2").arg(path, error));
        return;
    }
    m_console->appendInfo(tr("已导出 %1 帧 × %2 个通道到 %3").arg(range.count()).arg(channels.size()).arg(path));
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
        if (m_customTiles) {
            const QJsonArray bundled = workspace.value(QStringLiteral("customTiles")).toArray();
            for (const QJsonValue &v : bundled) {
                if (!v.isObject())
                    continue;
                QString err;
                if (!m_customTiles->importPackageJson(v.toObject(), nullptr, &err))
                    m_console->appendInfo(tr("工作台附带自定义控件导入失败：%1").arg(err));
            }
        }
        loadChannelSendProfiles(workspace.value("channelSendProfiles").toArray());
        m_workspace->restoreLayout(workspace);
    }

    if (selected.contains(Part::Flows)) {
        QJsonObject layout;
        m_profiles->save(&layout);
        const QJsonObject merged = ConfigBundle::mergeProfiles(layout.value("profiles").toObject(),
                                                               value(Part::Flows).toObject());
        // 只给 "profiles"，不给 "files"：restore 不动文件区
        const QStringList errors = m_profiles->restore(QJsonObject{{"profiles", merged}});
        for (const QString &error : errors)
            m_console->appendInfo(tr("流程配置读不进来：%1").arg(error));
    }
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
    if (protocol < 0 && protocolKey.startsWith(QLatin1String("extension:")))
        m_wantedProtocolKey = protocolKey;  // 扩展稍后才加载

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
    // 显示着插件 / 扩展面板时记成「通道」：面板的入口在工具栏，下次启动回到内置标签
    settings.setValue("sidebar/tab", m_sidebar->currentTab() <= SideBar::AiTab ? m_sidebar->currentTab()
                                                                              : int(SideBar::ChannelsTab));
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
