// 扩展(#9 第 3 阶段)：从扩展文件夹加载扩展，交给 Extension::Host 运行。
// 扩展声明的命令进命令面板、快捷键生效；扩展发送、提示、申请权限都经过这里接到主窗口
#include "ui/mainwindow.h"

#include "automation/automationstore.h"
#include "automation/extensionsteps.h"
#include "automation/flowrunner.h"
#include "comm/customprotocolstore.h"
#include "comm/datasource.h"
#include "comm/streamdecoder.h"
#include "data/commandregistry.h"
#include "data/commandstore.h"
#include "data/appplugin.h"
#include "data/extension.h"
#include "data/extensionhost.h"
#include "data/extensionpages.h"
#include "data/tileextension.h"
#include "data/functiondefinition.h"
#include "ui/consolepanel.h"
#include "ui/functiondialog.h"
#include "ui/sidebar.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace {
constexpr char kApprovalKey[] = "extensions/approved/";

// 记住用户允许过的：同一版本、同样的危险权限不再问
QString approvalText(const Extension::Manifest &manifest)
{
    QStringList dangerous;
    for (const QString &permission : manifest.permissions) {
        if (Extension::isDangerousPermission(permission))
            dangerous.append(permission);
    }
    dangerous.sort();
    return manifest.version + QLatin1Char('|') + dangerous.join(QLatin1Char(','));
}
} // namespace

QString MainWindow::extensionsFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/extensions");
}

bool MainWindow::approveExtension(const Extension::Manifest &extension)
{
    const QString key = QString::fromLatin1(kApprovalKey) + extension.id;
    if (QSettings().value(key).toString() == approvalText(extension))
        return true;
    QStringList lines;
    for (const QString &permission : extension.permissions) {
        if (Extension::isDangerousPermission(permission))
            lines.append(QStringLiteral("· ") + Extension::permissionLabel(permission));
    }
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("扩展权限"));
    box.setText(tr("扩展「%1」(%2，版本 %3)申请以下权限：\n\n%4\n\n是否允许？")
                    .arg(extension.name, extension.id, extension.version, lines.join(QLatin1Char('\n'))));
    QPushButton *allow = box.addButton(tr("允许"), QMessageBox::AcceptRole);
    box.addButton(tr("不允许"), QMessageBox::RejectRole);
    box.setDefaultButton(allow);
    box.exec();
    if (box.clickedButton() != allow)
        return false;
    QSettings().setValue(key, approvalText(extension));
    return true;
}

void MainWindow::setupExtensions()
{
    m_extensionHost = new Extension::Host(m_commandRegistry, m_store, this);
    m_extensionHost->setStorageDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                   + QStringLiteral("/extension-storage"));

    Extension::Host::Services services;
    services.isConnected = [this] { return activeSource() != nullptr; };
    services.send = [this](const QByteArray &data, QString *error) {
        if (!activeSource()) {
            *error = tr("未连接设备，无法发送");
            return false;
        }
        // 「流程运行期间手动发送」为「发送前确认」时不弹窗(扩展代码在看门狗计时中，不能等用户)，直接拒绝。
        // 流程自己的扩展步骤发送是流程的一部分，不受限
        if (m_runner->isRunning() && !m_runningExtensionStep
            && m_automation->manualSend() != Automation::AutomationStore::ManualSend::Allow) {
            *error = tr("流程正在运行，扩展不能发送(可在「自动化」→「运行设置」中改为「直接发送」)");
            return false;
        }
        QByteArray body = data;
        while (body.endsWith('\n') || body.endsWith('\r'))
            body.chop(1);
        sendBytes(data, Command::escapeForDisplay(body));
        return true;
    };
    services.showMessage = [this](const Extension::Manifest &extension, Extension::Host::Level level,
                                  const QString &text) {
        const QString line = level == Extension::Host::Level::Info
                                 ? tr("扩展「%1」：%2").arg(extension.name, text)
                                 : tr("扩展「%1」提示：%2").arg(extension.name, text);
        m_console->appendInfo(line);
        statusBar()->showMessage(line, 5000);  // 终端可能看不见，状态栏也提示一下
    };
    services.statusMessage = [this](const QString &text, int timeoutMs) {
        statusBar()->showMessage(text, timeoutMs);
    };
    services.approve = [this](const Extension::Manifest &extension) { return approveExtension(extension); };
    services.showInputBox = [this](const QJsonObject &opts) -> std::optional<QString> {
        bool ok = false;
        const QString title = opts.value(QStringLiteral("title")).toString(tr("扩展输入"));
        const QString prompt = opts.value(QStringLiteral("prompt")).toString(tr("请输入："));
        const QString val = opts.value(QStringLiteral("value")).toString();
        const bool password = opts.value(QStringLiteral("password")).toBool(false);
        const QString res = QInputDialog::getText(
            this, title, prompt, password ? QLineEdit::Password : QLineEdit::Normal, val, &ok);
        return ok ? std::optional<QString>(res) : std::nullopt;
    };
    services.showQuickPick = [this](const QJsonArray &items, const QJsonObject &opts) -> std::optional<int> {
        if (items.isEmpty())
            return std::nullopt;
        QDialog dlg(this);
        dlg.setWindowTitle(opts.value(QStringLiteral("title")).toString(tr("选择一项")));
        dlg.resize(440, 320);
        auto *layout = new QVBoxLayout(&dlg);
        auto *filterEdit = new QLineEdit(&dlg);
        filterEdit->setPlaceholderText(opts.value(QStringLiteral("placeHolder")).toString(tr("输入关键字筛选…")));
        filterEdit->setClearButtonEnabled(true);
        auto *list = new QListWidget(&dlg);
        auto populate = [&](const QString &q) {
            list->clear();
            for (int i = 0; i < items.size(); ++i) {
                const QJsonObject obj = items.at(i).toObject();
                const QString label = obj.value(QStringLiteral("label")).toString();
                const QString desc = obj.value(QStringLiteral("description")).toString();
                if (!q.isEmpty() && !label.contains(q, Qt::CaseInsensitive) && !desc.contains(q, Qt::CaseInsensitive))
                    continue;
                const QString text = desc.isEmpty() ? label : QStringLiteral("%1  —  %2").arg(label, desc);
                auto *it = new QListWidgetItem(text, list);
                it->setData(Qt::UserRole, i);
            }
            if (list->count() > 0)
                list->setCurrentRow(0);
        };
        populate(QString());
        connect(filterEdit, &QLineEdit::textChanged, &dlg, populate);
        connect(list, &QListWidget::itemDoubleClicked, &dlg, [&dlg](QListWidgetItem *) { dlg.accept(); });
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        layout->addWidget(filterEdit);
        layout->addWidget(list, 1);
        layout->addWidget(buttons);
        filterEdit->setFocus();
        if (dlg.exec() != QDialog::Accepted || !list->currentItem())
            return std::nullopt;
        return list->currentItem()->data(Qt::UserRole).toInt();
    };
    services.showOpenDialog = [this](const QJsonObject &opts) -> std::optional<QJsonObject> {
        const QString title = opts.value(QStringLiteral("title")).toString(tr("选择文件"));
        const QString filter = opts.value(QStringLiteral("filter")).toString(tr("所有文件 (*)"));
        const QString path = QFileDialog::getOpenFileName(this, title, QString(), filter);
        if (path.isEmpty())
            return std::nullopt;
        const QFileInfo fi(path);
        QJsonObject out{
            {QStringLiteral("path"), path},
            {QStringLiteral("name"), fi.fileName()},
            {QStringLiteral("size"), qint64(fi.size())},
        };
        const QString readAs = opts.value(QStringLiteral("readAs")).toString(QStringLiteral("text")).toLower();
        if (readAs != QLatin1String("none")) {
            constexpr qint64 kMaxReadBytes = 16LL * 1024 * 1024;
            if (fi.size() > kMaxReadBytes)
                return std::nullopt;
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray raw = f.readAll();
                if (readAs == QLatin1String("base64"))
                    out.insert(QStringLiteral("base64"), QString::fromLatin1(raw.toBase64()));
                else
                    out.insert(QStringLiteral("text"), QString::fromUtf8(raw));
            }
        }
        return out;
    };
    services.showSaveDialog = [this](const QByteArray &content, const QJsonObject &opts) -> std::optional<QJsonObject> {
        const QString title = opts.value(QStringLiteral("title")).toString(tr("保存文件"));
        const QString defaultName = opts.value(QStringLiteral("defaultName")).toString();
        const QString filter = opts.value(QStringLiteral("filter")).toString(tr("所有文件 (*)"));
        const QString path = QFileDialog::getSaveFileName(this, title, defaultName, filter);
        if (path.isEmpty())
            return std::nullopt;
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(content) != content.size() || !f.commit())
            return std::nullopt;
        return QJsonObject{
            {QStringLiteral("path"), path},
            {QStringLiteral("bytesWritten"), qint64(content.size())},
        };
    };
    services.clipboardRead = [] {
        QClipboard *cb = QApplication::clipboard();
        return cb ? cb->text() : QString();
    };
    services.clipboardWrite = [](const QString &text) {
        if (QClipboard *cb = QApplication::clipboard())
            cb->setText(text);
    };
    services.getAutomationVar = [this](const QString &name) {
        return m_automation ? m_automation->variables().value(name) : QString();
    };
    services.setAutomationVar = [this](const QString &name, const QString &value) {
        if (!m_automation)
            return;
        if (m_automation->isKept(name))
            m_automation->setSharedValue(name, value);
        else
            m_automation->setVariableValues({{name, value}});
    };
    services.runAutomationFlow = [this](const QString &flowId, QString *error) {
        if (!m_automation || !m_automation->findFlow(flowId)) {
            if (error)
                *error = tr("未找到自动化流程：%1").arg(flowId);
            return false;
        }
        if (m_runner && m_runner->isRunning()) {
            if (error)
                *error = tr("已有流程正在运行");
            return false;
        }
        startFlow(flowId);
        return true;
    };
    m_extensionHost->setServices(services);

    connect(m_extensionHost, &Extension::Host::statusBarItemUpdated, this,
            [this](const QString &extId, const QString &itemId, const QString &text, const QString &tooltip, bool visible) {
                if (QToolButton *btn = m_extensionStatusButtons.value(extId + QLatin1Char(':') + itemId)) {
                    btn->setText(text);
                    btn->setToolTip(tooltip);
                    btn->setVisible(visible);
                }
            });

    connect(m_extensionHost, &Extension::Host::logMessage, this,
            [this](const QString &id, Extension::Host::Level level, const QString &text) {
                const Extension::Manifest *manifest = m_extensionHost->find(id);
                const QString name = manifest ? manifest->name : id;
                if (level == Extension::Host::Level::Error)
                    m_console->appendInfo(tr("扩展「%1」出错：%2").arg(name, text));
                else
                    qInfo().noquote() << QStringLiteral("[%1] %2").arg(id, text);  // console.log 只进日志文件
            });
    // 设备发来的文字行给 onDidReceiveLine
    connect(m_decoder, &StreamDecoder::textReceived, m_extensionHost, &Extension::Host::notifyLine);
    // 扩展的面板 / 控件页面：打开时启动扩展，两边互发消息
    ExtensionPages::Hub *pages = ExtensionPages::hub();
    connect(pages, &ExtensionPages::Hub::pageOpened, m_extensionHost, &Extension::Host::viewOpened);
    connect(pages, &ExtensionPages::Hub::messageFromPage, m_extensionHost, &Extension::Host::deliverViewMessage);
    connect(m_extensionHost, &Extension::Host::viewMessage, pages, &ExtensionPages::Hub::messageToPage);
    // 流程运行到扩展步骤：交给扩展宿主(同线程直接调用，当场填好结果)
    connect(m_runner, &Automation::FlowRunner::extensionStepRequested, this, [this](Extension::StepCall *call) {
        m_runningExtensionStep = true;
        m_extensionHost->runFlowStep(call);
        m_runningExtensionStep = false;
    });
    // 退出前先停用扩展(调 deactivate)，这时主窗口还完整
    connect(qApp, &QCoreApplication::aboutToQuit, m_extensionHost, &Extension::Host::unloadAll);

    // 命令面板里管理扩展的命令
    auto add = [this](const QString &id, const QString &title, std::function<void()> run) {
        CommandRegistry::Command command;
        command.id = id;
        command.category = tr("扩展");
        command.title = title;
        command.source = QStringLiteral("velix");
        command.run = std::move(run);
        m_commandRegistry->add(command);
    };
    add(QStringLiteral("velix.extensions.openFolder"), tr("打开扩展文件夹"), [] {
        QDir().mkpath(extensionsFolder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(extensionsFolder()));
    });
    add(QStringLiteral("velix.extensions.reload"), tr("重新加载扩展"), [this] { reloadExtensions(); });

    m_extensionWatcher = new QFileSystemWatcher(this);
    m_extensionWatchTimer = new QTimer(this);
    m_extensionWatchTimer->setSingleShot(true);
    m_extensionWatchTimer->setInterval(250);
    connect(m_extensionWatchTimer, &QTimer::timeout, this, &MainWindow::reloadExtensions);
    auto onFsChanged = [this](const QString &path) {
        if (path.endsWith(QLatin1String(".d.ts")) || path.endsWith(QLatin1String(".DS_Store")))
            return;
        if (m_extensionsLoaded && m_extensionWatchTimer)
            m_extensionWatchTimer->start();
    };
    connect(m_extensionWatcher, &QFileSystemWatcher::directoryChanged, this, onFsChanged);
    connect(m_extensionWatcher, &QFileSystemWatcher::fileChanged, this, onFsChanged);

    // 视图：显示侧边栏里的插件面板、扩展面板(跟内置的五个标签一样能从命令面板打开)
    m_commandRegistry->addProvider(QStringLiteral("velix"), [this] {
        QList<CommandRegistry::Command> result;
        QList<AppPlugin> panels;
        for (const AppPlugin &plugin : m_appPlugins->installed()) {
            if (plugin.enabled)
                panels.append(plugin);
        }
        panels.append(m_appPlugins->provided());
        for (const AppPlugin &plugin : std::as_const(panels)) {
            CommandRegistry::Command command;
            command.id = QStringLiteral("velix.sidebar.panel:") + plugin.id;
            command.category = tr("视图");
            command.title = tr("显示「%1」面板").arg(plugin.shortTitle.isEmpty() ? plugin.name : plugin.shortTitle);
            const QString id = plugin.id;
            command.run = [this, id] {
                if (m_presenting)
                    setPresenting(false);
                if (m_mainPluginHosts.contains(id))
                    openPluginInMainArea(id);
                else
                    m_sidebar->switchToAppPlugin(id);
            };
            result.append(command);
        }
        return result;
    });

    // 等主窗口显示出来再加载(见 showEvent)：可能要弹权限确认
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    if (m_extensionsLoaded)
        return;
    m_extensionsLoaded = true;
    QTimer::singleShot(0, this, &MainWindow::reloadExtensions);
}

void MainWindow::reloadExtensions()
{
    if (m_appPlugins) {
        const QStringList migrated = Extension::migrateLegacyAppPlugins(m_appPlugins, extensionsFolder());
        if (!migrated.isEmpty())
            m_console->appendInfo(tr("已将 %1 个旧版侧边栏插件自动迁移为扩展：%2")
                                      .arg(migrated.size()).arg(migrated.join(QStringLiteral("、"))));
    }

    Extension::Catalog catalog;
    catalog.loadFolder(extensionsFolder());
    // 内置扩展(编进软件的 :/extensions)：用户文件夹里已有同 ID 的就用用户那份(改着调试、换新版本)
    Extension::Catalog builtIn;
    builtIn.loadFolder(QStringLiteral(":/extensions"));
    for (const Extension::Manifest &manifest : builtIn.extensions()) {
        if (!catalog.find(manifest.id))
            catalog.add(manifest);
    }
    QList<Extension::Catalog::Problem> problems = catalog.problems();
    problems.append(builtIn.problems());
    m_allExtensions = catalog.extensions();
    m_extensionProblems = problems;
    for (const Extension::Catalog::Problem &problem : std::as_const(problems))
        m_console->appendInfo(tr("扩展加载失败(%1)：%2")
                                  .arg(QFileInfo(problem.source).fileName(), problem.errors.join(QStringLiteral("；"))));

    QList<Extension::Manifest> usable;
    const QString appVersion = QCoreApplication::applicationVersion();
    for (const Extension::Manifest &manifest : std::as_const(m_allExtensions)) {
        if (Extension::isDisabled(manifest.id))
            continue;
        if (!manifest.isCompatibleWith(appVersion)) {
            m_console->appendInfo(tr("扩展「%1」要求软件版本 %2，当前版本为 %3，未加载")
                                      .arg(manifest.name, manifest.engine, appVersion));
            continue;
        }
        // 申请了危险权限的先问用户；不允许的整个不加载(它的面板、控件页面也就拿不到这些权限)
        const bool dangerous = std::any_of(manifest.permissions.cbegin(), manifest.permissions.cend(),
                                           Extension::isDangerousPermission);
        if (dangerous && !approveExtension(manifest)) {
            m_console->appendInfo(tr("未授权扩展「%1」使用其申请的权限，未加载").arg(manifest.name));
            continue;
        }
        usable.append(manifest);
    }
    m_extensionHost->load(usable);

    // 扩展的侧边栏面板、工作台控件交给现有的网页宿主(旧格式转换来的本来就在各自的列表里)
    QList<AppPlugin> views;
    QList<TileExtension> tiles;
    for (const Extension::Manifest &manifest : std::as_const(usable)) {
        if (!manifest.legacySource.isEmpty())
            continue;
        for (const Extension::SidebarView &view : manifest.contributes.sidebarViews)
            views.append(Extension::toAppPlugin(manifest, view));
        for (const Extension::Tile &tile : manifest.contributes.tiles)
            tiles.append(Extension::toTileExtension(manifest, tile));
    }
    m_appPlugins->setProvided(views);
    m_customTiles->setProvided(tiles);

    // 协议进「协议」下拉框；function 进 function 编辑窗口的「示例」。JS 文件读不了的在终端说明
    QList<CustomProtocolStore::Provided> protocols;
    QList<FunctionDialog::Example> functionExamples;
    for (const Extension::Manifest &manifest : std::as_const(usable)) {
        QString error;
        for (const Extension::Protocol &protocol : manifest.contributes.protocols) {
            CustomProtocolStore::Provided provided{protocol.id, manifest.name, {}};
            if (Extension::toCustomProtocol(manifest, protocol, &provided.definition, &error))
                protocols.append(provided);
            else
                m_console->appendInfo(error);
        }
        for (const Extension::Function &function : manifest.contributes.functions) {
            FunctionDefinition definition;
            if (Extension::toFunctionDefinition(manifest, function, &definition, &error))
                functionExamples.append({tr("%1(%2)").arg(function.title, manifest.name), definition.code,
                                         definition.outputs});
            else
                m_console->appendInfo(error);
        }
    }
    m_customProtocols->setProvided(protocols);
    // 流程步骤：流程编辑窗口的「添加步骤」、步骤说明、AI 助手从这里查
    QList<Automation::ExtensionSteps::Info> steps;
    for (const Extension::Manifest &manifest : std::as_const(usable)) {
        for (const Extension::FlowStep &step : manifest.contributes.flowSteps)
            steps.append({step, manifest.id, manifest.name});
    }
    Automation::ExtensionSteps::setAll(steps);
    refreshProtocolBox();
    FunctionDialog::setExtensionExamples(functionExamples);

    // 快捷键：跟内置快捷键冲突的不生效(内置的优先)，在终端里说明
    qDeleteAll(m_extensionKeyActions);
    m_extensionKeyActions.clear();
    QList<QKeySequence> taken;
    for (QAction *action : std::as_const(m_shortcutActions)) {
        if (!action->shortcut().isEmpty())
            taken.append(action->shortcut());
    }
    for (const Extension::Manifest &manifest : std::as_const(usable)) {
        for (const Extension::Keybinding &binding : manifest.contributes.keybindings) {
#ifdef Q_OS_MACOS
            const QString text = binding.mac.isEmpty() ? binding.key : binding.mac;
#else
            const QString text = binding.key;
#endif
            const QKeySequence key(text, QKeySequence::PortableText);
            if (key.isEmpty())
                continue;
            if (taken.contains(key)) {
                m_console->appendInfo(tr("扩展「%1」的快捷键 %2 已被占用，未生效")
                                          .arg(manifest.name, key.toString(QKeySequence::NativeText)));
                continue;
            }
            taken.append(key);
            auto *action = new QAction(this);
            action->setShortcut(key);
            action->setShortcutContext(Qt::WindowShortcut);
            const QString command = binding.command;
            connect(action, &QAction::triggered, this, [this, command] { m_commandRegistry->execute(command); });
            addAction(action);
            m_extensionKeyActions.append(action);
            m_commandRegistry->setKeyText(command, key.toString(QKeySequence::NativeText));
        }
    }
    rebuildExtensionStatusBar(usable);
    syncExtensionWatcher();
    if (m_extensionWatchTimer)
        m_extensionWatchTimer->stop();
    if (!usable.isEmpty())
        qInfo().noquote() << tr("已加载 %1 个扩展").arg(usable.size());
}

void MainWindow::rebuildExtensionStatusBar(const QList<Extension::Manifest> &usable)
{
    for (QToolButton *btn : std::as_const(m_extensionStatusButtons)) {
        if (btn) {
            statusBar()->removeWidget(btn);
            btn->deleteLater();
        }
    }
    m_extensionStatusButtons.clear();

    for (const Extension::Manifest &manifest : usable) {
        for (const Extension::StatusItem &item : manifest.contributes.statusBar) {
            auto *btn = new QToolButton(this);
            btn->setObjectName(QStringLiteral("extensionStatusItem"));
            btn->setAutoRaise(true);
            btn->setFocusPolicy(Qt::NoFocus);
            btn->setText(item.text);
            btn->setToolTip(item.tooltip.isEmpty() ? manifest.name : item.tooltip);
            if (!item.command.isEmpty()) {
                const QString cmd = item.command;
                connect(btn, &QToolButton::clicked, this, [this, cmd] {
                    if (m_commandRegistry)
                        m_commandRegistry->execute(cmd);
                });
            }
            statusBar()->addPermanentWidget(btn);
            btn->show();
            m_extensionStatusButtons.insert(manifest.id + QLatin1Char(':') + item.id, btn);
        }
    }
}

void MainWindow::syncExtensionWatcher()
{
    if (!m_extensionWatcher)
        return;
    const QStringList oldDirs = m_extensionWatcher->directories();
    if (!oldDirs.isEmpty())
        m_extensionWatcher->removePaths(oldDirs);
    const QStringList oldFiles = m_extensionWatcher->files();
    if (!oldFiles.isEmpty())
        m_extensionWatcher->removePaths(oldFiles);

    const QString root = extensionsFolder();
    QDir().mkpath(root);
    QStringList dirs{root};
    QStringList files;
    QDirIterator it(root, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        if (fi.isDir()) {
            dirs.append(fi.absoluteFilePath());
        } else if (!fi.fileName().endsWith(QLatin1String(".d.ts")) && fi.fileName() != QLatin1String(".DS_Store")) {
            files.append(fi.absoluteFilePath());
        }
    }
    dirs.removeDuplicates();
    files.removeDuplicates();
    if (!dirs.isEmpty())
        m_extensionWatcher->addPaths(dirs);
    if (!files.isEmpty())
        m_extensionWatcher->addPaths(files);
}
