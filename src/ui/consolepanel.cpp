#include "ui/consolepanel.h"
#include "ui/loglevel.h"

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
#include "ui/terminalview.h"
#include "ui/theme.h"
#include "ui/helptext.h"
#include "ui/sendmenus.h"

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
    , m_log(new QPlainTextEdit(this))
    , m_input(new QLineEdit(this))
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
    m_log->setObjectName(QStringLiteral("consoleLog"));
    m_log->setContextMenuPolicy(Qt::CustomContextMenu);  // 右键：复制 + HEX、逐键模式、清空、设置(见 showContextMenu)
    connect(m_log, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) { showContextMenu(m_log->viewport()->mapToGlobal(pos)); });

    // 提示行：跟正常终端一样，在输出下面直接打字，回车发送(行尾在右键菜单里选)
    m_input->setObjectName(QStringLiteral("consolePrompt"));
    m_input->setFont(mono);
    m_input->setPlaceholderText(tr("输入命令，回车发送"));
    m_input->setToolTip(tr("可以写转义字符：\\r 回车、\\n 换行、\\t Tab、\\0、\\xHH 任意一个字节(例如 \\x1B)、\\\\ 反斜杠本身。\n"
                           "末尾的行尾在右键菜单「行尾」中选择。↑ / ↓ 翻发送过的命令"));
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

    // 终端：侧边栏这个自己有一块终端屏幕(镜子在 followConsole 里换成显示侧边栏那块)
    m_terminal = new TerminalScreen(24, 80, this);
    m_terminalView = new TerminalView(m_terminal, this);
    m_terminalView->hide();
    m_terminalView->installEventFilter(this);  // 右键菜单(见 eventFilter)
    // 跟正常终端一样：敲的字发给设备，屏幕上显示的全是设备发回来的(设备的回显)
    connect(m_terminal, &TerminalScreen::output, this, &ConsolePanel::terminalInput);

    // 每秒看一次：上一秒因为太多没显示的行，补一行提示
    m_rateTimer = new QTimer(this);
    connect(m_rateTimer, &QTimer::timeout, this, &ConsolePanel::reportDropped);
    m_rateTimer->start(1000);

    // 输出和提示行放在同一个框里，看起来是一块终端
    auto *box = new QFrame(this);
    box->setObjectName(QStringLiteral("consoleBox"));
    auto *boxLayout = new QVBoxLayout(box);
    boxLayout->setContentsMargins(1, 1, 1, 1);
    boxLayout->setSpacing(0);
    auto *promptRow = new QHBoxLayout;
    promptRow->setContentsMargins(8, 0, 0, 0);
    promptRow->setSpacing(0);
    auto *promptMark = new QLabel(QStringLiteral("›"), box);
    promptMark->setObjectName(QStringLiteral("consolePromptMark"));
    promptMark->setFont(mono);
    promptRow->addWidget(promptMark);
    promptRow->addWidget(m_input, 1);
    m_promptRow = new QWidget(box);
    m_promptRow->setLayout(promptRow);
    m_log->setParent(box);
    m_input->setParent(m_promptRow);
    promptMark->setParent(m_promptRow);
    boxLayout->addWidget(m_log, 1);
    boxLayout->addWidget(m_promptRow);
    m_box = box;

    auto *layout = new QVBoxLayout(this);
    m_mainLayout = layout;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(box, 1);
    layout->addWidget(m_terminalView, 1);  // 跟收发记录同一个位置，两个只显示一个
}

// 右键菜单：复制、全选(文字框自带的) + 显示方式、逐键模式、行尾、发送记录、清空、终端设置。
// 逐键模式下终端屏幕上右键也是这个菜单(没有复制那几项)
void ConsolePanel::showContextMenu(const QPoint &globalPos)
{
    ConsolePanel *main = owner();
    QMenu *menu = m_terminalMode ? new QMenu(this) : m_log->createStandardContextMenu();
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (!menu->isEmpty())
        menu->addSeparator();
    if (!m_terminalMode) {
        QAction *hex = menu->addAction(tr("十六进制显示"));
        hex->setCheckable(true);
        hex->setChecked(main->m_hexMode);
        hex->setToolTip(tr("收到的数据全部按十六进制显示(AA 55 01 …)，二进制波形帧也能看到"));
        connect(hex, &QAction::toggled, main, &ConsolePanel::setHexMode);
    }
    QAction *raw = menu->addAction(tr("逐键模式"));
    raw->setCheckable(true);
    raw->setChecked(main->m_terminalMode);
    raw->setToolTip(tr("每按一个键就发给设备，能用设备的命令行(Tab 补全、方向键、Ctrl+C、颜色)。"
                       "回车、退格发送的内容在「终端设置…」中设置"));
    connect(raw, &QAction::toggled, main, &ConsolePanel::setTerminalMode);
    if (!m_terminalMode) {
        QMenu *endings = menu->addMenu(tr("行尾"));
        const QList<QPair<QString, QByteArray>> options = {
            {QStringLiteral("\\r\\n"), QByteArray("\r\n")}, {QStringLiteral("\\n"), QByteArray("\n")},
            {QStringLiteral("\\r"), QByteArray("\r")}, {tr("无"), QByteArray()}};
        for (const auto &[label, ending] : options) {
            QAction *action = endings->addAction(label);
            action->setCheckable(true);
            action->setChecked(m_lineEnding == ending);
            const QByteArray value = ending;
            connect(action, &QAction::triggered, this, [this, value] { setLineEnding(value); });
        }
        QMenu *history = menu->addMenu(tr("发送记录"));
        fillHistoryMenu(history);
    }
    menu->addSeparator();
    SendMenus::fillCommands(menu->addMenu(tr("发送指令")), this);
    SendMenus::fillFiles(menu->addMenu(tr("发送文件")), this);
    menu->addSeparator();
    menu->addAction(tr("清空"), this, [main] {
        if (main->m_terminalMode)
            main->m_terminal->reset();  // 逐键模式：清屏(镜子显示的是同一块，一起清了)
        else
            main->clearLog();  // 清本体那份，它再通知所有镜子
    });
    menu->addAction(tr("终端设置…"), this, [this, main] { main->openSettings(this); });
    menu->setToolTipsVisible(true);
    menu->popup(globalPos);
}

void ConsolePanel::appendReceived(const QString &line)
{
    appendReceivedText(line, true);
}

void ConsolePanel::appendReceivedText(const QString &text, bool lineEnded)
{
    if (!m_source)
        emit receivedTextShown(text, lineEnded);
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
    if (!m_source && !data.isEmpty())
        emit receivedBytesShown(data);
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
    m_lineOpen = false;  // 切换时半截的那一行到此为止
    emit hexModeChanged(on);
}

void ConsolePanel::appendSent(const QString &line)
{
    // 发送是"因"，设备接下来的回复是"果"：先把攒着的显示出来，发送马上显示，不排队
    flushPending();
    if (!m_source)
        emit sentShown(line);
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
    appendLine(QStringLiteral("⚙"), marker, line, LogLevel::color(level));
    noticeInTerminal(QStringLiteral("⚙ ") + line);
    emit automationShown(line, level);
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
    sendLine(text, m_lineEnding);
}

void ConsolePanel::sendLine(const QString &text, const QByteArray &lineEnding)
{
    // 输入框里可以写转义字符：\r、\n、\t、\0、\xHH(任意字节)、\\(反斜杠本身)，发之前换成真正的字节
    emit sendRequested(Command::unescape(text) + lineEnding);
    addHistory(text);
}

QStringList ConsolePanel::history() const
{
    return m_source ? m_source->m_history : m_history;
}

void ConsolePanel::clearHistory()
{
    owner()->m_history.clear();
}

void ConsolePanel::sendBytes(const QByteArray &data, const QString &shown)
{
    emit owner()->manualSendRequested(data, shown);
}

bool ConsolePanel::sendTimed(const QByteArray &data, const QString &shown)
{
    bool ok = false;
    emit owner()->timedSendRequested(data, shown, &ok);
    return ok;
}

void ConsolePanel::requestSendFile(const QString &fileId)
{
    emit sendFileRequested(fileId);
}

void ConsolePanel::requestSendCommand(const QString &commandId)
{
    emit sendCommandRequested(commandId);
}

void ConsolePanel::requestAddFile()
{
    emit addFileRequested();
}

void ConsolePanel::showHistoryMenu()
{
    QMenu menu(this);
    fillHistoryMenu(&menu);
    // 菜单从输入框右下角往下弹(输入框在终端底部，放不下 Qt 会自己往上弹)
    menu.exec(m_input->mapToGlobal(QPoint(m_input->width(), m_input->height())) - QPoint(menu.sizeHint().width(), 0));
}

void ConsolePanel::fillHistoryMenu(QMenu *menu)
{
    const QStringList history = owner()->m_history;
    if (history.isEmpty())
        menu->addAction(tr("暂无发送记录"))->setEnabled(false);
    for (const QString &text : history) {
        // 太长的截断显示；菜单项文字里的 & 会被当成快捷键标记，写成 && 才显示成 &
        QString shown = fontMetrics().elidedText(text, Qt::ElideRight, 360);
        shown.replace(QLatin1Char('&'), QStringLiteral("&&"));
        QAction *action = menu->addAction(shown);
        action->setToolTip(text);
        connect(action, &QAction::triggered, this, [this, text] { sendText(text); });  // 点了直接发，历史里还留着
    }
    if (!history.isEmpty()) {
        menu->addSeparator();
        menu->addAction(tr("清空发送记录"), this, [this] { clearHistory(); });
    }
    menu->setToolTipsVisible(true);
}

// 输入框里按 ↑：上一条发过的命令；↓：下一条，翻到底回到空白。跟终端里翻历史一样
// 终端屏幕上右键：弹出上面那个菜单
bool ConsolePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_terminalView && event->type() == QEvent::ContextMenu) {
        showContextMenu(static_cast<QContextMenuEvent *>(event)->globalPos());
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
    form->addRow(hint(tr("设备发送文本但持续不换行时(例如 Bootloader 持续发送 C、提示符 \"> \")，"
                         "停顿超过此时长即先行显示，规则和流程也可匹配到该内容。")));
    form->addRow(tr("逐键模式回车发送"), enter);
    form->addRow(tr("逐键模式退格发送"), backspace);
    form->addRow(hint(tr("用于逐键模式。大多数设备(Linux、RT-Thread、Bootloader)使用默认值即可；"
                         "回车无响应时可尝试 \\r\\n，退格无法删除时可尝试 BS。"
                         "输入的字符不显示说明设备不回显，此类设备建议使用普通模式(关闭「逐键模式」)。")));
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
    // 逐键模式：收发记录和提示行换成终端屏幕，打字直接在屏幕上；别的功能在屏幕上右键
    m_box->setVisible(!on);
    m_terminalView->setVisible(on);
    if (on)
        m_terminalView->setFocus();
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

void ConsolePanel::setLineEnding(const QByteArray &ending)
{
    static const QList<QByteArray> known = {"\r\n", "\n", "\r", ""};
    if (known.contains(ending))
        m_lineEnding = ending;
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
    // HEX：状态跟着本体(显示的内容本来就是照抄它的)
    connect(source, &ConsolePanel::hexModeChanged, this, &ConsolePanel::setHexMode);
    setHexMode(source->m_hexMode);
}
