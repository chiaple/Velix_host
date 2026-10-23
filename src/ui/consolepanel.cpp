#include "ui/consolepanel.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTime>
#include <QVBoxLayout>

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
    , m_log(new QPlainTextEdit(this))
    , m_input(new QLineEdit(this))
    , m_lineEnding(new QComboBox(this))
{
    // 等宽字体，设备回的数值能上下对齐
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    auto *title = new QLabel(tr("命令行"), this);
    title->setProperty("role", "sectionTitle");

    m_log->setReadOnly(true);
    m_log->setFont(mono);
    m_log->setMaximumBlockCount(5000);  // 最多保留 5000 行，一直跑也不会越占越多内存
    m_log->setPlaceholderText(tr("设备发来的文字、发出的命令会显示在这里"));

    m_input->setFont(mono);
    m_input->setPlaceholderText(tr("输入命令，回车发送"));
    m_input->setClearButtonEnabled(true);
    connect(m_input, &QLineEdit::returnPressed, this, &ConsolePanel::send);

    // 命令末尾自动加的换行符，不同设备要求不同(比如 Velix 固件要 \r\n)
    m_lineEnding->addItem(QStringLiteral("\\r\\n"), QByteArray("\r\n"));
    m_lineEnding->addItem(QStringLiteral("\\n"), QByteArray("\n"));
    m_lineEnding->addItem(tr("不加"), QByteArray());
    m_lineEnding->setToolTip(tr("命令末尾自动加的换行符"));

    auto *sendButton = new QPushButton(tr("发送"), this);
    connect(sendButton, &QPushButton::clicked, this, &ConsolePanel::send);

    auto *clearButton = new QPushButton(tr("清空"), this);
    connect(clearButton, &QPushButton::clicked, m_log, &QPlainTextEdit::clear);

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addStretch();
    header->addWidget(clearButton);

    auto *inputRow = new QHBoxLayout;
    inputRow->addWidget(m_input, 1);
    inputRow->addWidget(m_lineEnding);
    inputRow->addWidget(sendButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addWidget(m_log, 1);
    layout->addLayout(inputRow);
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
    m_log->appendHtml(QStringLiteral("<span style=\"color:#5a5f66\">%1</span>&nbsp;"
                                     "<span style=\"color:%2\">%3</span>&nbsp;%4")
                          .arg(time, markerColor, marker, text.toHtmlEscaped()));
}
