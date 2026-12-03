#include "ui/commandpalette.h"

#include "data/commandregistry.h"
#include "ui/theme.h"

#include <QApplication>
#include <QGraphicsDropShadowEffect>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>

namespace {

enum Role {
    IdRole = Qt::UserRole + 1,
    PositionsRole,
    KeyTextRole,
    HintRole,  // 右边的灰字：「最近使用」
};

constexpr int kRowHeight = 32;

// 一行：命令名(搜到的字用强调色加粗)，右边是快捷键或「最近使用」
class PaletteDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        return QSize(QStyledItemDelegate::sizeHint(option, index).width(), kRowHeight);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const QRect row = option.rect.adjusted(0, 1, 0, -1);
        if (option.state & QStyle::State_Selected) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(Theme::color(QStringLiteral("accentSoft")));
            painter->drawRoundedRect(row, 5, 5);
        } else if (option.state & QStyle::State_MouseOver) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(Theme::color(QStringLiteral("rowHoverBg")));
            painter->drawRoundedRect(row, 5, 5);
        }

        const QString label = index.data(Qt::DisplayRole).toString();
        QString right = index.data(KeyTextRole).toString();
        if (right.isEmpty())
            right = index.data(HintRole).toString();
        QFont font = option.font;
        const QFontMetrics metrics(font);
        int rightWidth = 0;
        if (!right.isEmpty()) {
            rightWidth = metrics.horizontalAdvance(right) + 12;
            painter->setPen(Theme::color(QStringLiteral("mutedText")));
            painter->setFont(font);
            painter->drawText(row.adjusted(0, 0, -10, 0), Qt::AlignRight | Qt::AlignVCenter, right);
        }

        // 命令名逐段画：匹配到的字加粗、用强调色
        const QList<int> positions = index.data(PositionsRole).value<QList<int>>();
        const int available = row.width() - 20 - rightWidth;
        const QString shown = metrics.elidedText(label, Qt::ElideRight, qMax(40, available));
        QFont bold = font;
        bold.setBold(true);
        const QFontMetrics boldMetrics(bold);
        int x = row.left() + 10;
        const int baseline = row.top() + (row.height() + metrics.ascent() - metrics.descent()) / 2;
        const QColor text = Theme::color(QStringLiteral("text"));
        const QColor accent = Theme::color(QStringLiteral("accent"));
        int i = 0;
        while (i < shown.size()) {
            // 省略号截断后，位置在被省略部分里的不算
            const bool hit = shown == label && positions.contains(i);
            int j = i + 1;
            while (j < shown.size() && (shown == label && positions.contains(j)) == hit)
                ++j;
            const QString part = shown.mid(i, j - i);
            painter->setFont(hit ? bold : font);
            painter->setPen(hit ? accent : text);
            painter->drawText(QPoint(x, baseline), part);
            x += (hit ? boldMetrics : metrics).horizontalAdvance(part);
            i = j;
        }
        painter->restore();
    }
};

} // namespace

CommandPalette::CommandPalette(CommandRegistry *registry, QWidget *window)
    : QFrame(window)
    , m_registry(registry)
{
    setObjectName(QStringLiteral("commandPalette"));
    setAttribute(Qt::WA_StyledBackground);
    auto *shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(28);
    shadow->setOffset(0, 8);
    setGraphicsEffect(shadow);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    m_input = new QLineEdit(this);
    m_input->setObjectName(QStringLiteral("commandPaletteInput"));
    m_input->setPlaceholderText(tr("输入命令名称"));
    m_input->setClearButtonEnabled(false);
    m_input->installEventFilter(this);
    layout->addWidget(m_input);

    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("commandPaletteList"));
    m_list->setItemDelegate(new PaletteDelegate(m_list));
    m_list->setUniformItemSizes(true);
    m_list->setMouseTracking(true);
    m_list->setFocusPolicy(Qt::NoFocus);  // 焦点一直在输入框，↑↓ 由输入框转过来
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(m_list);

    m_empty = new QLabel(tr("没有匹配的命令"), this);
    m_empty->setProperty("role", QStringLiteral("hint"));
    m_empty->setContentsMargins(10, 6, 10, 8);
    layout->addWidget(m_empty);

    connect(m_input, &QLineEdit::textChanged, this, &CommandPalette::refresh);
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        m_list->setCurrentItem(item);
        activateCurrent();
    });
    hide();
}

void CommandPalette::popUp(const QString &text)
{
    if (auto *shadow = qobject_cast<QGraphicsDropShadowEffect *>(graphicsEffect()))
        shadow->setColor(Theme::color(QStringLiteral("popoverShadow")));
    if (!isVisible()) {
        QWidget *focus = QApplication::focusWidget();
        m_previousFocus = (focus && focus->window() == window()) ? focus : nullptr;
    }
    m_input->setText(text);
    refresh();  // 文字没变时 textChanged 不发，这里再刷一遍(动态命令可能变了)
    show();
    raise();
    qApp->installEventFilter(this);
    m_input->setFocus(Qt::PopupFocusReason);
    m_input->selectAll();
}

void CommandPalette::refresh()
{
    m_list->clear();
    const QString query = m_input->text();
    const QList<CommandRegistry::Match> matches = m_registry->search(query);
    const QStringList recent = m_registry->recent();
    bool hintShown = false;
    for (const CommandRegistry::Match &match : matches) {
        auto *item = new QListWidgetItem(match.command.label(), m_list);
        item->setData(IdRole, match.command.id);
        item->setData(PositionsRole, QVariant::fromValue(match.positions));
        item->setData(KeyTextRole, match.command.keyText);
        // 不输入时，最近用过的排在前面：第一条标「最近使用」(跟 VS Code 一样只标一处)
        if (query.trimmed().isEmpty() && !hintShown && recent.contains(match.command.id)) {
            item->setData(HintRole, tr("最近使用"));
            hintShown = true;
        }
        item->setToolTip(match.command.label());
    }
    if (m_list->count() > 0)
        m_list->setCurrentRow(0);
    m_list->setVisible(m_list->count() > 0);
    m_empty->setVisible(m_list->count() == 0);
    const int rows = qMin(m_list->count(), kMaxVisibleRows);
    m_list->setFixedHeight(rows * kRowHeight + 2 * m_list->frameWidth());
    reposition();
}

void CommandPalette::reposition()
{
    QWidget *window = parentWidget();
    if (!window)
        return;
    const int width = qBound(320, window->width() - 32, 620);
    setFixedWidth(qMin(width, window->width() - 16));
    adjustSize();
    // 靠上居中，避开工具栏(工具栏可能跟 macOS 标题栏合在一起，不在窗口内容里)
    move((window->width() - this->width()) / 2, 52);
}

void CommandPalette::moveSelection(int delta)
{
    const int count = m_list->count();
    if (count == 0)
        return;
    int row = m_list->currentRow();
    if (delta == 1 || delta == -1)
        row = (row + delta + count) % count;  // 上下键到头了绕回去
    else
        row = qBound(0, row + delta, count - 1);
    m_list->setCurrentRow(row);
    m_list->scrollToItem(m_list->currentItem());
}

bool CommandPalette::activateCurrent()
{
    QListWidgetItem *item = m_list->currentItem();
    if (!item)
        return false;
    const QString id = item->data(IdRole).toString();
    hide();
    // 等面板收起、焦点还回去再执行：命令里可能弹模态对话框，或者要操作原来有焦点的控件
    QPointer<CommandRegistry> registry(m_registry);
    QTimer::singleShot(0, m_registry, [registry, id] {
        if (registry)
            registry->execute(id);
    });
    return true;
}

void CommandPalette::hideEvent(QHideEvent *event)
{
    qApp->removeEventFilter(this);
    QFrame::hideEvent(event);
    if (m_previousFocus && m_previousFocus->isVisible())
        m_previousFocus->setFocus(Qt::PopupFocusReason);
    m_previousFocus = nullptr;
    emit hidden();
}

bool CommandPalette::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Down:
            moveSelection(1);
            return true;
        case Qt::Key_Up:
            moveSelection(-1);
            return true;
        case Qt::Key_PageDown:
            moveSelection(kMaxVisibleRows - 1);
            return true;
        case Qt::Key_PageUp:
            moveSelection(-(kMaxVisibleRows - 1));
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            activateCurrent();
            return true;
        case Qt::Key_Escape:
            hide();
            return true;
        default:
            break;
        }
    }
    if (event->type() == QEvent::Resize && watched == parentWidget())
        reposition();
    if (event->type() == QEvent::MouseButtonPress) {
        auto *widget = qobject_cast<QWidget *>(watched);
        // 点主窗口里面板以外的地方：收起(别的窗口、对话框不管)
        if (widget && widget->window() == window() && widget != this && !isAncestorOf(widget))
            hide();
    }
    // 主窗口失去焦点(切到别的程序)：收起，跟 VS Code 一样
    if (event->type() == QEvent::WindowDeactivate && watched == window())
        hide();
    return QFrame::eventFilter(watched, event);
}
