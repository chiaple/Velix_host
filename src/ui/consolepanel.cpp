#include "ui/consolepanel.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>

#include "comm/streamdecoder.h"
#include "data/commandstore.h"
#include "data/terminalscreen.h"
#include "ui/helptext.h"
#include "ui/sendmenus.h"
#include "ui/terminalview.h"

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
    , m_terminal(new TerminalScreen(24, 80, this))
    , m_terminalView(new TerminalView(m_terminal, this))
    , m_idleFlushMs(StreamDecoder::kIdleFlushMs)
{
    // 跟正常终端一样：敲的字直接发给设备，屏幕上显示的全是设备发回来的内容与控制序列
    connect(m_terminal, &TerminalScreen::output, this, &ConsolePanel::terminalInput);

    m_box = new QFrame(this);
    m_box->setObjectName(QStringLiteral("consoleBox"));
    m_boxLayout = new QVBoxLayout(m_box);
    m_boxLayout->setContentsMargins(2, 2, 2, 2);
    m_boxLayout->setSpacing(0);
    m_boxLayout->addWidget(m_terminalView, 1);
    bindTerminalView(m_terminalView);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_box, 1);
}

void ConsolePanel::bindTerminalView(TerminalView *view)
{
    m_terminalView = view;
    setFocusProxy(view);
    view->installEventFilter(this);
    connect(view, &TerminalView::focusChanged, this, &ConsolePanel::updateFocusFrame);
    updateFocusFrame(view->hasFocus());
}

void ConsolePanel::updateFocusFrame(bool focused)
{
    if (!m_box || m_box->property("focused").toBool() == focused)
        return;
    m_box->setProperty("focused", focused);
    m_box->style()->unpolish(m_box);
    m_box->style()->polish(m_box);
}

// 真实终端右键菜单：复制、粘贴、全选、发送指令/文件、清屏、终端设置
void ConsolePanel::showContextMenu(const QPoint &globalPos)
{
    ConsolePanel *main = owner();
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);

    QAction *copyAct = menu->addAction(tr("复制"), m_terminalView, &TerminalView::copySelection);
    copyAct->setEnabled(m_terminalView->hasSelection());
#ifdef Q_OS_MACOS
    copyAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
#else
    copyAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));
#endif

    QAction *pasteAct = menu->addAction(tr("粘贴"), m_terminalView, &TerminalView::pasteClipboard);
    pasteAct->setEnabled(!QGuiApplication::clipboard()->text().isEmpty());
#ifdef Q_OS_MACOS
    pasteAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+V")));
#else
    pasteAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+V")));
#endif

    menu->addAction(tr("全选"), m_terminalView, &TerminalView::selectAll);
    menu->addSeparator();
    SendMenus::fillCommands(menu->addMenu(tr("发送指令")), this);
    SendMenus::fillFiles(menu->addMenu(tr("发送文件")), this);
    menu->addSeparator();
    menu->addAction(tr("清屏"), this, [main] { main->clearLog(); });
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
    logReceived(text, lineEnded);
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

// 发出的、自动化日志、提示：先把设备没换行的半截记掉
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
}

void ConsolePanel::setHexMode(bool on)
{
    if (on == m_hexMode)
        return;
    m_hexMode = on;
    emit hexModeChanged(on);
}

void ConsolePanel::appendSent(const QString &line)
{
    if (!m_source)
        emit sentShown(line);
    logOther(QStringLiteral("→"), line);
    noticeInTerminal(QStringLiteral("→ ") + line);
}

void ConsolePanel::appendInfo(const QString &line)
{
    logOther(QStringLiteral("•"), line);
    noticeInTerminal(line);
}

void ConsolePanel::appendAutomation(const QString &line, const QString &level)
{
    logOther(QStringLiteral("⚙"), line);
    noticeInTerminal(QStringLiteral("⚙ ") + line);
    emit automationShown(line, level);
}

void ConsolePanel::noticeInTerminal(const QString &text)
{
    if (m_terminalView)
        m_terminalView->showNotice(text);
    emit terminalNotice(text);
}

void ConsolePanel::showTerminalNotice(const QString &text)
{
    noticeInTerminal(text);
}

ConsolePanel *ConsolePanel::owner()
{
    return m_source ? m_source : this;
}

void ConsolePanel::addHistory(const QString &text)
{
    QStringList &history = owner()->m_history;
    history.removeAll(text);
    history.prepend(text);
    while (history.size() > kMaxHistory)
        history.removeLast();
}

void ConsolePanel::sendText(const QString &text)
{
    sendLine(text, m_lineEnding);
}

void ConsolePanel::sendLine(const QString &text, const QByteArray &lineEnding)
{
    emit owner()->sendRequested(Command::unescape(text) + lineEnding);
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

void ConsolePanel::fillHistoryMenu(QMenu *menu)
{
    const QStringList history = owner()->m_history;
    if (history.isEmpty())
        menu->addAction(tr("暂无发送记录"))->setEnabled(false);
    for (const QString &text : history) {
        QString shown = fontMetrics().elidedText(text, Qt::ElideRight, 360);
        shown.replace(QLatin1Char('&'), QStringLiteral("&&"));
        QAction *action = menu->addAction(shown);
        action->setToolTip(text);
        connect(action, &QAction::triggered, this, [this, text] { sendText(text); });
    }
    if (!history.isEmpty()) {
        menu->addSeparator();
        menu->addAction(tr("清空发送记录"), this, [this] { clearHistory(); });
    }
    menu->setToolTipsVisible(true);
}

bool ConsolePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_terminalView && event->type() == QEvent::ContextMenu) {
        if (m_terminalView->screen() && m_terminalView->screen()->mouseReporting()
            && !(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier)) {
            return false;  // 远端程序开启鼠标报告时让其处理右键，按住 Shift + 右键仍可打开菜单
        }
        showContextMenu(static_cast<QContextMenuEvent *>(event)->globalPos());
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void ConsolePanel::setQuietMs(int ms)
{
    m_quietMs = qMax(0, ms);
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
    const QJsonObject terminal{{"on", true},
                               {"enter", enter},
                               {"backspace", m_terminal->backspace() == TerminalScreen::Backspace::Bs ? "bs" : "del"},
                               {"implicitCr", m_terminal->implicitCr()}};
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
    const QJsonObject terminal = json.value("terminal").toObject();
    const QString enter = terminal.value("enter").toString(QStringLiteral("\r"));
    m_terminal->setEnter(enter == QLatin1String("\r\n") ? TerminalScreen::Enter::CRLF
                         : enter == QLatin1String("\n")  ? TerminalScreen::Enter::LF
                                                          : TerminalScreen::Enter::CR);
    m_terminal->setBackspace(terminal.value("backspace").toString() == QLatin1String("bs") ? TerminalScreen::Backspace::Bs
                                                                                           : TerminalScreen::Backspace::Del);
    m_terminal->setImplicitCr(terminal.value("implicitCr").toBool(false));
    m_terminalMode = true;
    setHexMode(json.value("hex").toBool(false));
    m_history.clear();
    for (const QJsonValue &value : json.value("history").toArray()) {
        if (m_history.size() < kMaxHistory && !value.toString().isEmpty())
            m_history.append(value.toString());
    }
}

void ConsolePanel::openSettings(QWidget *anchor)
{
    QDialog dialog(anchor ? anchor : this);
    dialog.setWindowTitle(tr("终端设置"));

    auto hint = [&dialog](const QString &text) {
        auto *label = new QLabel(text, &dialog);
        label->setProperty("role", "note");
        label->setWordWrap(true);
        HelpText::attach(label);
        return label;
    };

    auto *enter = new QComboBox(&dialog);
    enter->addItem(QStringLiteral("\\r"), int(TerminalScreen::Enter::CR));
    enter->addItem(QStringLiteral("\\r\\n"), int(TerminalScreen::Enter::CRLF));
    enter->addItem(QStringLiteral("\\n"), int(TerminalScreen::Enter::LF));
    enter->setCurrentIndex(enter->findData(int(m_terminal->enter())));

    auto *backspace = new QComboBox(&dialog);
    backspace->addItem(tr("DEL (0x7F)"), int(TerminalScreen::Backspace::Del));
    backspace->addItem(tr("BS (0x08)"), int(TerminalScreen::Backspace::Bs));
    backspace->setCurrentIndex(backspace->findData(int(m_terminal->backspace())));

    auto *implicitCr = new QCheckBox(tr("收到换行(\\n)时自动回车"), &dialog);
    implicitCr->setChecked(m_terminal->implicitCr());

    auto *idle = new QSpinBox(&dialog);
    idle->setRange(0, 5000);
    idle->setSingleStep(10);
    idle->setSuffix(QStringLiteral(" ms"));
    idle->setSpecialValueText(tr("等待换行"));
    idle->setValue(m_idleFlushMs);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel
                                             | QDialogButtonBox::RestoreDefaults, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    QPushButton *defaults = buttons->button(QDialogButtonBox::RestoreDefaults);
    defaults->setText(tr("恢复默认"));

    connect(defaults, &QPushButton::clicked, &dialog, [enter, backspace, implicitCr, idle] {
        enter->setCurrentIndex(0);
        backspace->setCurrentIndex(0);
        implicitCr->setChecked(false);
        idle->setValue(StreamDecoder::kIdleFlushMs);
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("回车键发送"), enter);
    form->addRow(tr("退格键发送"), backspace);
    form->addRow(tr("收到 LF 自动回车"), implicitCr);
    form->addRow(hint(tr("勾选后把单独的 \\n 当作 \\r\\n 显示，解决部分单片机仅发 \\n 时文字阶梯错位的问题；"
                         "连接 SSH / Linux 时保持不勾选即可。")));
    form->addRow(tr("未换行文本刷新延迟"), idle);
    form->addRow(hint(tr("用于串口助手、触发规则与流程匹配：设备持续不换行时，停顿超过此时长即先行输出。")));
    form->addRow(buttons);
    dialog.setMinimumWidth(440);

    if (dialog.exec() != QDialog::Accepted)
        return;
    m_terminal->setEnter(TerminalScreen::Enter(enter->currentData().toInt()));
    m_terminal->setBackspace(TerminalScreen::Backspace(backspace->currentData().toInt()));
    m_terminal->setImplicitCr(implicitCr->isChecked());
    setIdleFlushMs(idle->value());
}

void ConsolePanel::setTerminalMode(bool)
{
    m_terminalMode = true;
}

void ConsolePanel::feedTerminal(const QByteArray &data)
{
    if (m_terminal)
        m_terminal->feed(data);
}

void ConsolePanel::focusTerminal()
{
    if (m_terminalView && m_terminalView->isVisible())
        m_terminalView->setFocus();
    emit terminalFocusRequested();
}

void ConsolePanel::clearLog()
{
    ConsolePanel *main = owner();
    if (main->m_terminal)
        main->m_terminal->reset();
    if (m_terminalView) {
        m_terminalView->clearSelection();
        m_terminalView->scrollToBottom();
    }
    emit main->logCleared();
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

    connect(this, &ConsolePanel::sendRequested, source, &ConsolePanel::sendRequested);
    connect(this, &ConsolePanel::sendFileRequested, source, &ConsolePanel::sendFileRequested);
    connect(this, &ConsolePanel::sendCommandRequested, source, &ConsolePanel::sendCommandRequested);
    connect(this, &ConsolePanel::addFileRequested, source, &ConsolePanel::addFileRequested);

    TerminalScreen *oldScreen = m_terminal;
    m_terminal = source->m_terminal;
    if (oldScreen && oldScreen->parent() == this) {
        oldScreen->disconnect(this);
        oldScreen->setParent(nullptr);
        oldScreen->deleteLater();
    }

    auto *view = new TerminalView(source->m_terminal, m_box);
    TerminalView *oldView = m_terminalView;
    m_boxLayout->replaceWidget(oldView, view);
    oldView->hide();
    oldView->setParent(nullptr);
    oldView->deleteLater();
    bindTerminalView(view);

    connect(source, &ConsolePanel::terminalNotice, this, [this](const QString &text) {
        if (m_terminalView)
            m_terminalView->showNotice(text);
    });
    connect(source, &ConsolePanel::terminalFocusRequested, this, [this] {
        if (m_terminalView && m_terminalView->isVisible())
            m_terminalView->setFocus();
    });
    connect(source, &ConsolePanel::logCleared, this, [this] {
        if (m_terminalView) {
            m_terminalView->clearSelection();
            m_terminalView->scrollToBottom();
        }
    });
    connect(source, &ConsolePanel::hexModeChanged, this, &ConsolePanel::setHexMode);
    setHexMode(source->m_hexMode);
}
