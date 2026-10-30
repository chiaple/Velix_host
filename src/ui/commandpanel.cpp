#include "ui/commandpanel.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#include "data/commandstore.h"
#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

// 行尾在列表里的写法，跟下拉框里一样
QString lineEndingText(const QByteArray &ending)
{
    if (ending == "\r\n")
        return QStringLiteral("\\r\\n");
    if (ending == "\n")
        return QStringLiteral("\\n");
    return QString();
}

// 十六进制字节写成 "AA 55 01" 的样子
QString hexText(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ').toUpper());
}

} // namespace

CommandPanel::CommandPanel(CommandStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_rows(new QVBoxLayout)
    , m_scroll(new QScrollArea(this))
    , m_hint(new QLabel(this))
{
    auto *addButton = new QPushButton(tr("＋ 新建指令"), this);
    addButton->setToolTip(tr("把常用的命令存下来，以后点一下就发"));
    connect(addButton, &QPushButton::clicked, this, [this] { edit(QString()); });

    m_hint->setProperty("role", "hint");
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setText(tr("还没有指令\n\n点「＋ 新建指令」把常用的命令存下来，以后点一下就发。\n"
                       "指令跟工作台布局一起保存"));

    // 指令多了要能上下滚：列表放进 QScrollArea。
    // setWidgetResizable：里面的控件跟着滚动区变宽变窄，只在竖直方向滚
    auto *list = new QWidget;
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(8);
    m_rows->addStretch();  // 最后放一个弹簧，指令少的时候都挤在上面
    list->setLayout(m_rows);

    m_scroll->setWidget(list);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(addButton);
    layout->addWidget(m_hint, 1);
    layout->addWidget(m_scroll, 1);

    connect(m_store, &CommandStore::changed, this, &CommandPanel::rebuild);
    rebuild();
}

void CommandPanel::rebuild()
{
    // 先拆掉旧的行。用 deleteLater 而不是直接 delete：
    // 点某一行的 ✕ 时，正是那一行的按钮在执行代码，立刻删掉它会出事，等这次事件处理完再删
    while (m_rows->count() > 1) {  // 最后一个是弹簧，留着
        QLayoutItem *item = m_rows->takeAt(0);
        if (QWidget *row = item->widget()) {
            row->hide();
            row->deleteLater();
        }
        delete item;
    }

    for (int i = 0; i < m_store->count(); ++i)
        m_rows->insertWidget(i, createRow(i));

    const bool empty = m_store->count() == 0;
    m_hint->setVisible(empty);
    m_scroll->setVisible(!empty);
}

// 一行：
//   停止  [\r\n]            [发送] ⚙ ✕
//   STOP
QWidget *CommandPanel::createRow(int index)
{
    const Command &command = m_store->at(index);
    const QString id = command.id;
    const bool hex = command.format == Command::Format::Hex;

    auto *row = new QFrame;
    row->setProperty("role", "commandRow");

    auto *name = new QLabel(command.name, row);
    name->setProperty("role", "commandName");

    // 小标签：十六进制写 HEX，文本写行尾(不加行尾就不显示)
    auto *tag = new QLabel(hex ? QStringLiteral("HEX") : lineEndingText(command.lineEnding), row);
    tag->setProperty("role", "commandTag");
    tag->setVisible(!tag->text().isEmpty());
    tag->setToolTip(hex ? tr("十六进制：按写的字节原样发") : tr("末尾自动加的换行符"));
    tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);  // 多宽多高就是文字那么大，不被这一行撑高

    auto *content = new QLabel(command.content, row);
    content->setProperty("role", "commandContent");
    content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    content->setToolTip(command.content);
    // Ignored：不按文字长度要宽度，侧边栏窄的时候长内容直接截掉，不把整行撑宽
    content->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *sendButton = new QPushButton(tr("发送"), row);
    sendButton->setProperty("size", "small");
    connect(sendButton, &QPushButton::clicked, this, [this, id] { send(id); });

    auto *editButton = new QToolButton(row);
    editButton->setText(QStringLiteral("⚙"));
    editButton->setToolTip(tr("修改"));
    connect(editButton, &QToolButton::clicked, this, [this, id] { edit(id); });

    auto *removeButton = new QToolButton(row);
    removeButton->setObjectName(QStringLiteral("closeButton"));  // 跟控件的 ✕ 一样，鼠标放上去变红
    removeButton->setText(QStringLiteral("✕"));
    removeButton->setToolTip(tr("删除"));
    connect(removeButton, &QToolButton::clicked, this, [this, id] { remove(id); });

    // QGridLayout：按行、列摆放，(行, 列, 占几行, 占几列)
    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(10, 8, 6, 8);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    grid->addWidget(name, 0, 0);
    grid->addWidget(tag, 0, 1, Qt::AlignVCenter);
    grid->setColumnStretch(2, 1);
    grid->addWidget(sendButton, 0, 3);
    grid->addWidget(editButton, 0, 4);
    grid->addWidget(removeButton, 0, 5);
    grid->addWidget(content, 1, 0, 1, 6);
    return row;
}

void CommandPanel::send(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const Command &command = m_store->at(index);
    bool ok = false;
    const QByteArray data = command.payload(&ok);
    if (!ok || data.isEmpty()) {
        edit(id);  // 内容是空的或者写错了：直接打开修改
        return;
    }
    emit sendRequested(data, command.format == Command::Format::Hex ? hexText(data) : command.content);
}

// 新建 / 修改指令的对话框。下面实时显示"实际发送哪些字节"，十六进制写错了确定按钮是灰的
void CommandPanel::edit(const QString &id)
{
    const int index = m_store->indexOf(id);
    Command command = index >= 0 ? m_store->at(index) : Command();

    QDialog dialog(this);
    dialog.setWindowTitle(index >= 0 ? tr("修改指令") : tr("新建指令"));

    auto *name = new QLineEdit(command.name, &dialog);
    name->setPlaceholderText(tr("比如 停止"));

    auto *format = new QComboBox(&dialog);
    format->addItem(tr("文本"), int(Command::Format::Text));
    format->addItem(tr("十六进制"), int(Command::Format::Hex));
    format->setCurrentIndex(command.format == Command::Format::Hex ? 1 : 0);

    auto *content = new QLineEdit(command.content, &dialog);
    content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    content->setMinimumWidth(320);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, command.lineEnding);

    auto *preview = new QLabel(&dialog);
    preview->setProperty("role", "hint");
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    // 对话框里改了任何一项，就按现在填的内容拼一条指令，算出实际字节显示在下面
    auto current = [&] {
        Command edited = command;
        edited.name = name->text().trimmed();
        edited.content = content->text().trimmed();
        edited.format = Command::Format(format->currentData().toInt());
        edited.lineEnding = ending->currentData().toByteArray();
        return edited;
    };
    auto refresh = [&] {
        const Command edited = current();
        const bool hex = edited.format == Command::Format::Hex;
        // 文本指令可以写 ${value}：工作台的滑条绑定这条指令后，发送时换成滑条的值
        content->setPlaceholderText(hex ? tr("比如 AA 55 01") : tr("比如 STOP；给滑条用写 SPEED ${value}"));
        content->setToolTip(hex ? QString() : tr("写 ${value} 的地方，滑条绑定这条指令后发送时换成滑条的值"));
        ending->setEnabled(!hex);  // 十六进制按写的字节原样发，不加行尾

        bool ok = false;
        const QByteArray data = edited.payload(&ok);
        if (!ok)
            preview->setText(tr("十六进制写错了：每个字节两位，只能用 0-9、A-F"));
        else if (edited.content.isEmpty())
            preview->setText(tr("还没填内容"));
        else
            preview->setText(tr("实际发送 %1 字节：%2").arg(data.size()).arg(hexText(data)));
        preview->setProperty("error", !ok);
        Theme::repolish(preview);  // 样式表按 error 属性变红，改了属性要刷新
        buttons->button(QDialogButtonBox::Ok)->setEnabled(ok && !edited.content.isEmpty());
    };
    connect(name, &QLineEdit::textChanged, &dialog, refresh);
    connect(content, &QLineEdit::textChanged, &dialog, refresh);
    connect(format, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(ending, &QComboBox::currentIndexChanged, &dialog, refresh);
    refresh();

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("名称"), name);
    form->addRow(tr("格式"), format);
    form->addRow(tr("内容"), content);
    form->addRow(tr("行尾"), ending);
    form->addRow(QString(), preview);
    form->addRow(buttons);
    // SetFixedSize：对话框大小始终跟着内容走。下面的提示从一行变成两行时，对话框自动变高，不会叠到按钮上
    form->setSizeConstraint(QLayout::SetFixedSize);

    name->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return;

    Command edited = current();
    if (edited.name.isEmpty())
        edited.name = edited.content.left(16);  // 没起名字就用内容开头当名字
    if (index >= 0)
        m_store->update(index, edited);
    else
        m_store->add(edited);
}

void CommandPanel::remove(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const auto answer = QMessageBox::question(this, tr("删除指令"),
                                              tr("删除「%1」？").arg(m_store->at(index).name));
    if (answer == QMessageBox::Yes)
        m_store->remove(index);
}
