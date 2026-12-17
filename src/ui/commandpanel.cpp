#include "ui/commandpanel.h"
#include "ui/revealhover.h"

#include <utility>

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include "data/commandloop.h"
#include "data/commandstore.h"
#include <QSignalBlocker>
#include "comm/modbuscommand.h"
#include "data/hexvalue.h"
#include "ui/elidedlabel.h"
#include "ui/lineending.h"
#include "ui/modbuscommandeditor.h"
#include "ui/theme.h"
#include "ui/helptext.h"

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
    , m_loop(new CommandLoop(store, this))
    , m_list(new QWidget)
    , m_rows(new QVBoxLayout)
    , m_scroll(new QScrollArea(this))
    , m_hint(new QLabel(this))
    , m_dropLine(new QFrame(m_list))
{
    auto *addButton = new QPushButton(tr("新建指令"), this);
    Theme::attachButtonIcon(addButton, QStringLiteral("plus"), QStringLiteral("iconText"), 12, QStringLiteral("text"));
    addButton->setToolTip(tr("保存常用命令，之后单击即可发送"));
    connect(addButton, &QPushButton::clicked, this, [this] { edit(QString()); });

    m_hint->setProperty("role", "hint");
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setText(tr("尚无指令\n\n单击「＋ 新建指令」保存常用命令，之后单击即可发送。\n"
                       "指令随工作台布局一起保存"));

    // 指令多了要能上下滚：列表放进 QScrollArea。
    // setWidgetResizable：里面的控件跟着滚动区变宽变窄，只在竖直方向滚
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(2);
    m_rows->addStretch();  // 最后放一个弹簧，指令少的时候都挤在上面
    m_list->setLayout(m_rows);

    // 拖动时的插入线：不放进布局，直接按坐标摆在两行之间(浮在上面)
    m_dropLine->setProperty("role", "dropLine");
    m_dropLine->setFixedHeight(2);
    m_dropLine->hide();

    m_scroll->setWidget(m_list);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(addButton);
    layout->addWidget(m_hint, 1);
    connect(HelpText::notifier(), &HelpText::Notifier::changed, this, &CommandPanel::rebuild);
    layout->addWidget(m_scroll, 1);

    connect(m_store, &CommandStore::changed, this, &CommandPanel::rebuild);
    connect(m_loop, &CommandLoop::triggered, this, &CommandPanel::loopTriggered);
    connect(m_loop, &CommandLoop::runningChanged, this, &CommandPanel::refreshLoopButtons);
    rebuild();
}

void CommandPanel::rebaseModbusCommands(int from, int to)
{
    if (from == to || m_modbusLabels.isEmpty())
        return;

    QSet<QString> pointNames;
    if (m_modbusPoints) {
        const auto points = m_modbusPoints();
        for (const auto &point : points)
            pointNames.insert(point.name.trimmed());
    }
    bool changed = false;
    {
        const QSignalBlocker blocker(m_store);
        for (int i = 0; i < m_store->count(); ++i) {
            const Command &current = m_store->at(i);
            if (current.format != Command::Format::Modbus)
                continue;
            const auto content = Modbus::rebaseCommand(current.content, pointNames, from, to);
            if (current.content == content)
                continue;
            Command cmd = current;
            cmd.content = content;
            m_store->update(i, cmd);
            if (auto *label = m_modbusLabels.value(cmd.id))
                label->setFullText(content);
            changed = true;
        }
    }
    if (changed) {
        // 本面板已就地更新，只通知其他指令使用者，保留行控件和滚动位置。
        m_rebaseOnly = true;
        emit m_store->changed();
        m_rebaseOnly = false;
    }
}

void CommandPanel::rebuild()
{
    if (std::exchange(m_rebaseOnly, false))
        return;
    if (m_dragging)
        finishDrag(false);  // 拖到一半指令变了(比如导入配置)：取消这次拖动
    if (std::exchange(m_reorderOnly, false) && reorderRows())
        return;

    // 先拆掉旧的行。用 deleteLater 而不是直接 delete：
    // 点某一行的 ✕、松开某一行的拖动把手时，正是那一行的控件在执行代码，立刻删掉它会出事，等这次事件处理完再删
    while (m_rows->count() > 1) {  // 最后一个是弹簧，留着
        QLayoutItem *item = m_rows->takeAt(0);
        if (QWidget *row = item->widget()) {
            row->hide();
            row->deleteLater();
        }
        delete item;
    }
    m_entries.clear();
    m_modbusLabels.clear();
    m_loopButtons.clear();

    // 有分组时按组分段，每段前面一个组标题；一个组都没有(全是未分组)就跟以前一样不显示标题
    const QStringList groups = m_store->groups();
    const bool showHeaders = !(groups.isEmpty() || (groups.size() == 1 && groups.first().isEmpty()));
    for (const QString &group : groups) {
        QList<int> members;
        for (int i = 0; i < m_store->count(); ++i) {
            if (m_store->at(i).group == group)
                members.append(i);
        }
        if (showHeaders) {
            QWidget *header = createGroupHeader(group, int(members.size()));
            m_rows->insertWidget(m_rows->count() - 1, header);  // 插在弹簧前面
            m_entries.append({header, group, QString()});
        }
        const bool collapsed = showHeaders && m_collapsed.contains(group);
        for (int index : std::as_const(members)) {
            QWidget *row = createRow(index);
            m_rows->insertWidget(m_rows->count() - 1, row);
            row->setVisible(!collapsed);
            m_entries.append({row, group, m_store->at(index).id});
        }
    }

    const bool empty = m_store->count() == 0;
    m_hint->setVisible(empty && HelpText::shown());  // 关了说明文字就空着
    m_scroll->setVisible(!empty);
    m_dropLine->raise();  // 插入线一直在所有行上面
    refreshLoopButtons();
}

bool CommandPanel::reorderRows()
{
    // 现在有的：组标题按组名、指令行按编号
    QHash<QString, QWidget *> headers;
    QHash<QString, QWidget *> rows;
    for (const Entry &entry : std::as_const(m_entries)) {
        if (!entry.widget)
            return false;
        (entry.id.isEmpty() ? headers[entry.group] : rows[entry.id]) = entry.widget;
    }
    const QStringList groups = m_store->groups();
    const bool showHeaders = !(groups.isEmpty() || (groups.size() == 1 && groups.first().isEmpty()));
    if (rows.size() != m_store->count() || (showHeaders ? headers.size() != groups.size() : !headers.isEmpty()))
        return false;
    for (const QString &group : groups)
        if (showHeaders && !headers.contains(group)) return false;

    // 按新顺序排出来：先全部从布局里拿出来(控件不删)，再一个个插回去
    QList<Entry> entries;
    for (const QString &group : groups) {
        int count = 0;
        for (int i = 0; i < m_store->count(); ++i)
            count += m_store->at(i).group == group ? 1 : 0;
        if (showHeaders) {
            QWidget *header = headers.value(group);
            // 组标题右边的数字跟着变(从别的组拖进来、拖出去)
            for (QLabel *label : header->findChildren<QLabel *>())
                if (label->property("role").toString() == QLatin1String("commandTag")) label->setText(QString::number(count));
            entries.append({header, group, QString()});
        }
        const bool collapsed = showHeaders && m_collapsed.contains(group);
        for (int i = 0; i < m_store->count(); ++i) {
            const Command &command = m_store->at(i);
            if (command.group != group)
                continue;
            QWidget *row = rows.value(command.id);
            if (!row)
                return false;
            row->setVisible(!collapsed);
            entries.append({row, group, command.id});
        }
    }
    while (m_rows->count() > 1)  // 最后一个是弹簧，留着
        delete m_rows->takeAt(0);  // 只删布局里的格子，控件还在
    for (const Entry &entry : std::as_const(entries))
        m_rows->insertWidget(m_rows->count() - 1, entry.widget);
    m_entries = entries;
    m_dropLine->raise();
    return true;
}

// 组标题：▾ 电机  3          点一下折叠 / 展开，右键改名、解散
QWidget *CommandPanel::createGroupHeader(const QString &group, int count)
{
    auto *header = new QFrame(m_list);
    header->setProperty("role", "commandGroup");
    RevealHover::attach(header);
    header->setProperty("group", group);
    header->setCursor(Qt::PointingHandCursor);
    header->setToolTip(tr("单击折叠 / 展开，右键可重命名或解散该组"));
    header->installEventFilter(this);  // 点击、右键在 eventFilter 里处理

    const bool collapsed = m_collapsed.contains(group);
    auto *title = new QLabel(QStringLiteral("%1 %2").arg(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"),
                                                          group.isEmpty() ? tr("未分组") : group),
                             header);
    title->setProperty("role", "commandGroupTitle");
    auto *number = new QLabel(QString::number(count), header);
    number->setProperty("role", "commandTag");

    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(4, 2, 4, 2);
    layout->addWidget(title);
    layout->addWidget(number);
    layout->addStretch();
    return header;
}

// 一行：
//   ⠿ 停止  [\r\n]       [循环] [发送] ⚙ ✕
//     STOP
QWidget *CommandPanel::createRow(int index)
{
    const Command &command = m_store->at(index);
    const QString id = command.id;
    const bool hex = command.format == Command::Format::Hex;
    const bool modbus = command.format == Command::Format::Modbus;

    auto *row = new QFrame(m_list);
    row->setProperty("role", "commandRow");
    RevealHover::attach(row);

    // 拖动把手：按住上下拖就能换位置、拖进别的组
    auto *handle = new QLabel(QStringLiteral("⠿"), row);
    handle->setProperty("role", "commandHandle");
    handle->setProperty("commandId", id);
    handle->setCursor(Qt::OpenHandCursor);
    handle->setToolTip(tr("按住上下拖动以调整顺序，或拖入其他组"));
    handle->installEventFilter(this);

    auto *name = new ElidedLabel(command.name, row);
    name->setProperty("role", "commandName");

    // 小标签：十六进制写 HEX，文本写行尾(不加行尾就不显示)
    // 标签：十六进制写 HEX，带校验的写上校验(HEX · CRC16 (Modbus))
    QString tagText = hex ? QStringLiteral("HEX") : modbus ? QStringLiteral("MODBUS") : lineEndingText(command.lineEnding);
    if (hex && command.checksum != Checksum::Type::None)
        tagText += QStringLiteral(" · ") + Checksum::label(command.checksum);
    auto *tag = new QLabel(tagText, row);
    tag->setProperty("role", "commandTag");
    tag->setVisible(!tag->text().isEmpty());
    tag->setToolTip(hex      ? tr("十六进制：按写的字节原样发")
                    : modbus ? tr("Modbus 命令：在 Modbus 连接下按命令读写寄存器或线圈")
                             : tr("末尾自动加的换行符"));
    tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);  // 多宽多高就是文字那么大，不被这一行撑高

    // 内容也是窄了末尾变「…」，后面紧跟标签
    auto *content = new ElidedLabel(command.content, row);
    content->setProperty("role", "commandContent");
    if (modbus)
        m_modbusLabels.insert(id, content);
    content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    // 「循环」：按下去每隔 intervalMs 发一次，再按一下停。checkable：按钮能保持按下的状态，跟开关一样
    auto *loopButton = new QPushButton(tr("循环"), row);
    loopButton->setProperty("size", "small");
    loopButton->setCheckable(true);
    connect(loopButton, &QPushButton::clicked, this, [this, id] { m_loop->toggle(id); });
    m_loopButtons.insert(id, loopButton);

    auto *sendButton = new QPushButton(tr("发送"), row);
    sendButton->setProperty("size", "small");
    connect(sendButton, &QPushButton::clicked, this, [this, id] { send(id); });

    auto *editButton = new QToolButton(row);
    editButton->setAutoRaise(true);
    Theme::setButtonIcon(editButton, QStringLiteral("settings"), QStringLiteral("mutedText"), 13, QStringLiteral("text"));
    editButton->setToolTip(tr("修改"));
    connect(editButton, &QToolButton::clicked, this, [this, id] { edit(id); });

    auto *removeButton = new QToolButton(row);
    removeButton->setObjectName(QStringLiteral("closeButton"));  // 跟控件的 ✕ 一样，鼠标放上去变红
    removeButton->setAutoRaise(true);
    Theme::setButtonIcon(removeButton, QStringLiteral("close"), QStringLiteral("mutedText"), 11, QStringLiteral("danger"));
    removeButton->setToolTip(tr("删除"));
    connect(removeButton, &QToolButton::clicked, this, [this, id] { remove(id); });

    // QGridLayout：按行、列摆放，(行, 列, 占几行, 占几列)
    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(4, 6, 4, 6);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    // 第一行：名字拿走多出来的宽度，窄了先截名字(末尾变「…」)，按钮一直在右边。
    // 第二行：内容，后面跟行尾 / HEX 标签(标签放第二行，第一行给名字多留点地方)
    grid->addWidget(handle, 0, 0, 2, 1);  // 把手占两行高，竖着居中
    grid->addWidget(name, 0, 1);
    grid->setColumnStretch(1, 1);
    grid->addWidget(loopButton, 0, 2);
    grid->addWidget(sendButton, 0, 3);
    grid->addWidget(editButton, 0, 4);
    grid->addWidget(removeButton, 0, 5);
    auto *contentRow = new QHBoxLayout;
    contentRow->setContentsMargins(0, 0, 0, 0);
    contentRow->setSpacing(6);
    contentRow->addWidget(content);
    contentRow->addWidget(tag, 0, Qt::AlignVCenter);
    contentRow->addStretch(1);
    grid->addLayout(contentRow, 1, 1, 1, 5);
    return row;
}

void CommandPanel::refreshLoopButtons()
{
    for (auto it = m_loopButtons.cbegin(); it != m_loopButtons.cend(); ++it) {
        const int index = m_store->indexOf(it.key());
        if (index < 0)
            continue;
        const bool running = m_loop->isRunning(it.key());
        QPushButton *button = it.value();
        button->setChecked(running);
        button->setToolTip(running ? tr("正在每 %1 ms 发送一次，单击停止").arg(m_store->at(index).intervalMs)
                                   : tr("每 %1 ms 发送一次(间隔可在 ⚙ 中修改)").arg(m_store->at(index).intervalMs));
        // 正在循环的那一行边框变成强调色，一眼看出哪些在发
        QWidget *row = button->parentWidget();
        if (row->property("looping").toBool() != running) {
            row->setProperty("looping", running);
            Theme::repolish(row);
        }
    }
}

void CommandPanel::stopAllLoops()
{
    m_loop->stopAll();
}

void CommandPanel::loopTriggered(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const Command &command = m_store->at(index);
    bool ok = false;
    const QByteArray data = command.payload(&ok);
    if (!ok || data.isEmpty()) {
        m_loop->stop(id);  // 内容空了或者写错了：停下来，不弹窗(循环里每次都弹太吵)
        return;
    }
    emit loopSendRequested(data, command.format == Command::Format::Hex ? hexText(data) : command.content);
}

// 事件过滤器(eventFilter)：installEventFilter(this) 之后，那个控件收到的事件先送到这里，
// 返回 true 就算处理掉了，控件自己收不到。好处是不用为把手、组标题各写一个子类
bool CommandPanel::eventFilter(QObject *watched, QEvent *event)
{
    auto *widget = qobject_cast<QWidget *>(watched);
    if (!widget)
        return QWidget::eventFilter(watched, event);

    // 组标题：左键点一下折叠 / 展开，右键菜单
    if (widget->property("role").toString() == QLatin1String("commandGroup")) {
        const QString group = widget->property("group").toString();
        if (event->type() == QEvent::MouseButtonRelease
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            if (m_collapsed.contains(group))
                m_collapsed.remove(group);
            else
                m_collapsed.insert(group);
            rebuild();  // 标题控件是 deleteLater 删的，这里返回时它还在
            return true;
        }
        if (event->type() == QEvent::ContextMenu) {
            groupMenu(group, static_cast<QContextMenuEvent *>(event)->globalPos());
            return true;
        }
        return QWidget::eventFilter(watched, event);
    }

    // 拖动把手：按下记住起点，移动超过几个像素才算开始拖，松开时放下。
    // 鼠标按下后，移动和松开事件都会继续发给按下的那个控件(Qt 自动"抓住"鼠标)，所以拖出把手也收得到
    const QString id = widget->property("commandId").toString();
    if (id.isEmpty())
        return QWidget::eventFilter(watched, event);
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (mouse->button() != Qt::LeftButton)
            break;
        m_dragId = id;
        m_dragStart = mouse->globalPosition().toPoint();
        m_dragRow = widget->parentWidget();
        widget->setCursor(Qt::ClosedHandCursor);
        return true;
    }
    case QEvent::MouseMove: {
        if (m_dragId.isEmpty())
            break;
        auto *mouse = static_cast<QMouseEvent *>(event);
        const QPoint global = mouse->globalPosition().toPoint();
        if (!m_dragging && (global - m_dragStart).manhattanLength() < QApplication::startDragDistance())
            return true;  // 还没挪够距离，可能只是手抖
        if (!m_dragging) {
            m_dragging = true;
            if (m_dragRow) {
                m_dragRow->setProperty("dragSource", true);
                Theme::repolish(m_dragRow);
            }
        }
        // 拖到滚动区上下边缘附近时自动滚动，指令多的时候也能拖到看不见的地方
        const QPoint inViewport = m_scroll->viewport()->mapFromGlobal(global);
        QScrollBar *bar = m_scroll->verticalScrollBar();
        if (inViewport.y() < 24)
            bar->setValue(bar->value() - 12);
        else if (inViewport.y() > m_scroll->viewport()->height() - 24)
            bar->setValue(bar->value() + 12);
        showDropTarget(dropTargetAt(m_list->mapFromGlobal(global).y()));
        return true;
    }
    case QEvent::MouseButtonRelease: {
        if (m_dragId.isEmpty())
            break;
        widget->setCursor(Qt::OpenHandCursor);
        finishDrag(m_dragging, static_cast<QMouseEvent *>(event)->globalPosition().toPoint());
        return true;
    }
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

CommandPanel::DropTarget CommandPanel::dropTargetAt(int y) const
{
    const int gap = m_rows->spacing() / 2;
    DropTarget target;
    if (m_entries.isEmpty())
        return target;

    // 从上往下找鼠标落在哪里。prev 记住上一个看得见的项，鼠标在两组之间时放进上面那组的最后
    QString prevGroup = m_entries.first().group;
    const Entry *prevVisible = nullptr;
    for (const Entry &entry : m_entries) {
        if (!entry.widget->isVisible())
            continue;  // 折叠起来的组里的指令
        const QRect rect = entry.widget->geometry();
        if (entry.id.isEmpty()) {  // 组标题
            if (y < rect.top() && prevVisible) {
                target.group = prevGroup;  // 在这个标题上面：放进上一组的最后
                if (prevVisible->id.isEmpty())
                    target.highlight = prevVisible->widget;  // 上一组折叠着：高亮它的标题
                else
                    target.lineY = prevVisible->widget->geometry().bottom() + gap;
                return target;
            }
            if (y <= rect.bottom()) {
                // 落在标题上：放进这个组的最前面；组折叠着就放最后，并高亮标题
                target.group = entry.group;
                if (m_collapsed.contains(entry.group)) {
                    target.highlight = entry.widget;
                    return target;
                }
                for (const Entry &member : m_entries) {
                    if (!member.id.isEmpty() && member.group == entry.group) {
                        target.beforeId = member.id;
                        target.lineY = member.widget->geometry().top() - gap;
                        break;
                    }
                }
                if (target.beforeId.isEmpty())
                    target.highlight = entry.widget;
                return target;
            }
        } else if (y < rect.center().y()) {  // 在这条指令的上半截：放在它前面
            target.group = entry.group;
            target.beforeId = entry.id;
            target.lineY = rect.top() - gap;
            return target;
        }
        prevGroup = entry.group;
        prevVisible = &entry;
    }
    // 比最后一项还靠下：放进最后一组的最后
    target.group = prevGroup;
    if (prevVisible && prevVisible->id.isEmpty())
        target.highlight = prevVisible->widget;
    else if (prevVisible)
        target.lineY = prevVisible->widget->geometry().bottom() + gap;
    return target;
}

void CommandPanel::showDropTarget(const DropTarget &target)
{
    if (m_highlighted != target.highlight) {
        if (m_highlighted) {
            m_highlighted->setProperty("dropTarget", false);
            Theme::repolish(m_highlighted);
        }
        m_highlighted = target.highlight;
        if (m_highlighted) {
            m_highlighted->setProperty("dropTarget", true);
            Theme::repolish(m_highlighted);
        }
    }
    if (target.lineY >= 0) {
        m_dropLine->setGeometry(0, target.lineY - 1, m_list->width(), 2);
        m_dropLine->show();
        m_dropLine->raise();
    } else {
        m_dropLine->hide();
    }
}

void CommandPanel::finishDrag(bool drop, const QPoint &globalPos)
{
    const QString id = m_dragId;
    DropTarget target;
    if (drop && m_dragging)
        target = dropTargetAt(m_list->mapFromGlobal(globalPos).y());

    // 先把拖动状态清干净，再改数据：moveTo 会发 changed → rebuild，rebuild 看到还在拖会再调一次这里
    m_dragId.clear();
    const bool wasDragging = m_dragging;
    m_dragging = false;
    showDropTarget({});
    if (m_dragRow) {
        m_dragRow->setProperty("dragSource", false);
        Theme::repolish(m_dragRow);
    }
    m_dragRow = nullptr;

    if (drop && wasDragging) {
        m_reorderOnly = true;  // 只是换了顺序：rebuild 挪行就行，不用重建
        m_store->moveTo(id, target.group, target.beforeId);
        m_reorderOnly = false;  // moveTo 没发 changed(放回原处)时也别留到下一次
    }
}

void CommandPanel::groupMenu(const QString &group, const QPoint &globalPos)
{
    QMenu menu(this);
    QAction *rename = menu.addAction(tr("重命名分组…"));
    QAction *dissolve = menu.addAction(tr("解散分组(指令移至未分组)"));
    rename->setEnabled(!group.isEmpty());
    dissolve->setEnabled(!group.isEmpty());
    QAction *chosen = menu.exec(globalPos);
    if (chosen == rename) {
        bool ok = false;
        const QString name =
            QInputDialog::getText(this, tr("重命名分组"), tr("新名称(与已有分组同名时将自动合并)："),
                                  QLineEdit::Normal, group, &ok)
                .trimmed();
        if (ok && !name.isEmpty()) {
            if (m_collapsed.remove(group))
                m_collapsed.insert(name);  // 折叠状态跟着新名字走
            m_store->renameGroup(group, name);
        }
    } else if (chosen == dissolve) {
        m_collapsed.remove(group);
        m_store->renameGroup(group, QString());
    }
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
    name->setPlaceholderText(tr("例如 停止"));

    auto *format = new QComboBox(&dialog);
    format->addItem(tr("文本"), int(Command::Format::Text));
    format->addItem(tr("十六进制"), int(Command::Format::Hex));
    format->addItem(tr("Modbus"), int(Command::Format::Modbus));
    format->setCurrentIndex(qMax(0, format->findData(int(command.format))));
    format->setObjectName(QStringLiteral("commandFormat"));

    // Modbus 格式：表单拼命令，拼出来的写进「内容」；直接改「内容」也会读回表单
    const QList<Modbus::Point> modbusPoints = m_modbusPoints ? m_modbusPoints() : QList<Modbus::Point>();
    auto *modbusEditor = new ModbusCommandEditor(&dialog);
    const int base = m_modbusBase ? m_modbusBase() : 0;
    modbusEditor->setPoints(modbusPoints, base);
    if (command.format == Command::Format::Modbus)
        modbusEditor->setCommand(command.content);

    auto *content = new QLineEdit(command.content, &dialog);
    content->setObjectName(QStringLiteral("commandContent"));
    content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    content->setMinimumWidth(320);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, command.lineEnding);

    // 分组：可以从已有的组里选，也可以直接打一个新名字(editable 的下拉框)，空着就是未分组
    auto *group = new QComboBox(&dialog);
    group->setEditable(true);
    for (const QString &existing : m_store->groups()) {
        if (!existing.isEmpty())
            group->addItem(existing);
    }
    group->setCurrentText(command.group);
    group->lineEdit()->setPlaceholderText(tr("不分组就空着；打个新名字就是新建一组"));

    // 循环间隔：点这一行的「循环」后每隔多久发一次
    auto *interval = new QSpinBox(&dialog);
    interval->setRange(Command::kMinIntervalMs, 3600000);
    interval->setSingleStep(100);
    interval->setSuffix(QStringLiteral(" ms"));
    interval->setValue(command.intervalMs);
    interval->setToolTip(tr("点指令右边的「循环」后，每隔这么久发一次"));

    // 校验：十六进制指令发送时在末尾自动补上(Modbus RTU 的 CRC、自定义帧的累加和……)
    auto *checksum = new QComboBox(&dialog);
    for (Checksum::Type type : {Checksum::Type::None, Checksum::Type::Sum8, Checksum::Type::Xor8, Checksum::Type::Crc8,
                                Checksum::Type::Crc16Modbus, Checksum::Type::Crc16Ccitt, Checksum::Type::Crc32})
        checksum->addItem(Checksum::label(type), int(type));
    checksum->setCurrentIndex(qMax(0, checksum->findData(int(command.checksum))));
    checksum->setToolTip(tr("发送时自动算好校验，接在最后面。只对十六进制指令有用"));
    auto *checksumFrom = new QSpinBox(&dialog);
    checksumFrom->setRange(0, 255);
    checksumFrom->setValue(command.checksumFrom);
    checksumFrom->setPrefix(tr("从第 "));
    checksumFrom->setSuffix(tr(" 字节算起"));
    checksumFrom->setToolTip(tr("0 表示第一个字节。帧头不参与校验时应跳过，例如帧头为 AA 55 时填 2"));
    auto *checksumOrder = new QComboBox(&dialog);
    checksumOrder->addItem(tr("低字节在前"), false);
    checksumOrder->addItem(tr("高字节在前"), true);
    checksumOrder->setCurrentIndex(command.checksumBigEndian ? 1 : 0);
    checksumOrder->setToolTip(tr("两字节以上的校验怎么排。Modbus RTU 是低字节在前"));
    auto *checksumRow = new QHBoxLayout;
    checksumRow->setContentsMargins(0, 0, 0, 0);
    checksumRow->addWidget(checksum, 1);
    checksumRow->addWidget(checksumFrom);
    checksumRow->addWidget(checksumOrder);

    auto *preview = new QLabel(&dialog);
    preview->setProperty("role", "hint");
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    // 对话框里改了任何一项，就按现在填的内容拼一条指令，算出实际字节显示在下面
    auto current = [&] {
        Command edited = command;
        edited.name = name->text().trimmed();
        edited.content = content->text().trimmed();
        edited.format = Command::Format(format->currentData().toInt());
        edited.lineEnding = ending->currentData().toByteArray();
        edited.group = group->currentText().trimmed();
        edited.intervalMs = interval->value();
        edited.checksum = Checksum::Type(checksum->currentData().toInt());
        edited.checksumFrom = checksumFrom->value();
        edited.checksumBigEndian = checksumOrder->currentData().toBool();
        if (edited.format != Command::Format::Hex)
            edited.checksum = Checksum::Type::None;  // 文本指令不加校验，存的时候也不留
        return edited;
    };
    QFormLayout *form = nullptr;
    auto refresh = [&] {
        const Command edited = current();
        const bool hex = edited.format == Command::Format::Hex;
        const bool modbus = edited.format == Command::Format::Modbus;
        if (form)
            form->setRowVisible(modbusEditor, modbus);
        ending->setEnabled(!hex && !modbus);
        if (modbus) {
            content->setPlaceholderText(tr("例如 W06 40101 ${value}、R03 40001 2"));
            content->setToolTip(tr("Modbus 命令，可由上方表单生成。写 ${value} 的地方由滑条、旋钮、开关、数值输入、通道发送或流程填值"));
            checksum->setEnabled(false);
            checksumFrom->setEnabled(false);
            checksumOrder->setEnabled(false);
            // ${value} 按 0 检查写法
            QString line = edited.content;
            line.replace(QStringLiteral("${value}"), QStringLiteral("0"));
            Modbus::CommandRequest request;
            QString problem;
            const bool ok = !line.isEmpty() && Modbus::parseCommand(line, modbusPoints, &request, &problem, base);
            if (edited.content.isEmpty())
                preview->setText(tr("内容为空"));
            else if (!ok)
                preview->setText(problem);
            else
                preview->setText(tr("%1\nPDU：%2\n仅在 Modbus 连接下发送有效").arg(request.what, hexText(request.pdu)));
            preview->setProperty("error", !edited.content.isEmpty() && !ok);
            Theme::repolish(preview);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(ok);
            return;
        }
        // 可以写 ${value}：工作台的滑条绑定这条指令后，发送时换成滑条的值。
        // 十六进制要写类型 ${value:i16le}，按类型编成字节(见 HexValue)
        content->setPlaceholderText(hex ? tr("例如 AA 55 01；供滑条使用时写作 AA 55 ${value:i16le}")
                                        : tr("例如 STOP；供滑条使用时写作 SPEED ${value}"));
        content->setToolTip(hex ? tr("${value:类型} 的地方，滑条、旋钮、数值输入、通道发送绑定这条指令后，发送时按类型换成字节：\n"
                                     "u8 i8 u16 i16 u32 i32 f32 f64，多字节的后面加 le(低字节在前)或 be(高字节在前)；\n"
                                     "后面可以接换算，例如 ${value:i16le*10}、${value:u8+40}。流程里用 ${变量名:类型}")
                                : tr("写 ${value} 的地方，滑条绑定这条指令后发送时换成滑条的值"));
        // 十六进制按写的字节原样发，不加行尾(上面已按格式设好)
        checksum->setEnabled(hex);
        checksumFrom->setEnabled(hex && edited.checksum != Checksum::Type::None);
        checksumOrder->setEnabled(hex && Checksum::size(edited.checksum) > 1);

        // 十六进制里的 ${value:i16le} 这种：先检查写法，预览按值都是 0 算
        QString problem;
        Command sample = edited;
        const bool hexTemplate = hex && HexValue::contains(edited.content);
        bool ok = !hexTemplate || HexValue::fill(&sample.content, [](const QString &, double *value) {
            *value = 0;
            return true;
        }, &problem);
        const QByteArray data = ok ? sample.payload(&ok) : QByteArray();
        if (!problem.isEmpty())
            preview->setText(problem);
        else if (!ok)
            preview->setText(tr("十六进制写错了：每个字节两位，只能用 0-9、A-F"));
        else if (hexTemplate)
            preview->setText(tr("要由滑条、旋钮、数值输入、通道发送或流程填值后发送。值都是 0 时发送 %1 字节：%2")
                                 .arg(data.size()).arg(hexText(data)));
        else if (edited.content.isEmpty())
            preview->setText(tr("内容为空"));
        else if (edited.checksum != Checksum::Type::None) {
            const int size = Checksum::size(edited.checksum);
            preview->setText(tr("实际发送 %1 字节：%2\n最后 %3 字节是 %4：%5")
                                 .arg(data.size()).arg(hexText(data)).arg(size)
                                 .arg(Checksum::label(edited.checksum), hexText(data.right(size))));
        } else
            preview->setText(tr("实际发送 %1 字节：%2").arg(data.size()).arg(hexText(data)));
        preview->setProperty("error", !ok);
        Theme::repolish(preview);  // 样式表按 error 属性变红，改了属性要刷新
        buttons->button(QDialogButtonBox::Ok)->setEnabled(ok && !edited.content.isEmpty());
    };
    connect(name, &QLineEdit::textChanged, &dialog, refresh);
    connect(content, &QLineEdit::textChanged, &dialog, refresh);
    connect(format, &QComboBox::currentIndexChanged, &dialog, [&] {
        // 切到 Modbus：内容读不回表单(空的或别的格式写的)就按表单重新拼
        if (Command::Format(format->currentData().toInt()) == Command::Format::Modbus
            && !modbusEditor->setCommand(content->text()))
            content->setText(modbusEditor->command());
        refresh();
    });
    connect(modbusEditor, &ModbusCommandEditor::edited, &dialog, [&] { content->setText(modbusEditor->command()); });
    connect(content, &QLineEdit::textEdited, &dialog, [&](const QString &text) {
        if (Command::Format(format->currentData().toInt()) == Command::Format::Modbus)
            modbusEditor->setCommand(text);
    });
    connect(ending, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(checksum, &QComboBox::currentIndexChanged, &dialog, refresh);
    connect(checksumFrom, &QSpinBox::valueChanged, &dialog, refresh);
    connect(checksumOrder, &QComboBox::currentIndexChanged, &dialog, refresh);
    refresh();

    form = new QFormLayout(&dialog);
    form->addRow(tr("名称"), name);
    form->addRow(tr("格式"), format);
    form->addRow(tr("Modbus"), modbusEditor);
    form->addRow(tr("内容"), content);
    form->addRow(tr("行尾"), ending);
    form->addRow(tr("校验"), checksumRow);
    form->addRow(tr("分组"), group);
    form->addRow(tr("循环间隔"), interval);
    form->addRow(QString(), preview);
    form->addRow(buttons);
    // SetFixedSize：对话框大小始终跟着内容走。下面的提示从一行变成两行时，对话框自动变高，不会叠到按钮上
    form->setSizeConstraint(QLayout::SetFixedSize);
    refresh();  // 表单建好后再刷一次：按格式显示 / 隐藏 Modbus 一行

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
