#include "ui/terminalview.h"

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QTimer>
#include <QWheelEvent>

#include "data/terminalscreen.h"
#include "ui/theme.h"

namespace {

// 同一个终端屏幕，现在由哪个窗口决定行列数(最后获得焦点的那个)。存在屏幕对象的属性里，几个窗口都能看到
const char *const kDriverProperty = "velixTerminalDriver";
constexpr int kSizeHintMs = 1500;
constexpr int kNoticeMs = 3000;  // 底部提示显示多久

bool isCopy(const QKeyEvent *event)
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_C && event->modifiers() == Qt::ControlModifier;  // ⌘C(Qt 在 mac 上把 ⌘ 叫 Control)
#else
    return event->key() == Qt::Key_C && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier);
#endif
}

bool isPaste(const QKeyEvent *event)
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_V && event->modifiers() == Qt::ControlModifier;
#else
    return event->key() == Qt::Key_V && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier);
#endif
}

} // namespace

TerminalView::TerminalView(TerminalScreen *screen, QWidget *parent)
    : QWidget(parent)
    , m_screen(screen)
    , m_font(QFontDatabase::systemFont(QFontDatabase::FixedFont))
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled);  // 中文输入法打的字也能收到
    setCursor(Qt::IBeamCursor);
    setMinimumSize(120, 60);
    // 屏幕内容变了就重画；有新输出时，往上翻着的话保持看的位置不动(历史变多了，往上翻的行数跟着加)
    connect(screen, &TerminalScreen::changed, this, qOverload<>(&QWidget::update));
    // 行列数变了：显示 1.5 秒「列 × 行」，到时间再重画一次把它去掉
    connect(screen, &TerminalScreen::sizeChanged, this, [this] {
        m_sizeShown.start();
        update();
        QTimer::singleShot(kSizeHintMs + 50, this, qOverload<>(&QWidget::update));
    });
}

TerminalView::~TerminalView()
{
    // 这个窗口可能是"决定行列数"的那个。如果它被删了(比如关掉命令行镜子)，
    // 屏幕属性里还留着它的地址，下一个终端视图 show 时 qobject_cast 就会解引用悬空指针。
    if (!m_screen)
        return;
    if (m_screen->property(kDriverProperty).value<QObject *>() == this)
        m_screen->setProperty(kDriverProperty, QVariant());
}

QSize TerminalView::cellSize() const
{
    const QFontMetrics metrics(m_font);
    return QSize(qMax(1, metrics.horizontalAdvance(QLatin1Char('M'))), qMax(1, metrics.height()));
}

void TerminalView::applySize()
{
    if (!m_screen)
        return;
    const QSize cell = cellSize();
    const int margin = 4;
    m_screen->resize((height() - 2 * margin) / cell.height(), (width() - 2 * margin) / cell.width());
}

// 终端屏幕的行列数只能听一个窗口的(侧边栏、工作台可能同时有终端显示同一块屏幕，大小不一样)。
// 规则：最后点过的那个说了算；它看不见了(被藏起来、切到别的标签)，就换成看得见的这个。
// 行列数要跟服务器(SSH)以为的一样，不然 vi、Claude Code 这类重画界面的程序会画乱
void TerminalView::takeSizeIfNeeded(bool force)
{
    if (!m_screen || !isVisible())
        return;  // 屏幕没了 / 自己看不见：大小不作数
    auto *driver = qobject_cast<QWidget *>(m_screen->property(kDriverProperty).value<QObject *>());
    if (force || !driver || driver == this || !driver->isVisible()) {
        m_screen->setProperty(kDriverProperty, QVariant::fromValue<QObject *>(this));
        applySize();
    }
}

void TerminalView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    takeSizeIfNeeded(false);
}

void TerminalView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    takeSizeIfNeeded(false);
}

void TerminalView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    takeSizeIfNeeded(true);
    update();
}

void TerminalView::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    update();  // 光标从实心变空心
}

int TerminalView::topRow() const
{
    return -qMin(m_scroll, m_screen->historySize());
}

void TerminalView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QSize cell = cellSize();
    const int margin = 4;
    const QColor defaultFg = Theme::color(QStringLiteral("text"));
    const QColor defaultBg = Theme::color(QStringLiteral("inputBg"));
    const QColor selection = Theme::color(QStringLiteral("accent"));
    painter.fillRect(rect(), defaultBg);
    painter.setFont(m_font);
    const int ascent = QFontMetrics(m_font).ascent();

    const int visibleRows = qMin(m_screen->rows(), (height() - 2 * margin) / cell.height() + 1);
    const int top = topRow();
    for (int i = 0; i < visibleRows; ++i) {
        const int row = top + i;
        const int y = margin + i * cell.height();
        for (int col = 0; col < m_screen->cols(); ++col) {
            const TerminalScreen::Cell c = m_screen->cell(row, col);
            if (c.width == 0)
                continue;  // 宽字的后半格，前半格已经画了
            const int x = margin + col * cell.width();
            if (x > width())
                break;
            QColor fg = c.fg.isValid() ? c.fg : defaultFg;
            QColor bg = c.bg.isValid() ? c.bg : QColor();
            if (c.reverse) {  // 反显：前景背景对调
                const QColor oldFg = fg;
                fg = bg.isValid() ? bg : defaultBg;
                bg = oldFg;
            }
            const QRect box(x, y, cell.width() * qMax(1, c.width), cell.height());
            if (isSelected(row, col)) {
                QColor sel = selection;
                sel.setAlphaF(0.45);
                painter.fillRect(box, sel);
            } else if (bg.isValid()) {
                painter.fillRect(box, bg);
            }
            if (!c.text.isEmpty() && c.text != QLatin1String(" ")) {
                QFont font = m_font;
                font.setBold(c.bold);
                font.setItalic(c.italic);
                font.setUnderline(c.underline);
                painter.setFont(font);
                painter.setPen(fg);
                painter.drawText(x, y + ascent, c.text);
            }
        }
    }

    // 光标：在最底下看的时候才画(往上翻历史时光标不在画面里)
    if (m_scroll == 0 && m_screen->cursorVisible()) {
        const QPoint pos = m_screen->cursor();
        const QRect box(margin + pos.x() * cell.width(), margin + pos.y() * cell.height(), cell.width(), cell.height());
        QColor cursorColor = selection;
        if (hasFocus()) {
            cursorColor.setAlphaF(0.7);
            painter.fillRect(box, cursorColor);
        } else {
            painter.setPen(cursorColor);
            painter.drawRect(box.adjusted(0, 0, -1, -1));
        }
    }

    // 底部提示：一行，太长的话尾巴变成 …
    if (m_noticeShown.isValid() && m_noticeShown.elapsed() < kNoticeMs && !m_notice.isEmpty()) {
        const QFont font = QWidget::font();  // 提示用界面字体，跟终端的等宽字区分开
        const QFontMetrics metrics(font);
        const QString text = metrics.elidedText(m_notice, Qt::ElideRight, width() - 60);
        QRect area = metrics.boundingRect(text).adjusted(-12, -6, 12, 6);
        area.moveCenter(QPoint(width() / 2, height() - area.height() / 2 - 12));
        QColor back = Theme::color(QStringLiteral("surfaceBg"));
        back.setAlphaF(0.92);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(Theme::color(QStringLiteral("border")), 1));
        painter.setBrush(back);
        painter.drawRoundedRect(area, 8, 8);
        painter.setFont(font);
        painter.setPen(defaultFg);
        painter.drawText(area, Qt::AlignCenter, text);
    }

    // 刚改过大小：中间显示「列 × 行」
    if (m_sizeShown.isValid() && m_sizeShown.elapsed() < kSizeHintMs) {
        const QString text = QStringLiteral("%1 × %2").arg(m_screen->cols()).arg(m_screen->rows());
        QFont font = m_font;
        font.setPointSizeF(m_font.pointSizeF() * 1.6);
        const QRect box = QFontMetrics(font).boundingRect(text).adjusted(-14, -8, 14, 8);
        QRect area = box;
        area.moveCenter(rect().center());
        QColor back = Theme::color(QStringLiteral("surfaceBg"));
        back.setAlphaF(0.9);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(back);
        painter.drawRoundedRect(area, 8, 8);
        painter.setFont(font);
        painter.setPen(defaultFg);
        painter.drawText(area, Qt::AlignCenter, text);
    }
}

void TerminalView::showNotice(const QString &text)
{
    m_notice = text;
    m_noticeShown.start();
    update();
    QTimer::singleShot(kNoticeMs + 50, this, qOverload<>(&QWidget::update));  // 到时间重画一次把它去掉
}

bool TerminalView::event(QEvent *event)
{
    // 程序里有些快捷键(比如 ⌘W、Ctrl+Tab)会在按键到达控件之前被拿走。
    // ShortcutOverride：告诉 Qt"这个键我自己要"，除了复制粘贴，按键都留给终端
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (!isCopy(key) && !isPaste(key)) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

bool TerminalView::focusNextPrevChild(bool)
{
    return false;  // Tab 键不切换焦点，发给设备(很多 shell 用 Tab 补全)
}

void TerminalView::keyPressEvent(QKeyEvent *event)
{
    if (isCopy(event)) {
        copySelection();
        return;
    }
    if (isPaste(event)) {
        m_scroll = 0;
        m_screen->sendText(QGuiApplication::clipboard()->text());
        return;
    }
    if (m_screen->sendKey(event->key(), event->modifiers(), event->text())) {
        // 打字：回到最底下，清掉选中
        m_scroll = 0;
        m_selStart = m_selEnd;
        update();
        return;
    }
    QWidget::keyPressEvent(event);
}

void TerminalView::inputMethodEvent(QInputMethodEvent *event)
{
    // 输入法确定了的字(比如选好的中文)发给设备；正在拼的拼音不发
    if (!event->commitString().isEmpty()) {
        m_scroll = 0;
        m_screen->sendText(event->commitString());
    }
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    // 输入法候选框跟着光标走
    if (query == Qt::ImCursorRectangle) {
        const QSize cell = cellSize();
        const QPoint pos = m_screen->cursor();
        return QRect(4 + pos.x() * cell.width(), 4 + pos.y() * cell.height(), cell.width(), cell.height());
    }
    return QWidget::inputMethodQuery(query);
}

void TerminalView::wheelEvent(QWheelEvent *event)
{
    // 一格滚轮 = 3 行。往上(正数)翻历史
    const int lines = event->angleDelta().y() / 40;
    m_scroll = qBound(0, m_scroll + lines, m_screen->historySize());
    update();
    event->accept();
}

QPoint TerminalView::cellAt(const QPoint &pos) const
{
    const QSize cell = cellSize();
    const int col = qBound(0, (pos.x() - 4) / cell.width(), m_screen->cols() - 1);
    const int row = qBound(0, (pos.y() - 4) / cell.height(), m_screen->rows() - 1);
    return QPoint(col, topRow() + row);
}

void TerminalView::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    if (event->button() == Qt::LeftButton) {
        m_selStart = m_selEnd = cellAt(event->position().toPoint());
        m_selecting = true;
        update();
    }
}

void TerminalView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_selecting && (event->buttons() & Qt::LeftButton)) {
        m_selEnd = cellAt(event->position().toPoint());
        update();
    }
}

bool TerminalView::isSelected(int row, int col) const
{
    if (m_selStart == m_selEnd)
        return false;
    // 按阅读顺序排好起点、终点：先比行，再比列
    QPoint a = m_selStart, b = m_selEnd;
    if (a.y() > b.y() || (a.y() == b.y() && a.x() > b.x()))
        std::swap(a, b);
    if (row < a.y() || row > b.y())
        return false;
    if (row == a.y() && col < a.x())
        return false;
    if (row == b.y() && col > b.x())
        return false;
    return true;
}

QString TerminalView::selectedText() const
{
    if (m_selStart == m_selEnd)
        return QString();
    QPoint a = m_selStart, b = m_selEnd;
    if (a.y() > b.y() || (a.y() == b.y() && a.x() > b.x()))
        std::swap(a, b);
    QStringList lines;
    for (int row = a.y(); row <= b.y(); ++row) {
        QString line;
        const int from = row == a.y() ? a.x() : 0;
        const int to = row == b.y() ? b.x() : m_screen->cols() - 1;
        for (int col = from; col <= to; ++col) {
            const TerminalScreen::Cell c = m_screen->cell(row, col);
            if (c.width != 0)
                line += c.text.isEmpty() ? QStringLiteral(" ") : c.text;
        }
        // 行尾空白去掉
        qsizetype end = line.size();
        while (end > 0 && line.at(end - 1).isSpace())
            --end;
        lines.append(line.left(end));
    }
    return lines.join(QLatin1Char('\n'));
}

void TerminalView::copySelection()
{
    const QString text = selectedText();
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}
