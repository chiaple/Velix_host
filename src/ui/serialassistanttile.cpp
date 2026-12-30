#include "ui/serialassistanttile.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidgetAction>

#include "data/commandstore.h"
#include "ui/consolepanel.h"
#include "ui/lineending.h"
#include "ui/loglevel.h"
#include "ui/sendmenus.h"
#include "ui/theme.h"

SerialAssistantTile::SerialAssistantTile(const QString &title, ConsolePanel *console, QWidget *parent)
    : Tile(title, parent)
    , m_console(console)
{
    auto *content = new QWidget(this);
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    // ---- 收发记录 ----
    m_view = new QPlainTextEdit(content);
    m_view->setReadOnly(true);
    m_view->setFont(mono);
    m_view->setMaximumBlockCount(kMaxBlocks);
    m_view->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_view->setPlaceholderText(tr("设备发来的数据、发出的内容会显示在这里"));
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_view, &QPlainTextEdit::customContextMenuRequested, this, &SerialAssistantTile::showViewMenu);

    // ---- 输入框 + 行尾 ----
    m_input = new QLineEdit(content);
    m_input->setFont(mono);
    m_input->setClearButtonEnabled(true);
    m_input->installEventFilter(this);
    QAction *historyAction = m_input->addAction(
        Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")),
        QLineEdit::TrailingPosition);
    connect(Theme::notifier(), &Theme::Notifier::changed, historyAction, [historyAction] {
        historyAction->setIcon(Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")));
    });
    historyAction->setToolTip(tr("发送记录：上下键或滚轮切换，点击指令填入，点击右侧按钮直接发送"));
    connect(m_input, &QLineEdit::textEdited, this, [this] { m_historyIndex = -1; });
    connect(historyAction, &QAction::triggered, this, &SerialAssistantTile::showHistoryMenu);
    connect(m_input, &QLineEdit::returnPressed, this, &SerialAssistantTile::send);

    m_lineEnding = new QComboBox(content);
    LineEnding::populate(m_lineEnding);
    m_lineEnding->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    // ---- 按钮一排：⚙、HEX、(弹簧)、指令、文件、清空、发送 ----
    m_settingsButton = new QToolButton(content);
    m_settingsButton->setObjectName(QStringLiteral("settingsButton"));  // 样式表里画成跟旁边按钮一样大
    Theme::setButtonIcon(m_settingsButton, QStringLiteral("settings"), QStringLiteral("iconText"), 15);
    m_settingsButton->setToolTip(tr("时间戳、十六进制发送、定时发送、收发计数"));
    auto *settingsMenu = new QMenu(m_settingsButton);
    settingsMenu->setToolTipsVisible(true);
    m_timestamp = new QAction(tr("显示时间戳"), this);
    m_timestamp->setCheckable(true);
    m_timestamp->setToolTip(tr("每行前显示接收时间"));
    m_showAutomation = new QAction(tr("显示流程日志"), this);
    m_showAutomation->setCheckable(true);
    m_showAutomation->setChecked(true);
    m_showAutomation->setToolTip(tr("在收发记录中同步显示自动化流程日志(⚙)"));
    m_hexSend = new QAction(tr("十六进制发送"), this);
    m_hexSend->setCheckable(true);
    m_hexSend->setToolTip(tr("按十六进制解析输入内容，例如 AA 55 01 或 0xAA,0x55；不追加行尾"));
    m_timerOn = new QAction(tr("定时发送"), this);
    m_timerOn->setCheckable(true);
    m_timerOn->setToolTip(tr("按设定的间隔重复发送输入框中的内容；未连接时自动停止"));
    connect(settingsMenu, &QMenu::aboutToShow, this, [this, settingsMenu] { fillSettingsMenu(settingsMenu); });
    m_settingsButton->setMenu(settingsMenu);
    m_settingsButton->setPopupMode(QToolButton::InstantPopup);

    m_hexView = new QPushButton(QStringLiteral("HEX"), content);
    m_hexView->setCheckable(true);
    m_hexView->setToolTip(tr("收到的数据按十六进制显示(AA 55 01 …)，只影响此控件，不影响终端"));

    m_commandButton = new QPushButton(tr("指令"), content);
    m_commandButton->setToolTip(tr("发送指令台里保存的指令"));
    auto *commandMenu = new QMenu(m_commandButton);
    connect(commandMenu, &QMenu::aboutToShow, this, [this, commandMenu] { SendMenus::fillCommands(commandMenu, m_console); });
    m_commandButton->setMenu(commandMenu);
    m_fileButton = new QPushButton(tr("文件"), content);
    m_fileButton->setToolTip(tr("发送文件区里的文件(固件、配置……)"));
    auto *fileMenu = new QMenu(m_fileButton);
    connect(fileMenu, &QMenu::aboutToShow, this, [this, fileMenu] { SendMenus::fillFiles(fileMenu, m_console); });
    m_fileButton->setMenu(fileMenu);
    m_clearButton = new QPushButton(tr("清空"), content);
    m_clearButton->setToolTip(tr("清空收发记录"));
    m_sendButton = new QPushButton(tr("发送"), content);
    connect(m_sendButton, &QPushButton::clicked, this, &SerialAssistantTile::send);

    auto *inputRow = new QHBoxLayout;
    inputRow->setSpacing(6);
    inputRow->addWidget(m_input, 1);
    inputRow->addWidget(m_lineEnding);
    m_buttonRow = new QHBoxLayout;
    m_buttonRow->addWidget(m_settingsButton);
    m_buttonRow->addWidget(m_hexView);
    m_buttonRow->addStretch();
    m_buttonRow->addWidget(m_commandButton);
    m_buttonRow->addWidget(m_fileButton);
    m_buttonRow->addWidget(m_clearButton);
    m_buttonRow->addWidget(m_sendButton);
    m_extraRow = new QHBoxLayout;  // 平时是空的，空的布局不占地方
    m_extraRow->addStretch();

    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_view, 1);
    layout->addLayout(inputRow);
    layout->addLayout(m_buttonRow);
    layout->addLayout(m_extraRow);
    setContent(content);

    m_sendTimer = new QTimer(this);
    connect(m_sendTimer, &QTimer::timeout, this, &SerialAssistantTile::sendTimed);
    connect(m_timerOn, &QAction::toggled, this, &SerialAssistantTile::setTimerOn);
    connect(m_hexSend, &QAction::toggled, this, &SerialAssistantTile::updateSendMode);
    // 切换显示方式：已显示的不动，之后的按新方式显示，先换一行
    auto newLine = [this] {
        flush();
        if (!m_atLineStart)
            queue(Kind::Info, QString(), true);
    };
    connect(m_hexView, &QPushButton::toggled, this, newLine);
    connect(m_timestamp, &QAction::toggled, this, newLine);
    connect(m_clearButton, &QPushButton::clicked, this, [this] {
        m_pending.clear();
        m_view->clear();
        m_atLineStart = true;
    });

    m_flushTimer = new QTimer(this);
    m_flushTimer->setSingleShot(true);
    m_flushTimer->setInterval(30);
    connect(m_flushTimer, &QTimer::timeout, this, &SerialAssistantTile::flush);

    connect(console, &ConsolePanel::receivedTextShown, this, &SerialAssistantTile::onReceivedText);
    connect(console, &ConsolePanel::receivedBytesShown, this, &SerialAssistantTile::onReceivedBytes);
    connect(console, &ConsolePanel::sentShown, this, &SerialAssistantTile::onSent);
    connect(console, &ConsolePanel::automationShown, this, &SerialAssistantTile::onAutomation);
    connect(console, &ConsolePanel::sentBytesCounted, this, [this](qsizetype bytes) {
        m_txBytes += bytes;
        updateCounters();
    });

    updateSendMode();
    updateCounters();
}

void SerialAssistantTile::fillSettingsMenu(QMenu *menu)
{
    menu->clear();
    menu->addAction(m_timestamp);
    menu->addAction(m_showAutomation);
    menu->addAction(m_hexSend);
    menu->addSeparator();
    menu->addAction(m_timerOn);
    menu->addAction(tr("定时间隔：%1 ms…").arg(m_timerMs), this, [this] {
        bool ok = false;
        const int ms = QInputDialog::getInt(this, tr("定时发送间隔"), tr("间隔(毫秒)"), m_timerMs, 10, 3600000, 100, &ok);
        if (ok) {
            m_timerMs = ms;
            m_sendTimer->setInterval(ms);
        }
    });
    menu->addSeparator();
    const QLocale locale;
    menu->addAction(tr("已接收 %1 B，已发送 %2 B").arg(locale.toString(m_rxBytes), locale.toString(m_txBytes)))->setEnabled(false);
    menu->addAction(tr("复位计数"), this, [this] {
        m_rxBytes = 0;
        m_txBytes = 0;
        updateCounters();
    });
}

void SerialAssistantTile::onReceivedText(const QString &text, bool lineEnded)
{
    if (!m_hexView->isChecked())
        queue(Kind::Received, text, lineEnded);
}

void SerialAssistantTile::onReceivedBytes(const QByteArray &data)
{
    m_rxBytes += data.size();
    updateCounters();
    if (m_hexView->isChecked())
        queue(Kind::Received, QString::fromLatin1(data.toHex(' ').toUpper()) + QLatin1Char(' '), false);
}

void SerialAssistantTile::onSent(const QString &line)
{
    queue(Kind::Sent, line, true);
}

void SerialAssistantTile::onAutomation(const QString &line, const QString &level)
{
    if (m_showAutomation->isChecked())
        queue(Kind::Automation, line, true, level);
}

void SerialAssistantTile::queue(Kind kind, const QString &text, bool lineEnded, const QString &level)
{
    m_pending.append({kind, text, lineEnded, level});
    if (m_pending.size() > 2000)
        m_pending.remove(0, m_pending.size() - 2000);  // 显示不过来的丢掉最早的(数据本身照常收)
    if (!m_flushTimer->isActive())
        m_flushTimer->start();
}

void SerialAssistantTile::flush()
{
    if (m_pending.isEmpty())
        return;
    QScrollBar *bar = m_view->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 4;  // 用户往上翻着看时不跟着滚

    QTextCharFormat plain;
    plain.setForeground(Theme::color(QStringLiteral("text")));
    QTextCharFormat time;
    time.setForeground(Theme::color(QStringLiteral("consoleTime")));
    QTextCharFormat sent;
    sent.setForeground(Theme::color(QStringLiteral("consoleSent")));
    QTextCharFormat autoMarker;
    autoMarker.setForeground(Theme::color(QStringLiteral("automationLog")));
    QTextCharFormat info;
    info.setForeground(Theme::color(QStringLiteral("infoLog")));

    QTextCursor cursor(m_view->document());
    cursor.movePosition(QTextCursor::End);
    cursor.beginEditBlock();
    const bool stamp = m_timestamp->isChecked();
    for (const Piece &piece : std::as_const(m_pending)) {
        // 发出去的、自动化日志单独一行：上一行没结束先换行
        if (piece.kind != Kind::Received && !m_atLineStart) {
            cursor.insertText(QStringLiteral("\n"), plain);
            m_atLineStart = true;
        }
        if (piece.kind == Kind::Info && piece.text.isEmpty())
            continue;
        if (m_atLineStart && stamp && !piece.text.isEmpty())
            cursor.insertText(QTime::currentTime().toString(QStringLiteral("[HH:mm:ss.zzz] ")), time);
        if (piece.kind == Kind::Sent) {
            cursor.insertText(QStringLiteral("→ ") + piece.text, sent);
        } else if (piece.kind == Kind::Automation) {
            cursor.insertText(QStringLiteral("⚙ "), autoMarker);
            QTextCharFormat body;
            body.setForeground(LogLevel::color(piece.level));
            cursor.insertText(piece.text, body);
        } else {
            cursor.insertText(piece.text, piece.kind == Kind::Info ? info : plain);
        }
        m_atLineStart = false;
        if (piece.lineEnded) {
            cursor.insertText(QStringLiteral("\n"), plain);
            m_atLineStart = true;
        }
    }
    cursor.endEditBlock();
    m_pending.clear();
    if (atBottom)
        bar->setValue(bar->maximum());
}

// 输入框的内容 → 要发的字节和终端里显示的文字
bool SerialAssistantTile::buildData(const QString &text, QByteArray *data, QString *shown, QString *error) const
{
    if (text.trimmed().isEmpty())
        return false;
    if (m_hexSend->isChecked()) {
        bool ok = false;
        *data = Command::parseHex(text, &ok);
        if (!ok || data->isEmpty()) {
            *error = tr("十六进制内容无效：%1").arg(text);
            return false;
        }
        *shown = QString::fromLatin1(data->toHex(' ').toUpper());
        return true;
    }
    QByteArray body = Command::unescape(text);
    *shown = Command::escapeForDisplay(body);
    *data = body + m_lineEnding->currentData().toByteArray();
    return true;
}

void SerialAssistantTile::send()
{
    sendText(m_input->text());
}

void SerialAssistantTile::sendText(const QString &text)
{
    QByteArray data;
    QString shown;
    QString error;
    if (!buildData(text, &data, &shown, &error)) {
        if (!error.isEmpty())
            queue(Kind::Info, error, true);
        return;
    }
    addHistory(text);
    m_console->sendBytes(data, shown);
}

void SerialAssistantTile::sendTimed()
{
    QByteArray data;
    QString shown;
    QString error;
    if (!buildData(m_input->text(), &data, &shown, &error)) {
        m_timerOn->setChecked(false);
        queue(Kind::Info, error.isEmpty() ? tr("输入框为空，定时发送已停止") : error, true);
        return;
    }
    if (!m_console->sendTimed(data, shown)) {
        m_timerOn->setChecked(false);
        queue(Kind::Info, tr("未连接，定时发送已停止"), true);
    }
}

void SerialAssistantTile::setTimerOn(bool on)
{
    if (on) {
        m_sendTimer->start(m_timerMs);
        sendTimed();  // 勾上马上发第一次
    } else {
        m_sendTimer->stop();
    }
}

void SerialAssistantTile::updateSendMode()
{
    const bool hex = m_hexSend->isChecked();
    m_lineEnding->setEnabled(!hex);
    m_input->setPlaceholderText(hex ? tr("输入十六进制，例如 AA 55 01，回车发送") : tr("输入要发送的内容，回车发送"));
    m_input->setToolTip(hex ? tr("字节之间可用空格或逗号分隔，可带 0x")
                            : tr("可以写转义字符：\\r 回车、\\n 换行、\\t Tab、\\0、\\xHH 任意一个字节(例如 \\x1B)、\\\\ 反斜杠本身。\n"
                                 "末尾的行尾在右边选。↑ / ↓ 翻发送过的内容"));
}

void SerialAssistantTile::updateCounters()
{
    const QLocale locale;
    m_settingsButton->setToolTip(tr("时间戳、十六进制发送、定时发送、收发计数\n已接收 %1 B，已发送 %2 B")
                                     .arg(locale.toString(m_rxBytes), locale.toString(m_txBytes)));
}

QPoint SerialAssistantTile::titlePosition(const QSize &titleSize) const
{
    // 收发记录右上角：日志从左边开始写，右上角最不挡字；再空出滚动条和 ✕ 的位置
    constexpr int kScrollBar = 14;
    constexpr int kCloseButton = 28;
    return {width() - 8 - kScrollBar - kCloseButton - titleSize.width(), 14};
}

void SerialAssistantTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    arrange();
}

void SerialAssistantTile::arrange()
{
    // 一排放不下就把 HEX、指令、文件挪到第二行(第一行留 ⚙、清空、发送)
    const QList<QWidget *> movable = {m_hexView, m_commandButton, m_fileButton};
    const QList<QWidget *> all = {m_settingsButton, m_hexView, m_commandButton, m_fileButton, m_clearButton, m_sendButton};
    int oneRow = 16 + (int(all.size()) - 1) * m_buttonRow->spacing();
    for (QWidget *widget : all)
        oneRow += widget->sizeHint().width();
    const bool twoRows = width() < oneRow;
    if (twoRows == m_twoRows)
        return;
    m_twoRows = twoRows;
    for (QWidget *widget : movable) {
        m_buttonRow->removeWidget(widget);
        m_extraRow->removeWidget(widget);
    }
    if (twoRows) {
        for (int i = 0; i < movable.size(); ++i)
            m_extraRow->insertWidget(i, movable[i]);
    } else {
        m_buttonRow->insertWidget(1, m_hexView);
        m_buttonRow->insertWidget(3, m_commandButton);
        m_buttonRow->insertWidget(4, m_fileButton);
    }
}

void SerialAssistantTile::addHistory(const QString &text)
{
    m_history.removeAll(text);
    m_history.prepend(text);
    while (m_history.size() > kMaxHistory)
        m_history.removeLast();
    m_historyIndex = -1;
}

void SerialAssistantTile::showHistoryMenu()
{
    QMenu menu(this);
    if (m_history.isEmpty())
        menu.addAction(tr("暂无发送记录"))->setEnabled(false);
    for (const QString &text : std::as_const(m_history)) {
        QString shown = fontMetrics().elidedText(text, Qt::ElideRight, 360);
        shown.replace(QLatin1Char('&'), QStringLiteral("&&"));  // 菜单里 & 是快捷键标记
        auto *action = new QWidgetAction(&menu);
        auto *row = new QWidget;
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(4, 1, 4, 1);
        layout->setSpacing(4);
        auto *fill = new QPushButton(shown, row);
        fill->setMinimumWidth(140);
        fill->setFlat(true);
        fill->setStyleSheet(QStringLiteral("text-align: left; padding: 4px 8px;"));
        fill->setToolTip(text);
        auto *quickSend = new QToolButton(row);
        quickSend->setAutoRaise(true);
        quickSend->setIcon(Theme::icon(QStringLiteral("video-play"), QStringLiteral("text"), 14));
        quickSend->setToolTip(tr("按当前发送设置直接发送，保留历史窗口"));
        quickSend->setAccessibleName(tr("发送 %1").arg(text));
        layout->addWidget(fill, 1);
        layout->addWidget(quickSend);
        action->setDefaultWidget(row);
        action->setText(shown);
        menu.addAction(action);
        connect(fill, &QPushButton::clicked, action, &QAction::trigger);
        connect(action, &QAction::triggered, this, [this, text, &menu] {
            m_historyIndex = -1;
            m_input->setText(text);
            menu.close();
            m_input->setFocus();
        });
        connect(quickSend, &QToolButton::clicked, this, [this, text] { sendText(text); });
    }
    if (!m_history.isEmpty()) {
        menu.addSeparator();
        menu.addAction(tr("清空发送记录"), this, [this] {
            m_history.clear();
            m_historyIndex = -1;
        });
    }
    menu.setToolTipsVisible(true);
    menu.exec(m_input->mapToGlobal(QPoint(m_input->width(), m_input->height())) - QPoint(menu.sizeHint().width(), 0));
}

bool SerialAssistantTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input && !m_history.isEmpty()) {
        int steps = 0;
        if (event->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(event)->key();
            steps = key == Qt::Key_Up ? 1 : key == Qt::Key_Down ? -1 : 0;
        } else if (event->type() == QEvent::Wheel) {
            const int delta = static_cast<QWheelEvent *>(event)->angleDelta().y();
            if (!delta)
                return Tile::eventFilter(watched, event);
            m_wheelDelta += delta;
            steps = m_wheelDelta / 120;
            m_wheelDelta %= 120;
            event->accept();
            if (!steps)
                return true;
        }
        if (steps) {
            if (m_historyIndex < 0)
                m_draft = m_input->text();
            m_historyIndex = qBound(-1, m_historyIndex + steps, int(m_history.size()) - 1);
            m_input->setText(m_historyIndex >= 0 ? m_history.at(m_historyIndex) : m_draft);
            return true;
        }
    }
    return Tile::eventFilter(watched, event);
}

QJsonObject SerialAssistantTile::saveSettings() const
{
    return {{"hexView", m_hexView->isChecked()},
            {"timestamp", m_timestamp->isChecked()},
            {"showAutomation", m_showAutomation->isChecked()},
            {"hexSend", m_hexSend->isChecked()},
            {"lineEnding", QString::fromLatin1(m_lineEnding->currentData().toByteArray())},
            {"timerMs", m_timerMs},
            {"input", m_input->text()},
            {"history", QJsonArray::fromStringList(m_history)}};
}

void SerialAssistantTile::loadSettings(const QJsonObject &settings)
{
    m_hexView->setChecked(settings.value("hexView").toBool(false));
    m_timestamp->setChecked(settings.value("timestamp").toBool(false));
    m_showAutomation->setChecked(settings.value("showAutomation").toBool(true));
    m_hexSend->setChecked(settings.value("hexSend").toBool(false));
    if (settings.contains("lineEnding")) {
        const int index = m_lineEnding->findData(settings.value("lineEnding").toString().toLatin1());
        if (index >= 0)
            m_lineEnding->setCurrentIndex(index);
    }
    m_timerMs = qBound(10, settings.value("timerMs").toInt(1000), 3600000);
    m_sendTimer->setInterval(m_timerMs);
    m_input->setText(settings.value("input").toString());
    m_historyIndex = -1;
    m_history.clear();
    for (const QJsonValue &value : settings.value("history").toArray()) {
        if (m_history.size() < kMaxHistory && !value.toString().isEmpty())
            m_history.append(value.toString());
    }
    m_pending.clear();
    m_view->clear();  // 切换显示方式时插的换行不留
    m_atLineStart = true;
}


void SerialAssistantTile::showViewMenu(const QPoint &pos)
{
    QMenu *menu = m_view->createStandardContextMenu(pos);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const QString selected = m_view->textCursor().selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    menu->addSeparator();
    QAction *checksum = menu->addAction(tr("计算校验"));
    checksum->setToolTip(tr("在校验计算器中计算选中内容的校验值"));
    checksum->setEnabled(!selected.isEmpty());
    connect(checksum, &QAction::triggered, this, [this, selected] { emit checksumDataRequested(selected); });
    menu->popup(m_view->viewport()->mapToGlobal(pos));
}
