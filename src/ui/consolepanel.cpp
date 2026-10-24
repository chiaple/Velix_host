#include "ui/consolepanel.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTime>
#include <QVBoxLayout>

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

    auto *buttonRow = new QHBoxLayout;
    buttonRow->addWidget(m_lineEnding);
    buttonRow->addStretch();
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
    appendLine(QStringLiteral("←"), QStringLiteral("#30a46c"), line);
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
    const QString time = QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    // white-space:pre-wrap：HTML 默认把连续的空格合并成一个、Tab 也变成空格，
    // 设备发的 "CRC  :" 会显示成 "CRC :"，按位置取值时就对不上了。这样写就原样显示
    m_log->appendHtml(QStringLiteral("<span style=\"color:#5a5f66\">%1</span>&nbsp;"
                                     "<span style=\"color:%2\">%3</span>&nbsp;"
                                     "<span style=\"white-space:pre-wrap\">%4</span>")
                          .arg(time, markerColor, marker, text.toHtmlEscaped()));
}
