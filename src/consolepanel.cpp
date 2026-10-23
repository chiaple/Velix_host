#include "consolepanel.h"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

ConsolePanel::ConsolePanel(QWidget *parent)
    : QWidget(parent)
{
    // 等宽字体，固件回的数值能上下对齐
    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    auto *log = new QPlainTextEdit(this);
    log->setReadOnly(true);
    log->setFont(mono);
    log->setMaximumBlockCount(5000);  // 最多保留 5000 行，防止一直跑内存越占越多
    log->setPlaceholderText(tr("发出的命令和固件的回复会显示在这里"));

    auto *input = new QLineEdit(this);
    input->setFont(mono);
    input->setPlaceholderText(tr("输入命令，回车发送，例如 SET_SPEED 1000"));
    input->setClearButtonEnabled(true);

    auto *send = new QPushButton(tr("发送"), this);
    auto *clear = new QPushButton(tr("清空"), this);

    auto *inputRow = new QHBoxLayout;
    inputRow->addWidget(input, 1);
    inputRow->addWidget(send);
    inputRow->addWidget(clear);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(log, 1);
    layout->addLayout(inputRow);
}
