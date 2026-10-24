#include "ui/consolepanel.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QTime>
#include <QVBoxLayout>

#include "data/filestore.h"
#include "ui/lineending.h"

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
    , m_log(new QPlainTextEdit(this))
    , m_input(new QLineEdit(this))
    , m_lineEnding(new QComboBox(this))
{
    // 等宽字体，设备回的数值能上下对齐
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    m_log->setReadOnly(true);
    m_log->setFont(mono);
    m_log->setMaximumBlockCount(5000);  // 最多保留 5000 行，一直跑也不会越占越多内存
    m_log->setPlaceholderText(tr("设备发来的文字、发出的命令会显示在这里"));
    m_log->setLineWrapMode(QPlainTextEdit::WidgetWidth);  // 侧边栏窄，长的回复折行显示，不用左右滚

    m_input->setFont(mono);
    m_input->setPlaceholderText(tr("输入命令，回车发送"));
    m_input->setClearButtonEnabled(true);
    connect(m_input, &QLineEdit::returnPressed, this, &ConsolePanel::send);

    LineEnding::populate(m_lineEnding);

    auto *sendButton = new QPushButton(tr("发送"), this);
    connect(sendButton, &QPushButton::clicked, this, &ConsolePanel::send);

    auto *clearButton = new QPushButton(tr("清空"), this);
    clearButton->setToolTip(tr("清空收发记录"));
    connect(clearButton, &QPushButton::clicked, m_log, &QPlainTextEdit::clear);

    // 「文件」：点开是文件区里的文件，选一个就按它设好的方式(YMODEM、XMODEM……)发出去
    auto *fileButton = new QPushButton(tr("文件"), this);
    fileButton->setToolTip(tr("发送文件区里的文件(固件、配置……)"));
    auto *fileMenu = new QMenu(fileButton);
    // aboutToShow：菜单每次弹出来之前发。在这里按文件区现在的内容重新填，增删文件后菜单自然是新的
    connect(fileMenu, &QMenu::aboutToShow, this, [this, fileMenu] {
        fileMenu->clear();
        for (int i = 0; m_files && i < m_files->count(); ++i) {
            const FileEntry &file = m_files->at(i);
            const QString id = file.id;
            QAction *action = fileMenu->addAction(tr("%1  ·  %2").arg(file.name, file.options.describe()));
            connect(action, &QAction::triggered, this, [this, id] { emit sendFileRequested(id); });
        }
        if (!fileMenu->isEmpty())
            fileMenu->addSeparator();
        connect(fileMenu->addAction(tr("添加文件…")), &QAction::triggered, this, &ConsolePanel::addFileRequested);
    });
    fileButton->setMenu(fileMenu);

    auto *buttonRow = new QHBoxLayout;
    buttonRow->addWidget(m_lineEnding);
    buttonRow->addStretch();
    buttonRow->addWidget(fileButton);
    buttonRow->addWidget(clearButton);
    buttonRow->addWidget(sendButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_log, 1);
    layout->addWidget(m_input);
    layout->addLayout(buttonRow);
}

void ConsolePanel::appendReceived(const QString &line)
{
    appendReceivedText(line, true);
}

void ConsolePanel::appendReceivedText(const QString &text, bool lineEnded)
{
    if (m_lineOpen) {
        // 接在最后一行后面。QTextCursor：文档里的"光标"，移到末尾插入文字，跟在编辑器里打字一样
        QTextCursor cursor(m_log->document());
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(text);
    } else if (!text.isEmpty() || !lineEnded) {
        appendLine(QStringLiteral("←"), QStringLiteral("#30a46c"), text);
    }
    m_lineOpen = !lineEnded;
}

void ConsolePanel::appendSent(const QString &line)
{
    appendLine(QStringLiteral("→"), QStringLiteral("#3b82f6"), line);
}

void ConsolePanel::appendInfo(const QString &line)
{
    appendLine(QStringLiteral("•"), QStringLiteral("#8a9099"), line);
}

// 黄色的 ⚙，跟手动收发一眼分开：流程自己发的命令也记在这里(写成「发送：xxx」)
void ConsolePanel::appendAutomation(const QString &line)
{
    appendLine(QStringLiteral("⚙"), QStringLiteral("#f5a524"), line);
}

void ConsolePanel::send()
{
    const QString text = m_input->text();
    if (text.isEmpty())
        return;

    emit sendRequested(text.toUtf8() + m_lineEnding->currentData().toByteArray());
    m_input->clear();
}

// 一行记录：灰色时间 + 彩色箭头 + 内容。用 HTML 上色，内容要转义，免得里面的 < > 被当成标签
void ConsolePanel::appendLine(const QString &marker, const QString &markerColor, const QString &text)
{
    m_lineOpen = false;  // 中间插进来别的(发出的命令、提示)：设备那半截行到此为止，后面的另起一行
    const QString time = QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    // white-space:pre-wrap：HTML 默认把连续的空格合并成一个、Tab 也变成空格，
    // 设备发的 "CRC  :" 会显示成 "CRC :"，按位置取值时就对不上了。这样写就原样显示
    m_log->appendHtml(QStringLiteral("<span style=\"color:#5a5f66\">%1</span>&nbsp;"
                                     "<span style=\"color:%2\">%3</span>&nbsp;"
                                     "<span style=\"white-space:pre-wrap\">%4</span>")
                          .arg(time, markerColor, marker, text.toHtmlEscaped()));
}
