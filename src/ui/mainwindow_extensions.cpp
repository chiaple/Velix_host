// 扩展(#9 第 3 阶段)：从扩展文件夹加载扩展，交给 Extension::Host 运行。
// 扩展声明的命令进命令面板、快捷键生效；扩展发送、提示、申请权限都经过这里接到主窗口
#include "ui/mainwindow.h"

#include "automation/automationstore.h"
#include "automation/flowrunner.h"
#include "comm/streamdecoder.h"
#include "data/commandregistry.h"
#include "data/commandstore.h"
#include "data/extension.h"
#include "data/extensionhost.h"
#include "ui/consolepanel.h"

#include <QAction>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUrl>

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
        // 「流程运行期间手动发送」为「发送前确认」时不弹窗(扩展代码在看门狗计时中，不能等用户)，直接拒绝
        if (m_runner->isRunning()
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
    services.approve = [this](const Extension::Manifest &extension) {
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
    };
    m_extensionHost->setServices(services);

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

    reloadExtensions();
}

void MainWindow::reloadExtensions()
{
    Extension::Catalog catalog;
    catalog.loadFolder(extensionsFolder());
    for (const Extension::Catalog::Problem &problem : catalog.problems())
        m_console->appendInfo(tr("扩展加载失败(%1)：%2")
                                  .arg(QFileInfo(problem.source).fileName(), problem.errors.join(QStringLiteral("；"))));

    QList<Extension::Manifest> usable;
    const QString appVersion = QCoreApplication::applicationVersion();
    for (const Extension::Manifest &manifest : catalog.extensions()) {
        if (!manifest.isCompatibleWith(appVersion)) {
            m_console->appendInfo(tr("扩展「%1」要求软件版本 %2，当前版本为 %3，未加载")
                                      .arg(manifest.name, manifest.engine, appVersion));
            continue;
        }
        usable.append(manifest);
    }
    m_extensionHost->load(usable);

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
    if (!usable.isEmpty())
        qInfo().noquote() << tr("已加载 %1 个扩展").arg(usable.size());
}
