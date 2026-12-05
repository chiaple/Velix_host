#include "ui/sendtile.h"

#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QVBoxLayout>

#include "data/commandstore.h"
#include "data/filestore.h"
#include "ui/consolepanel.h"
#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

// 「文件」菜单：文件区里的文件，文件夹做成子菜单，跟「文件」标签里一样一层套一层
void fillFileMenu(QMenu *menu, ConsolePanel *console)
{
    menu->clear();  // clear() 会删掉上次建的子菜单(它们的父对象是 menu)
    if (const FileStore *files = console->fileStore()) {
        // folders() 已经按树的顺序排好，父文件夹总在子文件夹前面，建子菜单时父菜单一定已经有了
        QHash<QString, QMenu *> menus;  // 文件夹路径 → 它的子菜单；未分类("")就是最外层
        menus.insert(QString(), menu);
        const QStringList folders = files->folders();
        for (const QString &folder : folders) {
            if (folder.isEmpty())
                continue;
            QMenu *parentMenu = menus.value(FileStore::folderParent(folder), menu);
            menus.insert(folder, parentMenu->addMenu(FileStore::folderName(folder)));
        }
        for (int i = 0; i < files->count(); ++i) {
            const FileEntry &file = files->at(i);
            const QString id = file.id;
            QAction *action = menus.value(file.folder, menu)->addAction(file.name);  // 点了弹窗口选传输方式
            QObject::connect(action, &QAction::triggered, console, [console, id] { console->requestSendFile(id); });
        }
        // 空文件夹(里面和子文件夹里都没有文件)灰掉。倒着查：先查到子文件夹
        for (auto it = folders.crbegin(); it != folders.crend(); ++it) {
            QMenu *sub = it->isEmpty() ? nullptr : menus.value(*it);
            if (!sub)
                continue;
            bool hasFile = false;
            for (const QAction *action : sub->actions())
                hasFile = hasFile || action->isEnabled();
            if (!hasFile) {
                sub->menuAction()->setEnabled(false);
                sub->setTitle(QObject::tr("%1(空)").arg(sub->title()));
            }
        }
    }
    if (!menu->isEmpty())
        menu->addSeparator();
    QObject::connect(menu->addAction(QObject::tr("添加文件…")), &QAction::triggered, console,
                     [console] { console->requestAddFile(); });
}

void fillCommandMenu(QMenu *menu, ConsolePanel *console)
{
    menu->clear();
    const CommandStore *commands = console->commandStore();
    for (int i = 0; commands && i < commands->count(); ++i) {
        const Command &command = commands->at(i);
        const QString id = command.id;
        QAction *action = menu->addAction(QObject::tr("%1  ·  %2").arg(command.name, command.content));
        QObject::connect(action, &QAction::triggered, console, [console, id] { console->requestSendCommand(id); });
    }
    if (menu->isEmpty())
        menu->addAction(QObject::tr("暂无指令，请在「指令」标签中新建"))->setEnabled(false);
}

} // namespace

SendTile::SendTile(const QString &title, ConsolePanel *console, QWidget *parent)
    : Tile(title, parent)
    , m_console(console)
{
    auto *content = new QWidget(this);

    m_input = new QLineEdit(content);
    m_input->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_input->setPlaceholderText(tr("输入要发送的内容，回车发送"));
    m_input->setToolTip(tr("可以写转义字符：\\r 回车、\\n 换行、\\t Tab、\\0、\\xHH 任意一个字节(例如 \\x1B)、\\\\ 反斜杠本身。\n"
                           "末尾的行尾在右边选。↑ / ↓ 翻发送过的命令"));
    m_input->setClearButtonEnabled(true);
    m_input->installEventFilter(this);
    connect(m_input, &QLineEdit::returnPressed, this, &SendTile::send);
    // 输入框里靠右的小时钟：点开是发送过的命令(所有终端、发送控件共用一份)，点一条用这里的行尾再发
    QAction *historyAction = m_input->addAction(
        Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")),
        QLineEdit::TrailingPosition);
    connect(Theme::notifier(), &Theme::Notifier::changed, historyAction, [historyAction] {
        historyAction->setIcon(Theme::icon(QStringLiteral("history"), QStringLiteral("mutedText"), 14, QStringLiteral("text")));
    });
    historyAction->setToolTip(tr("发送记录，点击一条直接发送"));
    connect(historyAction, &QAction::triggered, this, [this] {
        QMenu menu(this);
        const QStringList history = m_console->history();
        if (history.isEmpty())
            menu.addAction(tr("暂无发送记录"))->setEnabled(false);
        for (const QString &text : history) {
            QString shown = fontMetrics().elidedText(text, Qt::ElideRight, 360);
            shown.replace(QLatin1Char('&'), QStringLiteral("&&"));  // 菜单里 & 是快捷键标记
            QAction *action = menu.addAction(shown);
            action->setToolTip(text);
            connect(action, &QAction::triggered, this,
                    [this, text] { m_console->sendLine(text, m_lineEnding->currentData().toByteArray()); });
        }
        if (!history.isEmpty()) {
            menu.addSeparator();
            menu.addAction(tr("清空发送记录"), this, [this] { m_console->clearHistory(); });
        }
        menu.setToolTipsVisible(true);
        menu.exec(m_input->mapToGlobal(QPoint(m_input->width(), m_input->height())) - QPoint(menu.sizeHint().width(), 0));
    });

    m_lineEnding = new QComboBox(content);
    LineEnding::populate(m_lineEnding);
    m_lineEnding->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    m_commandButton = new QPushButton(tr("指令"), content);
    m_commandButton->setToolTip(tr("发送指令台里保存的指令"));
    auto *commandMenu = new QMenu(m_commandButton);
    connect(commandMenu, &QMenu::aboutToShow, this, [this, commandMenu] { fillCommandMenu(commandMenu, m_console); });
    m_commandButton->setMenu(commandMenu);

    m_fileButton = new QPushButton(tr("文件"), content);
    m_fileButton->setToolTip(tr("发送文件区里的文件(固件、配置……)"));
    auto *fileMenu = new QMenu(m_fileButton);
    connect(fileMenu, &QMenu::aboutToShow, this, [this, fileMenu] { fillFileMenu(fileMenu, m_console); });
    m_fileButton->setMenu(fileMenu);

    m_sendButton = new QPushButton(tr("发送"), content);
    m_sendButton->setProperty("role", "primary");
    connect(m_sendButton, &QPushButton::clicked, this, &SendTile::send);

    m_firstRow = new QHBoxLayout;
    m_firstRow->setSpacing(6);
    m_firstRow->addWidget(m_input, 1);
    m_firstRow->addWidget(m_lineEnding);
    m_firstRow->addWidget(m_commandButton);
    m_firstRow->addWidget(m_fileButton);
    m_firstRow->addWidget(m_sendButton);
    m_secondRow = new QHBoxLayout;  // 平时是空的，空的布局不占地方
    m_secondRow->setSpacing(6);
    m_secondRow->addStretch();

    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 4, 8, 4);
    layout->setSpacing(6);
    layout->addStretch();
    layout->addLayout(m_firstRow);
    layout->addLayout(m_secondRow);
    layout->addStretch();
    setContent(content);
}

void SendTile::setLineEnding(const QByteArray &ending)
{
    const int index = m_lineEnding->findData(ending);
    if (index >= 0)
        m_lineEnding->setCurrentIndex(index);
}

QJsonObject SendTile::saveSettings() const
{
    return {{"lineEnding", QString::fromLatin1(m_lineEnding->currentData().toByteArray())}};
}

void SendTile::loadSettings(const QJsonObject &settings)
{
    if (settings.contains("lineEnding"))
        setLineEnding(settings.value("lineEnding").toString().toLatin1());
}

void SendTile::send()
{
    const QString text = m_input->text();
    if (text.isEmpty())
        return;
    m_console->sendLine(text, m_lineEnding->currentData().toByteArray());
    m_historyIndex = -1;
    m_input->clear();
}

void SendTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    arrange();
}

// 一行放不下(输入框至少留 160 像素)就把「指令」「文件」「发送」挪到第二行靠右
void SendTile::arrange()
{
    const QList<QWidget *> movable = {m_commandButton, m_fileButton, m_sendButton};
    int needed = 160 + m_lineEnding->sizeHint().width() + 16;
    for (QWidget *widget : movable)
        needed += widget->sizeHint().width() + m_firstRow->spacing();
    const bool twoRows = width() < needed;
    if (twoRows == m_twoRows)
        return;
    m_twoRows = twoRows;
    for (QWidget *widget : movable) {
        m_firstRow->removeWidget(widget);
        m_secondRow->removeWidget(widget);
    }
    for (QWidget *widget : movable)
        (twoRows ? m_secondRow : m_firstRow)->addWidget(widget);
}

bool SendTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        const QStringList history = m_console->history();
        if ((key == Qt::Key_Up || key == Qt::Key_Down) && !history.isEmpty()) {
            if (key == Qt::Key_Up)
                m_historyIndex = qMin(m_historyIndex + 1, int(history.size()) - 1);
            else
                m_historyIndex = qMax(m_historyIndex - 1, -1);
            m_input->setText(m_historyIndex >= 0 ? history.at(m_historyIndex) : QString());
            return true;
        }
    }
    return Tile::eventFilter(watched, event);
}
