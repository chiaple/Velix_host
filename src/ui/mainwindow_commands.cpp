// 命令面板(#9 第 2 阶段)：把内置功能登记成命令，Ctrl+Shift+P(macOS ⌘⇧P)打开面板搜索执行。
#include "ui/mainwindow.h"

#include "automation/automationstore.h"
#include "automation/flowrunner.h"
#include "data/commandregistry.h"
#include "data/commandstore.h"
#include "ui/commandpalette.h"
#include "ui/checksumwindow.h"
#include "ui/commandpanel.h"
#include "ui/shortcuts.h"
#include "ui/sidebar.h"
#include "ui/workspace.h"

#include <QAction>
#include <QSettings>

namespace {
constexpr char kSource[] = "velix";
constexpr char kRecentKey[] = "commandPalette/recent";
} // namespace

void MainWindow::setupCommands()
{
    m_commandRegistry = new CommandRegistry(this);
    const QString source = QString::fromLatin1(kSource);
    auto add = [this, &source](const QString &id, const QString &category, const QString &title,
                               std::function<void()> run, std::function<bool()> enabled = {}) {
        CommandRegistry::Command command;
        command.id = QStringLiteral("velix.") + id;
        command.category = category;
        command.title = title;
        command.source = source;
        command.run = std::move(run);
        command.enabled = std::move(enabled);
        m_commandRegistry->add(command);
    };

    // 「设置 → 快捷键」里的功能：按键随时会改，所以每次列出时现取(动态命令组)
    m_commandRegistry->addProvider(source, [this] {
        QList<CommandRegistry::Command> result;
        for (const Shortcuts::Action &action : Shortcuts::actions()) {
            if (action.id == QLatin1String("commandPalette"))
                continue;  // 在面板里再打开面板没有意义
            QAction *qaction = m_shortcutActions.value(action.id);
            if (!qaction)
                continue;
            CommandRegistry::Command command;
            command.id = QStringLiteral("velix.") + action.id;
            command.title = action.title;
            command.keyText = qaction->shortcut().toString(QKeySequence::NativeText);
            command.run = [qaction] { qaction->trigger(); };
            command.enabled = [qaction] { return qaction->isEnabled(); };
            result.append(command);
        }
        return result;
    });

    // 视图：侧边栏的五个标签、收起展开
    const QList<QPair<int, QString>> tabs = {
        {SideBar::ChannelsTab, tr("显示通道面板")},   {SideBar::CommandsTab, tr("显示指令面板")},
        {SideBar::FlowsTab, tr("显示自动化面板")},    {SideBar::FilesTab, tr("显示文件面板")},
        {SideBar::AiTab, tr("显示 AI 助手")},
    };
    for (const auto &tab : tabs) {
        const int index = tab.first;
        add(QStringLiteral("sidebar.tab%1").arg(index), tr("视图"), tab.second, [this, index] {
            if (m_presenting)
                setPresenting(false);
            m_sidebar->setCollapsed(false);
            m_sidebar->setCurrentTab(index);
        });
    }
    // 两边不能同时收起：另一边收着时，这边只能展开
    add(QStringLiteral("sidebar.toggle"), tr("视图"), tr("收起 / 展开侧边栏"),
        [this] { m_sidebar->setCollapsed(!m_sidebar->isCollapsed()); },
        [this] { return !m_presenting && (m_sidebar->isCollapsed() || !m_workspace->isCollapsed()); });
    add(QStringLiteral("workspace.toggle"), tr("视图"), tr("收起 / 展开工作台"),
        [this] { m_workspace->setCollapsed(!m_workspace->isCollapsed()); },
        [this] { return !m_presenting && (m_workspace->isCollapsed() || !m_sidebar->isCollapsed()); });

    // 工作台：新建页面、切换页面、撤销 / 重做布局
    add(QStringLiteral("workspace.newPage"), tr("工作台"), tr("新建页面"), [this] { m_workspace->addPage(); });
    add(QStringLiteral("workspace.undo"), tr("工作台"), tr("撤销布局修改"), [this] { m_workspace->undoLayout(); });
    add(QStringLiteral("workspace.redo"), tr("工作台"), tr("重做布局修改"), [this] { m_workspace->redoLayout(); });
    m_commandRegistry->addProvider(source, [this] {
        QList<CommandRegistry::Command> result;
        const int current = m_workspace->currentPageIndex();
        for (int i = 0; i < m_workspace->pageCount(); ++i) {
            if (i == current)
                continue;
            const QString name = m_workspace->pageName(i);
            CommandRegistry::Command command;
            command.id = QStringLiteral("velix.workspace.page:") + name;
            command.category = tr("切换到页面");
            command.title = name;
            command.run = [this, i] { m_workspace->switchToPage(i); };
            result.append(command);
        }
        return result;
    });

    // 自动化：运行某个流程、停止流程
    m_commandRegistry->addProvider(source, [this] {
        QList<CommandRegistry::Command> result;
        if (m_runner->isRunning())
            return result;  // 同一时间只运行一个流程
        for (const Automation::Flow &flow : m_automation->flows()) {
            CommandRegistry::Command command;
            command.id = QStringLiteral("velix.flow.run:") + flow.id;
            command.category = tr("运行流程");
            command.title = flow.name;
            const QString flowId = flow.id;
            command.run = [this, flowId] { startFlow(flowId); };
            result.append(command);
        }
        return result;
    });
    add(QStringLiteral("flow.stop"), tr("自动化"), tr("停止流程"), [this] { m_runner->stop(); },
        [this] { return m_runner->isRunning(); });

    // 指令：发送侧边栏里保存的某条指令(跟在指令列表里点「发送」一样，流程运行期间照样按设置确认)
    m_commandRegistry->addProvider(source, [this] {
        QList<CommandRegistry::Command> result;
        for (int i = 0; i < m_commands->count(); ++i) {
            const Command &saved = m_commands->at(i);
            CommandRegistry::Command command;
            command.id = QStringLiteral("velix.command.send:") + saved.id;
            command.category = tr("发送指令");
            command.title = saved.group.isEmpty() ? saved.name : saved.group + QStringLiteral(" / ") + saved.name;
            const QString id = saved.id;
            command.run = [this, id] { m_commandPanel->send(id); };
            result.append(command);
        }
        return result;
    });

    // 工具
    add(QStringLiteral("checksum.open"), tr("工具"), tr("校验计算器(CRC)"), [this] { checksumWindow()->showWindow(); });

    // 设置与配置
    add(QStringLiteral("protocols.edit"), tr("设置"), tr("编辑自定义协议"), [this] { editCustomProtocols(); });
    add(QStringLiteral("ai.settings"), tr("设置"), tr("配置 AI 助手"), [this] { openSettingsDialog(true); });
    add(QStringLiteral("config.import"), tr("配置"), tr("导入配置"), [this] { importConfig(); });
    add(QStringLiteral("config.export"), tr("配置"), tr("导出配置"), [this] { exportConfig(); });

    // 最近使用：重启后接着用
    m_commandRegistry->setRecent(QSettings().value(QString::fromLatin1(kRecentKey)).toStringList());
    connect(m_commandRegistry, &CommandRegistry::recentChanged, this, [this] {
        QSettings().setValue(QString::fromLatin1(kRecentKey), m_commandRegistry->recent());
    });

    m_commandPalette = new CommandPalette(m_commandRegistry, this);
}

void MainWindow::openCommandPalette()
{
    if (!m_commandPalette)
        return;
    // 再按一次快捷键：收起(跟 VS Code 一样)
    if (m_commandPalette->isVisible()) {
        m_commandPalette->hide();
        return;
    }
    m_commandPalette->popUp();
}

ChecksumWindow *MainWindow::checksumWindow()
{
    if (!m_checksumWindow)
        m_checksumWindow = new ChecksumWindow(m_files, this);
    return m_checksumWindow;
}
