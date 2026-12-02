#include "ui/consolepanel.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QContextMenuEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSpinBox>
#include <QTextCursor>
#include <QTime>
#include <QTimer>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextBlock>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

#include "comm/streamdecoder.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/terminalscreen.h"
#include "ui/lineending.h"
#include "ui/terminalview.h"
#include "ui/theme.h"
#include "ui/helptext.h"

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
    , m_log(new QPlainTextEdit(this))
    , m_input(new QLineEdit(this))
    , m_lineEnding(new QComboBox(this))
    , m_quietTimer(new QTimer(this))
    , m_idleFlushMs(StreamDecoder::kIdleFlushMs)
{
    m_quietTimer->setSingleShot(true);
    m_quietTimer->setInterval(m_quietMs);

    // 每行的颜色是写进去那一刻按主题定的：换了夜间 / 白天(或在「外观」里改了颜色)，已有的行也换成新颜色
    m_logColors = currentLogColors();
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &ConsolePanel::recolorLog);
    connect(m_quietTimer, &QTimer::timeout, this, &ConsolePanel::flushPending);

    // 等宽字体，设备回的数值能上下对齐
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    m_log->setReadOnly(true);
    m_log->setFont(mono);
    m_log->setMaximumBlockCount(5000);  // 最多保留 5000 行，一直跑也不会越占越多内存
    m_log->setPlaceholderText(tr("设备发来的文字、发出的命令会显示在这里"));
    m_log->setLineWrapMode(QPlainTextEdit::WidgetWidth);  // 侧边栏窄，长的回复折行显示，不用左右滚

    m_input->setFont(mono);
    m_input->setPlaceholderText(tr("输入命令，回车发送"));
    m_input->setToolTip(tr("可以写转义字符：\\r 回车、\\n 换行、\\t Tab、\\0、\\xHH 任意一个字节(比如 \\x1B)、\\\\ 反斜杠本身。\n"
                           "末尾的行尾在右边选。↑ / ↓ 翻发送过的命令"));
    m_input->setClearButtonEnabled(true);
    connect(m_input, &QLineEdit::returnPressed, this, &ConsolePanel::send);
    // 输入框里靠右的小时钟：点开是发送过的命令，点一条直接发。
    // addAction(…, TrailingPosition)：在输入框里面的右端放一个可以点的小图标(跟清空的 ✕ 一样)
    QAction *historyAction = m_input->addAction(
        Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")),
        QLineEdit::TrailingPosition);
    connect(Theme::notifier(), &Theme::Notifier::changed, historyAction, [historyAction] {
        historyAction->setIcon(Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")));
    });
    historyAction->setToolTip(tr("发送过的命令，点一条直接发送"));
    connect(historyAction, &QAction::triggered, this, &ConsolePanel::showHistoryMenu);
    m_input->installEventFilter(this);  // ↑ / ↓ 翻历史(见 eventFilter)

    LineEnding::populate(m_lineEnding);
    // Fixed：侧边栏窄的时候别把它挤扁(\r\n 只剩半截)，要挤就挤中间的空白
    m_lineEnding->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    // 终端：侧边栏这个自己有一块终端屏幕(镜子在 followConsole 里换成显示侧边栏那块)
    m_terminal = new TerminalScreen(24, 80, this);
    m_terminalView = new TerminalView(m_terminal, this);
    m_terminalView->hide();
    m_terminalView->installEventFilter(this);  // 右键菜单(见 eventFilter)
    // 跟正常终端一样：敲的字发给设备，屏幕上显示的全是设备发回来的(设备的回显)
    connect(m_terminal, &TerminalScreen::output, this, &ConsolePanel::terminalInput);

    // 「HEX」：收到的字节按十六进制显示(调二进制协议、看 JustFloat 帧的原始字节用)
    m_hexButton = new QPushButton(QStringLiteral("HEX"), this);
    m_hexButton->setCheckable(true);
    m_hexButton->setToolTip(tr("打开后收到的数据全部按十六进制显示(AA 55 01 …)，二进制波形帧也看得到；关掉回到文字"));
    connect(m_hexButton, &QPushButton::toggled, this, [this](bool on) {
        if (m_source)
            m_source->setHexMode(on);  // 镜子：切本体，它再通知所有镜子
        else
            setHexMode(on);
    });

    // 每秒看一次：上一秒因为太多没显示的行，补一行提示
    m_rateTimer = new QTimer(this);
    connect(m_rateTimer, &QTimer::timeout, this, &ConsolePanel::reportDropped);
    m_rateTimer->start(1000);

    auto *sendButton = new QPushButton(tr("发送"), this);
    m_sendButton = sendButton;
    connect(sendButton, &QPushButton::clicked, this, &ConsolePanel::send);

    auto *clearButton = new QPushButton(tr("清空"), this);
    clearButton->setToolTip(tr("清空收发记录"));
    connect(clearButton, &QPushButton::clicked, this, [this] {
        ConsolePanel *owner = m_source ? m_source : this;
        if (owner->m_terminalMode)
            owner->m_terminal->reset();  // 终端模式：清屏(镜子显示的是同一块，一起清了)
        else if (m_source)
            m_source->clearLog();  // 镜子：清本体那份，它再通知所有镜子
        else
            clearLog();
    });

    // 「文件」：点开是文件区里的文件，选一个就按它设好的方式(YMODEM、XMODEM……)发出去
    auto *fileButton = new QPushButton(tr("文件"), this);
    fileButton->setToolTip(tr("发送文件区里的文件(固件、配置……)"));
    auto *fileMenu = new QMenu(fileButton);
    // aboutToShow：菜单每次弹出来之前发。在这里按文件区现在的内容重新填，增删文件后菜单自然是新的
    connect(fileMenu, &QMenu::aboutToShow, this, [this, fileMenu] {
        fileMenu->clear();  // clear() 会删掉上次建的子菜单(它们的父对象是 fileMenu)
        if (m_files) {
            // 文件夹做成子菜单，跟「文件」标签里一样一层套一层。folders() 已经按树的顺序排好，
            // 父文件夹总在子文件夹前面，所以建子菜单时父菜单一定已经有了
            QHash<QString, QMenu *> menus;  // 文件夹路径 → 它的子菜单；未分类("")就是最外层
            menus.insert(QString(), fileMenu);
            const QStringList folders = m_files->folders();
            for (const QString &folder : folders) {
                if (folder.isEmpty())
                    continue;
                QMenu *parentMenu = menus.value(FileStore::folderParent(folder), fileMenu);
                menus.insert(folder, parentMenu->addMenu(FileStore::folderName(folder)));
            }
            for (int i = 0; i < m_files->count(); ++i) {
                const FileEntry &file = m_files->at(i);
                const QString id = file.id;
                QAction *action = menus.value(file.folder, fileMenu)
                                      ->addAction(file.name);  // 点了弹窗口选传输方式(见 MainWindow::sendFile)
                connect(action, &QAction::triggered, this, [this, id] { emit sendFileRequested(id); });
            }
            // 空文件夹(里面和子文件夹里都没有文件)点开什么都没有，灰掉。倒着查：先查到子文件夹
            for (auto it = folders.crbegin(); it != folders.crend(); ++it) {
                QMenu *menu = it->isEmpty() ? nullptr : menus.value(*it);
                if (!menu)
                    continue;
                bool hasFile = false;
                for (const QAction *action : menu->actions())
                    hasFile = hasFile || action->isEnabled();
                if (!hasFile) {
                    menu->menuAction()->setEnabled(false);
                    menu->setTitle(tr("%1(空)").arg(menu->title()));
                }
            }
        }
        if (!fileMenu->isEmpty())
            fileMenu->addSeparator();
        connect(fileMenu->addAction(tr("添加文件…")), &QAction::triggered, this, &ConsolePanel::addFileRequested);
    });
    fileButton->setMenu(fileMenu);

    // 「指令」：点开是指令台里存好的指令，选一条就发，不用切到「指令」标签
    auto *commandButton = new QPushButton(tr("指令"), this);
    commandButton->setToolTip(tr("发送指令台里存好的指令"));
    auto *commandMenu = new QMenu(commandButton);
    connect(commandMenu, &QMenu::aboutToShow, this, [this, commandMenu] {
        commandMenu->clear();
        for (int i = 0; m_commands && i < m_commands->count(); ++i) {
            const Command &command = m_commands->at(i);
            const QString id = command.id;
            QAction *action = commandMenu->addAction(tr("%1  ·  %2").arg(command.name, command.content));
            connect(action, &QAction::triggered, this, [this, id] { emit sendCommandRequested(id); });
        }
        if (commandMenu->isEmpty())
            commandMenu->addAction(tr("暂无指令，请在「指令」标签中新建"))->setEnabled(false);
    });
    commandButton->setMenu(commandMenu);

    auto *settingsButton = new QToolButton(this);
    settingsButton->setObjectName(QStringLiteral("settingsButton"));  // 样式表里画成跟旁边按钮一样大
    m_settingsButton = settingsButton;
    Theme::setButtonIcon(settingsButton, QStringLiteral("settings"), QStringLiteral("iconText"), 15);
    settingsButton->setToolTip(tr("逐键模式、终端设置"));
    // ⚙ 点开是个小菜单：「终端模式」(打勾 = 开着；用得不多，不在底下常驻一个按钮)、「命令行设置…」。
    // InstantPopup：点一下直接弹出菜单(默认要按住一会儿才弹)
    auto *settingsMenu = new QMenu(settingsButton);
    m_terminalAction = settingsMenu->addAction(tr("逐键模式"));
    m_terminalAction->setCheckable(true);
    m_terminalAction->setToolTip(tr("每按一个键就发给设备，能用设备的命令行(Tab 补全、方向键、Ctrl+C、颜色)。"
                                    "回车、退格发什么在「终端设置…」里设"));
    connect(m_terminalAction, &QAction::toggled, this, [this](bool on) {
        if (m_source)
            m_source->setTerminalMode(on);  // 镜子：切本体，它再通知所有镜子
        else
            setTerminalMode(on);
    });
    settingsMenu->addSeparator();
    // 镜子(工作台上的命令行控件)上点：打开本体的设置，改的是同一份
    settingsMenu->addAction(tr("终端设置…"), this, [this] { (m_source ? m_source : this)->openSettings(this); });
    settingsMenu->setToolTipsVisible(true);
    settingsButton->setMenu(settingsMenu);
    settingsButton->setPopupMode(QToolButton::InstantPopup);

    m_commandButton = commandButton;
    m_fileButton = fileButton;
    m_rowWidgets = {settingsButton, m_hexButton, commandButton, fileButton, clearButton, sendButton};

    // 输入框一行：输入框占满，行尾下拉框在它右边
    auto *inputRow = new QHBoxLayout;
    inputRow->setSpacing(6);
    inputRow->addWidget(m_input, 1);
    inputRow->addWidget(m_lineEnding);

    m_buttonRow = new QHBoxLayout;
    m_buttonRow->addWidget(settingsButton);
    m_buttonRow->addWidget(m_hexButton);
    m_buttonRow->addStretch();
    m_buttonRow->addWidget(commandButton);
    m_buttonRow->addWidget(fileButton);
    m_buttonRow->addWidget(clearButton);
    m_buttonRow->addWidget(sendButton);
    m_extraRow = new QHBoxLayout;  // 平时是空的，空的布局不占地方
    m_extraRow->addStretch();

    auto *layout = new QVBoxLayout(this);
    m_mainLayout = layout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_log, 1);
    layout->addWidget(m_terminalView, 1);  // 跟收发记录同一个位置，两个只显示一个
    layout->addLayout(inputRow);
    layout->addLayout(m_buttonRow);
    layout->addLayout(m_extraRow);
}

void ConsolePanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    arrangeButtons();
}

// 排成一行要多宽：每个按钮想要的宽度(sizeHint)加上按钮之间的间距。
// 比现在的宽度大就分两行。侧边栏可以拉得很窄，工作台上的命令行控件也可能很窄，这样哪种都放得下
void ConsolePanel::arrangeButtons()
{
    // 窄的时候挪到第二行的：HEX、指令、文件(第一行留 ⚙、清空、发送)
    const QList<QWidget *> movable = {m_hexButton, m_commandButton, m_fileButton};
    int oneRow = 0;
    int shown = 0;
    for (QWidget *widget : std::as_const(m_rowWidgets)) {
        if (widget->isVisibleTo(this) || movable.contains(widget)) {
            oneRow += widget->sizeHint().width();
            ++shown;
        }
    }
    oneRow += (shown - 1) * m_buttonRow->spacing();
    const bool twoRows = width() < oneRow;
    if (twoRows == m_twoRows)
        return;
    m_twoRows = twoRows;

    // 一个控件同一时间只能在一个布局里：从这边拿出来，放进那边
    for (QWidget *widget : movable) {
        m_buttonRow->removeWidget(widget);
        m_extraRow->removeWidget(widget);
    }
    if (twoRows) {
        for (int i = 0; i < movable.size(); ++i)
            m_extraRow->insertWidget(i, movable[i]);  // 第二行靠左：HEX、指令、文件
    } else {
        // 放回第一行：⚙、HEX、弹簧、指令、文件、清空、发送
        m_buttonRow->insertWidget(1, m_hexButton);
        m_buttonRow->insertWidget(3, m_commandButton);
        m_buttonRow->insertWidget(4, m_fileButton);
    }
}

void ConsolePanel::appendReceived(const QString &line)
{
    appendReceivedText(line, true);
}

void ConsolePanel::appendReceivedText(const QString &text, bool lineEnded)
{
    logReceived(text, lineEnded);  // 记日志在显示之前：HEX 模式、显示不过来时也照记
    if (m_hexMode)
        return;  // HEX 模式：收到的东西由 appendReceivedBytes 按字节显示，文字不再另外显示一遍
    if (!m_lineOpen && !allowReceivedLine()) {
        if (m_quietMs > 0)
            m_quietTimer->start();
        return;  // 这一秒显示太多了：先不显示(数据照常收到)，每秒补一行提示
    }
    if (m_lineOpen) {
        // 接在最后一行后面。QTextCursor：文档里的"光标"，移到末尾插入文字，跟在编辑器里打字一样
        appendToLastLine(text);
    } else if (!text.isEmpty() || !lineEnded) {
        // 设备的输出马上显示，不排队
        writeLine(timeText(), QStringLiteral("←"),
                  Theme::color(QStringLiteral("consoleReceived")), text);
    }
    m_lineOpen = !lineEnded;
    if (m_quietMs > 0)
        m_quietTimer->start();  // 设备正在打印：重新计时，这期间上位机的提示先攒着
}

// 收到的文字拼成整行再记。设备一直不换行(Bootloader 一直发 C)时，攒到 4096 个字先记一段
void ConsolePanel::logReceived(const QString &text, bool lineEnded)
{
    if (m_source)
        return;
    m_logPartial += text;
    if (lineEnded || m_logPartial.size() >= 4096) {
        emit logLine(QStringLiteral("←"), m_logPartial);
        m_logPartial.clear();
    }
}

// 发出的、自动化日志、提示：先把设备没换行的半截记掉(跟显示一样，插进别的记录就算那一行结束了)
void ConsolePanel::logOther(const QString &marker, const QString &text)
{
    if (m_source)
        return;
    if (!m_logPartial.isEmpty()) {
        emit logLine(QStringLiteral("←"), m_logPartial);
        m_logPartial.clear();
    }
    emit logLine(marker, text);
}

void ConsolePanel::appendReceivedBytes(const QByteArray &data)
{
    if (!m_hexMode || data.isEmpty())
        return;
    // 一批字节一行(太长就每 32 个字节折一行)，跟收到的先后一致
    const QColor markerColor = Theme::color(QStringLiteral("consoleReceived"));
    const QString time = timeText();
    for (qsizetype i = 0; i < data.size(); i += kHexBytesPerLine) {
        if (!allowReceivedLine())
            continue;
        const QByteArray part = data.mid(i, kHexBytesPerLine);
        writeLine(time, QStringLiteral("←"), markerColor,
                  QString::fromLatin1(part.toHex(' ').toUpper()));
    }
    if (m_quietMs > 0)
        m_quietTimer->start();
}

bool ConsolePanel::allowReceivedLine()
{
    if (m_shownThisSecond < kMaxReceivedLinesPerSecond) {
        ++m_shownThisSecond;
        return true;
    }
    ++m_droppedThisSecond;
    return false;
}

void ConsolePanel::reportDropped()
{
    if (m_droppedThisSecond > 0) {
        const QColor color = Theme::color(QStringLiteral("infoLog"));
        writeLine(timeText(), QStringLiteral("•"), color,
                  tr("收到的太多，这一秒还有 %L1 行没显示(数据照样收到了，示波器、录制不受影响)").arg(m_droppedThisSecond),
                  color);
    }
    m_shownThisSecond = 0;
    m_droppedThisSecond = 0;
}

void ConsolePanel::setHexMode(bool on)
{
    if (on == m_hexMode)
        return;
    m_hexMode = on;
    {
        const QSignalBlocker blocker(m_hexButton);  // 按程序设置按钮状态，不要再触发 toggled
        m_hexButton->setChecked(on);
    }
    m_lineOpen = false;  // 切换时半截的那一行到此为止
    emit hexModeChanged(on);
}

void ConsolePanel::appendSent(const QString &line)
{
    // 发送是"因"，设备接下来的回复是"果"：先把攒着的显示出来，发送马上显示，不排队
    flushPending();
    logOther(QStringLiteral("→"), line);
    writeLine(timeText(), QStringLiteral("→"),
              Theme::color(QStringLiteral("consoleSent")), line);
    noticeInTerminal(QStringLiteral("→ ") + line);
}

// 上位机自己的提示(已连接、传输文件……)：整行用 infoLog 的颜色。只有收发(← →)是普通文字色
void ConsolePanel::appendInfo(const QString &line)
{
    logOther(QStringLiteral("•"), line);
    const QColor color = Theme::color(QStringLiteral("infoLog"));
    appendLine(QStringLiteral("•"), color, line, color);
    noticeInTerminal(line);
}

// 黄色的 ⚙，跟手动收发一眼分开：流程自己发的命令也记在这里(写成「发送：xxx」)
void ConsolePanel::appendAutomation(const QString &line, const QString &level)
{
    logOther(QStringLiteral("⚙"), line);
    // 自动化的日志整行用单独的颜色(配色表里的 automationLog)，跟设备发来的文字一眼分得开。
    // 日志步骤选了颜色(成功 / 错误 / 警告)、流程成功 / 失败那一行：文字换成主题的绿 / 红 / 橙，⚙ 还是自动化的颜色
    const QColor marker = Theme::color(QStringLiteral("automationLog"));
    appendLine(QStringLiteral("⚙"), marker, line, logLevelColor(level));
    noticeInTerminal(QStringLiteral("⚙ ") + line);
}

QHash<QString, QRgb> ConsolePanel::currentLogColors()
{
    static const QStringList keys = {
        QStringLiteral("consoleReceived"), QStringLiteral("consoleSent"), QStringLiteral("consoleTime"),
        QStringLiteral("automationLog"),   QStringLiteral("infoLog"),     QStringLiteral("success"),
        QStringLiteral("danger"),          QStringLiteral("warning"),     QStringLiteral("logBlue"),
        QStringLiteral("logCyan"),         QStringLiteral("logPurple"),   QStringLiteral("logPink"),
        QStringLiteral("logGray"),
    };
    QHash<QString, QRgb> colors;
    for (const QString &key : keys)
        colors.insert(key, Theme::color(key).rgb());
    return colors;
}

void ConsolePanel::recolorLog()
{
    const QHash<QString, QRgb> now = currentLogColors();
    // 旧颜色 → 新颜色(同一个颜色只按第一次出现的换)；用户自定义的 #rrggbb 不在里面，不变
    QHash<QRgb, QColor> change;
    for (auto it = m_logColors.cbegin(); it != m_logColors.cend(); ++it) {
        const QRgb after = now.value(it.key(), it.value());
        if (after != it.value() && !change.contains(it.value()))
            change.insert(it.value(), QColor::fromRgb(after));
    }
    m_logColors = now;
    if (change.isEmpty())
        return;
    // 一段一段(颜色相同的连续文字)看：颜色是旧的就换成新的
    QTextDocument *document = m_log->document();
    QTextCursor cursor(document);
    for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid() || !fragment.charFormat().hasProperty(QTextFormat::ForegroundBrush))
                continue;
            const QRgb old = fragment.charFormat().foreground().color().rgb();
            const auto found = change.constFind(old);
            if (found == change.cend())
                continue;
            cursor.setPosition(fragment.position());
            cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
            QTextCharFormat format;
            format.setForeground(found.value());
            cursor.mergeCharFormat(format);
        }
    }
}

QColor ConsolePanel::logLevelColor(const QString &level)
{
    static const QHash<QString, QString> keys = {
        {QStringLiteral("success"), QStringLiteral("success")}, {QStringLiteral("error"), QStringLiteral("danger")},
        {QStringLiteral("warning"), QStringLiteral("warning")}, {QStringLiteral("blue"), QStringLiteral("logBlue")},
        {QStringLiteral("cyan"), QStringLiteral("logCyan")},    {QStringLiteral("purple"), QStringLiteral("logPurple")},
        {QStringLiteral("pink"), QStringLiteral("logPink")},    {QStringLiteral("gray"), QStringLiteral("logGray")},
    };
    if (keys.contains(level))
        return Theme::color(keys.value(level));
    if (level.startsWith(QLatin1Char('#'))) {  // 用户在调色板里自己选的
        const QColor custom(level);
        if (custom.isValid())
            return custom;
    }
    return Theme::color(QStringLiteral("automationLog"));
}

QList<QPair<QString, QString>> ConsolePanel::logLevelChoices()
{
    return {{QStringLiteral("success"), tr("绿色(成功)")}, {QStringLiteral("error"), tr("红色(错误)")},
            {QStringLiteral("warning"), tr("橙色(警告)")}, {QStringLiteral("blue"), tr("蓝色")},
            {QStringLiteral("cyan"), tr("青色")},           {QStringLiteral("purple"), tr("紫色")},
            {QStringLiteral("pink"), tr("粉色")},           {QStringLiteral("gray"), tr("灰色")}};
}

void ConsolePanel::noticeInTerminal(const QString &text)
{
    if (!m_terminalMode)
        return;  // 普通命令行：记录里看得到，不用另外提示
    m_terminalView->showNotice(text);
    emit terminalNotice(text);
}

// 历史记录存在本体里(几个命令行控件共用一份)：镜子找本体
ConsolePanel *ConsolePanel::owner()
{
    return m_source ? m_source : this;
}

void ConsolePanel::addHistory(const QString &text)
{
    QStringList &history = owner()->m_history;
    history.removeAll(text);  // 发过的再发一次：挪到最上面，不记两遍
    history.prepend(text);
    while (history.size() > kMaxHistory)
        history.removeLast();
    m_historyIndex = -1;
}

void ConsolePanel::sendText(const QString &text)
{
    // 输入框里可以写转义字符：\r、\n、\t、\0、\xHH(任意字节)、\\(反斜杠本身)，发之前换成真正的字节
    emit sendRequested(Command::unescape(text) + m_lineEnding->currentData().toByteArray());
    addHistory(text);
}

void ConsolePanel::showHistoryMenu()
{
    QMenu menu(this);
    const QStringList history = owner()->m_history;
    if (history.isEmpty())
        menu.addAction(tr("暂无发送记录"))->setEnabled(false);
    for (const QString &text : history) {
        // 太长的截断显示；菜单项文字里的 & 会被当成快捷键标记，写成 && 才显示成 &
        QString shown = fontMetrics().elidedText(text, Qt::ElideRight, 360);
        shown.replace(QLatin1Char('&'), QStringLiteral("&&"));
        QAction *action = menu.addAction(shown);
        action->setToolTip(text);
        connect(action, &QAction::triggered, this, [this, text] { sendText(text); });  // 点了直接发，历史里还留着
    }
    if (!history.isEmpty()) {
        menu.addSeparator();
        menu.addAction(tr("清空历史"), this, [this] { owner()->m_history.clear(); });
    }
    menu.setToolTipsVisible(true);
    // 菜单从输入框右下角往下弹(输入框在命令行底部，放不下 Qt 会自己往上弹)
    menu.exec(m_input->mapToGlobal(QPoint(m_input->width(), m_input->height())) - QPoint(menu.sizeHint().width(), 0));
}

// 终端里右键：只有一项「切换回命令行」(终端模式下底下的按钮都藏起来了，靠它切回去)
void ConsolePanel::showTerminalMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    menu.addAction(tr("切换回普通模式"), this, [this] {
        if (m_source)
            m_source->setTerminalMode(false);  // 镜子：切本体，它再通知所有镜子
        else
            setTerminalMode(false);
    });
    menu.exec(globalPos);
}

// 输入框里按 ↑：上一条发过的命令；↓：下一条，翻到底回到空白。跟终端里翻历史一样
// 终端屏幕上右键：弹出上面那个菜单
bool ConsolePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_terminalView && event->type() == QEvent::ContextMenu) {
        showTerminalMenu(static_cast<QContextMenuEvent *>(event)->globalPos());
        return true;
    }
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        const QStringList &history = owner()->m_history;
        if ((key == Qt::Key_Up || key == Qt::Key_Down) && !history.isEmpty()) {
            if (key == Qt::Key_Up)
                m_historyIndex = qMin(m_historyIndex + 1, int(history.size()) - 1);
            else
                m_historyIndex = qMax(m_historyIndex - 1, -1);
            m_input->setText(m_historyIndex >= 0 ? history.at(m_historyIndex) : QString());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ConsolePanel::send()
{
    const QString text = m_input->text();
    if (text.isEmpty())
        return;
    sendText(text);
    m_input->clear();
}

void ConsolePanel::setQuietMs(int ms)
{
    m_quietMs = qMax(0, ms);
    m_quietTimer->setInterval(m_quietMs);
    if (m_quietMs == 0) {  // 改成不攒了：正在攒的马上显示
        m_quietTimer->stop();
        flushPending();
    }
}

void ConsolePanel::setIdleFlushMs(int ms)
{
    m_idleFlushMs = qMax(0, ms);
    emit idleFlushMsChanged(m_idleFlushMs);
}

QJsonObject ConsolePanel::saveSettings() const
{
    const char *time = m_timeFormat == TimeFormat::Seconds ? "s" : m_timeFormat == TimeFormat::None ? "none" : "ms";
    const char *enter = m_terminal->enter() == TerminalScreen::Enter::CRLF ? "\r\n"
                        : m_terminal->enter() == TerminalScreen::Enter::LF ? "\n"
                                                                            : "\r";
    const QJsonObject terminal{{"on", m_terminalMode},
                               {"enter", enter},
                               {"backspace", m_terminal->backspace() == TerminalScreen::Backspace::Bs ? "bs" : "del"}};
    return {{"quietMs", m_quietMs}, {"idleFlushMs", m_idleFlushMs}, {"time", time}, {"terminal", terminal},
            {"hex", m_hexMode}, {"history", QJsonArray::fromStringList(m_history)}};
}

void ConsolePanel::loadSettings(const QJsonObject &json)
{
    setQuietMs(json.value("quietMs").toInt(kDefaultQuietMs));
    setIdleFlushMs(json.value("idleFlushMs").toInt(StreamDecoder::kIdleFlushMs));
    const QString time = json.value("time").toString();
    m_timeFormat = time == QLatin1String("s")      ? TimeFormat::Seconds
                   : time == QLatin1String("none") ? TimeFormat::None
                                                   : TimeFormat::Milliseconds;
    // 终端(老布局没有这一项：默认关着，回车 \r、退格 DEL。以前的 localEcho 已经去掉，读到也不管)
    const QJsonObject terminal = json.value("terminal").toObject();
    const QString enter = terminal.value("enter").toString(QStringLiteral("\r"));
    m_terminal->setEnter(enter == QLatin1String("\r\n") ? TerminalScreen::Enter::CRLF
                         : enter == QLatin1String("\n")  ? TerminalScreen::Enter::LF
                                                          : TerminalScreen::Enter::CR);
    m_terminal->setBackspace(terminal.value("backspace").toString() == QLatin1String("bs") ? TerminalScreen::Backspace::Bs
                                                                                           : TerminalScreen::Backspace::Del);
    setTerminalMode(terminal.value("on").toBool(false));
    setHexMode(json.value("hex").toBool(false));  // 老布局没有这一项：文字显示
    m_history.clear();  // 发送过的命令(老布局没有：空的)
    for (const QJsonValue &value : json.value("history").toArray()) {
        if (m_history.size() < kMaxHistory && !value.toString().isEmpty())
            m_history.append(value.toString());
    }
}

// 设置窗口很小，就地搭一个 QDialog，不单独写一个类。
// exec()：弹出来等用户点完按钮才返回(模态)，返回值说明点的是保存还是取消
void ConsolePanel::openSettings(QWidget *anchor)
{
    // 本体是藏起来的，以它为父窗口的话对话框会弹到屏幕角落；以点 ⚙ 的那个(看得见的)为父窗口
    QDialog dialog(anchor ? anchor : this);
    dialog.setWindowTitle(tr("终端设置"));

    auto *quiet = new QSpinBox(&dialog);
    quiet->setRange(0, 5000);
    quiet->setSingleStep(10);
    quiet->setSuffix(QStringLiteral(" ms"));
    quiet->setSpecialValueText(tr("立即显示"));  // 0 显示成这几个字
    quiet->setValue(m_quietMs);

    auto *idle = new QSpinBox(&dialog);
    idle->setRange(0, 5000);
    idle->setSingleStep(10);
    idle->setSuffix(QStringLiteral(" ms"));
    idle->setSpecialValueText(tr("等待换行"));
    idle->setValue(m_idleFlushMs);

    auto hint = [&dialog](const QString &text) {
        auto *label = new QLabel(text, &dialog);
        label->setProperty("role", "note");
        label->setWordWrap(true);
        HelpText::attach(label);
        return label;
    };

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel
                                             | QDialogButtonBox::RestoreDefaults, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    QPushButton *defaults = buttons->button(QDialogButtonBox::RestoreDefaults);
    defaults->setText(tr("恢复默认"));
    auto *time = new QComboBox(&dialog);
    time->addItem(tr("时:分:秒.毫秒"), int(TimeFormat::Milliseconds));
    time->addItem(tr("时:分:秒"), int(TimeFormat::Seconds));
    time->addItem(tr("不显示"), int(TimeFormat::None));
    time->setCurrentIndex(time->findData(int(m_timeFormat)));

    // 终端模式的三个选项：设备那边的命令行习惯不一样，不对的话回车不执行、退格删不掉
    auto *enter = new QComboBox(&dialog);
    enter->addItem(QStringLiteral("\\r"), int(TerminalScreen::Enter::CR));
    enter->addItem(QStringLiteral("\\r\\n"), int(TerminalScreen::Enter::CRLF));
    enter->addItem(QStringLiteral("\\n"), int(TerminalScreen::Enter::LF));
    enter->setCurrentIndex(enter->findData(int(m_terminal->enter())));
    auto *backspace = new QComboBox(&dialog);
    backspace->addItem(tr("DEL (0x7F)"), int(TerminalScreen::Backspace::Del));
    backspace->addItem(tr("BS (0x08)"), int(TerminalScreen::Backspace::Bs));
    backspace->setCurrentIndex(backspace->findData(int(m_terminal->backspace())));

    connect(defaults, &QPushButton::clicked, &dialog, [quiet, idle, time, enter, backspace] {
        quiet->setValue(kDefaultQuietMs);
        idle->setValue(StreamDecoder::kIdleFlushMs);
        time->setCurrentIndex(0);
        enter->setCurrentIndex(0);
        backspace->setCurrentIndex(0);
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("行首时间戳"), time);
    form->addRow(hint(tr("侧边栏窄的时候可以只显示到秒，或者不显示。只影响之后的新记录")));
    form->addRow(tr("输出静默等待时间"), quiet);
    form->addRow(hint(tr("设备连续打印时(启动信息、菜单)，上位机的提示和流程日志先攒着，"
                         "设备停了这么久再显示，不插在中间。要比设备两行之间的间隔长。")));
    form->addRow(tr("未换行文本刷新延迟"), idle);
    form->addRow(hint(tr("设备发了文字但一直不换行(比如 Bootloader 一直发 C、提示符 \"> \")，"
                         "停了这么久就先显示出来，规则和流程也能等到它。")));
    form->addRow(tr("逐键模式回车发送"), enter);
    form->addRow(tr("逐键模式退格发送"), backspace);
    form->addRow(hint(tr("逐键模式下用。大多数设备(Linux、RT-Thread、Bootloader)用默认就行；"
                         "回车没反应试 \\r\\n，退格删不掉试 BS。"
                         "敲的字看不到说明设备不回显，这种设备用普通模式(关掉「逐键模式」)更合适。")));
    form->addRow(buttons);
    dialog.setMinimumWidth(440);

    if (dialog.exec() != QDialog::Accepted)
        return;
    setQuietMs(quiet->value());
    setIdleFlushMs(idle->value());
    m_timeFormat = TimeFormat(time->currentData().toInt());
    m_terminal->setEnter(TerminalScreen::Enter(enter->currentData().toInt()));
    m_terminal->setBackspace(TerminalScreen::Backspace(backspace->currentData().toInt()));
}

void ConsolePanel::appendLine(const QString &marker, const QColor &markerColor, const QString &text,
                              const QColor &textColor)
{
    const QString time = timeText();  // 记下实际发生的时间
    if (m_quietTimer->isActive()) {
        m_pending.append({time, marker, markerColor, text, textColor});  // 设备还在打印：攒着，打完再显示
        return;
    }
    flushPending();
    writeLine(time, marker, markerColor, text, textColor);
}

void ConsolePanel::flushPending()
{
    // std::exchange：拿出攒着的，同时清空。写的过程中不会再往里加，但这样写更稳妥
    const QList<PendingLine> pending = std::exchange(m_pending, {});
    for (const PendingLine &line : pending)
        writeLine(line.time, line.marker, line.color, line.text, line.textColor);
}

// 直接用 QTextCursor + QTextCharFormat 写入一行：保留连续空格和 Tab，免去 HTML 转义与解析开销，
// 主题切换时 recolorLog() 同样按 ForegroundBrush 换色
void ConsolePanel::insertLine(const QString &time, const QString &marker, const QColor &markerColor, const QString &text,
                              const QColor &textColor)
{
    QScrollBar *vbar = m_log->verticalScrollBar();
    const bool atBottom = !vbar || vbar->value() >= vbar->maximum() - 2;
    QTextDocument *document = m_log->document();
    QTextCursor cursor(document);
    cursor.movePosition(QTextCursor::End);
    cursor.beginEditBlock();
    if (!document->isEmpty())
        cursor.insertBlock();
    if (!time.isEmpty()) {
        QTextCharFormat timeFmt;
        timeFmt.setForeground(Theme::color(QStringLiteral("consoleTime")));
        cursor.insertText(time + QLatin1Char(' '), timeFmt);
    }
    QTextCharFormat markerFmt;
    if (markerColor.isValid())
        markerFmt.setForeground(markerColor);
    cursor.insertText(marker + QLatin1Char(' '), markerFmt);
    QTextCharFormat textFmt;
    if (textColor.isValid())
        textFmt.setForeground(textColor);
    cursor.insertText(text, textFmt);
    cursor.endEditBlock();
    if (atBottom && vbar)
        vbar->setValue(vbar->maximum());
}

void ConsolePanel::writeLine(const QString &time, const QString &marker, const QColor &markerColor, const QString &text,
                             const QColor &textColor)
{
    m_lineOpen = false;  // 中间插进来别的(发出的命令、提示)：设备那半截行到此为止，后面的另起一行
    insertLine(time, marker, markerColor, text, textColor);
    emit lineWritten(time, marker, markerColor, text, textColor);
}

QString ConsolePanel::timeText() const
{
    switch (m_timeFormat) {
    case TimeFormat::Seconds:
        return QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    case TimeFormat::None:
        return {};
    case TimeFormat::Milliseconds:
        break;
    }
    return QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
}

void ConsolePanel::appendToLastLine(const QString &text)
{
    // 接在最后一行后面。QTextCursor：文档里的"光标"，移到末尾插入文字，跟在编辑器里打字一样
    QTextCursor cursor(m_log->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
    emit textAppended(text);
}

void ConsolePanel::setTerminalMode(bool on)
{
    if (on == m_terminalMode)
        return;
    m_terminalMode = on;
    {
        const QSignalBlocker blocker(m_terminalAction);  // 按程序设置勾选状态，不要再触发 toggled
        m_terminalAction->setChecked(on);
    }
    // 终端模式：收发记录、输入框、行尾、发送都藏起来(打字直接在终端里)；指令、文件照样能用
    m_log->setVisible(!on);
    m_input->setVisible(!on);
    m_lineEnding->setVisible(!on);
    m_sendButton->setVisible(!on);
    m_terminalView->setVisible(on);
    // 终端模式跟真的终端一样，底下那排按钮也全藏起来，只剩终端屏幕；按钮的功能在终端里右键(见 eventFilter)
    for (QWidget *widget : std::as_const(m_rowWidgets))
        widget->setVisible(!on);
    if (on)
        m_terminalView->setFocus();
    arrangeButtons();
    emit terminalModeChanged(on);
}

void ConsolePanel::feedTerminal(const QByteArray &data)
{
    m_terminal->feed(data);
}

void ConsolePanel::focusTerminal()
{
    if (m_terminalMode && m_terminalView->isVisible())
        m_terminalView->setFocus();
    emit terminalFocusRequested();
}

void ConsolePanel::clearLog()
{
    m_log->clear();
    emit logCleared();
}

QByteArray ConsolePanel::lineEnding() const
{
    return m_lineEnding->currentData().toByteArray();
}

void ConsolePanel::setLineEnding(const QByteArray &ending)
{
    const int index = m_lineEnding->findData(ending);
    if (index >= 0)
        m_lineEnding->setCurrentIndex(index);
}

void ConsolePanel::followConsole(ConsolePanel *source)
{
    m_source = source;
    m_files = source->m_files;
    m_commands = source->m_commands;

    // 先把侧边栏已有的记录照抄过来，以后它写一行这边也写一行
    m_log->document()->setHtml(source->m_log->document()->toHtml());
    m_log->moveCursor(QTextCursor::End);
    // 镜子里不再加工(不攒、不加时间)，照着显示就行。这里的 lambda 写的是镜子自己的 m_log，
    // 不能调 appendToLastLine / clearLog，那两个还会再发信号
    connect(source, &ConsolePanel::lineWritten, this, &ConsolePanel::insertLine);
    connect(source, &ConsolePanel::textAppended, this, [this](const QString &text) {
        QTextCursor cursor(m_log->document());
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(text);
    });
    connect(source, &ConsolePanel::logCleared, m_log, &QPlainTextEdit::clear);

    // 镜子上的发送、发文件、发指令：信号直接连信号，等于本体发出来的，主窗口那边的连线不用改
    connect(this, &ConsolePanel::sendRequested, source, &ConsolePanel::sendRequested);
    connect(this, &ConsolePanel::sendFileRequested, source, &ConsolePanel::sendFileRequested);
    connect(this, &ConsolePanel::sendCommandRequested, source, &ConsolePanel::sendCommandRequested);
    connect(this, &ConsolePanel::addFileRequested, source, &ConsolePanel::addFileRequested);

    // 终端：换成显示侧边栏那块屏幕，模式跟着侧边栏切
    auto *view = new TerminalView(source->m_terminal, this);
    m_mainLayout->replaceWidget(m_terminalView, view);
    m_terminalView->deleteLater();
    m_terminalView = view;
    m_terminalView->setVisible(false);
    m_terminalView->installEventFilter(this);  // 右键菜单(见 eventFilter)
    connect(source, &ConsolePanel::terminalModeChanged, this, &ConsolePanel::setTerminalMode);
    connect(source, &ConsolePanel::terminalNotice, this, [this](const QString &text) { m_terminalView->showNotice(text); });
    connect(source, &ConsolePanel::terminalFocusRequested, this, [this] {
        if (m_terminalMode && m_terminalView->isVisible())
            m_terminalView->setFocus();
    });
    setTerminalMode(source->m_terminalMode);
    // HEX：按钮状态跟着本体(显示的内容本来就是照抄它的)
    connect(source, &ConsolePanel::hexModeChanged, this, &ConsolePanel::setHexMode);
    setHexMode(source->m_hexMode);
}
